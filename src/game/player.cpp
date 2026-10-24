#include "game/player.hpp"

#include "game/log.hpp"
#include "game/offsets.hpp"

#include <chrono>
#include <cmath>
#include <mutex>
#include <string_view>

namespace poe {
namespace {

std::uintptr_t global_from_rip_cmp(const Game& game,
                                   std::string_view aob,
                                   const char* tag) {
    const auto hit = game.find_unique_code(aob, tag);
    if (!hit) {
        return 0;
    }
    if (auto g = game.resolve_rip_rel32(*hit, off::kRipRelCmpDisp,
                                        off::kRipRelCmpLen)) {
        return *g;
    }
    dbg("%s RIP-rel failed", tag);
    return 0;
}

std::uintptr_t ingame_from_the_game(const Game& game, std::uintptr_t the_game) {
    const auto controller =
        game.read<std::uintptr_t>(the_game + off::kTheGameStateController);
    if (!controller || *controller == 0) {
        return 0;
    }
    const auto state = game.read<std::uintptr_t>(
        *controller + off::kGameStateControllerInGameState);
    if (!state || *state == 0) {
        return 0;
    }
    const auto size =
        game.read<std::uint64_t>(*state + off::kInGameStateAllocSizeField);
    if (!size || *size != off::kInGameStateAllocSize) {
        return 0;
    }
    return *state;
}

void find_escape_menu(const Game& game,
                      std::uintptr_t the_game,
                      std::uintptr_t expected_vt,
                      PlayerSnapshot& snap) {
    snap.escape_vtable = expected_vt;
    if (expected_vt == 0) {
        return;
    }
    for (std::uint32_t i = 0; i < off::kGameStateSlotCount; ++i) {
        const auto slot = the_game + off::kGameStateSlotTable +
                          i * off::kGameStateSlotStride;
        const auto obj = game.read<std::uintptr_t>(slot);
        if (!obj || *obj == 0) {
            continue;
        }
        const auto vt = game.read<std::uintptr_t>(*obj);
        if (vt && *vt == expected_vt) {
            snap.escape_menu = *obj;
            snap.escape_slot = slot;
            return;
        }
    }
}

std::optional<std::uintptr_t> escape_vtable_from_ctor(const Game& game) {
    const auto hit =
        game.find_unique_code(off::kEscapeMenuCtorAob, "EscapeMenuCtor");
    if (!hit) {
        return std::nullopt;
    }
    const auto vt = game.resolve_rip_rel32(
        *hit + off::kEscapeMenuCtorVtableLea, off::kRipRelCmpDisp,
        off::kRipRelCmpLen);
    if (!vt || !game.pointer_in_image(*vt)) {
        dbg("EscapeMenu vtable rejected");
        return std::nullopt;
    }
    return vt;
}

std::optional<PlayerSnapshot> player_from_holder_global(const Game& game,
                                                        std::uintptr_t global) {
    const auto holder = game.read<std::uintptr_t>(global);
    if (!holder || *holder == 0) {
        return std::nullopt;
    }
    const auto session =
        game.read<std::uintptr_t>(*holder + off::kSessionHolderSession);
    if (!session || *session == 0) {
        return std::nullopt;
    }
    const auto player_off = session_local_player_offset();
    if (player_off == 0) {
        return std::nullopt;
    }
    const auto player = game.read<std::uintptr_t>(*session + player_off);
    if (!player || *player == 0) {
        return std::nullopt;
    }
    auto snap = read_player(game, *player);
    if (!snap) {
        return std::nullopt;
    }
    snap->session = *session;
    return snap;
}

}  // namespace

std::optional<PlayerSnapshot> read_player(const Game& game,
                                          std::uintptr_t player_addr) {
    if (player_addr == 0) {
        return std::nullopt;
    }
    PlayerSnapshot snap{};
    const auto vtable = game.read<std::uintptr_t>(player_addr);
    const auto handle_ptr =
        game.read<std::uintptr_t>(player_addr + off::kPlayerHandle);
    if (!vtable || !handle_ptr || *vtable == 0) {
        return std::nullopt;
    }

    if (auto handle = read_handle(game, *handle_ptr)) {
        snap.handle = *handle;
        const auto life_addr =
            get_component(game, *handle, Component::Life);
        if (life_addr && *life_addr != 0) {
            snap.life = read_life(game, *life_addr);
        }
    }

    if (auto name =
            read_std_wstring(game, player_addr, off::kPlayerName,
                             off::kPlayerNameSize, off::kPlayerNameCap)) {
        snap.name = *name;
    }
    return snap;
}

std::optional<CameraSnapshot> read_camera(const Game& game,
                                          std::uintptr_t the_game) {
    if (the_game == 0) {
        return std::nullopt;
    }
    const auto controller =
        game.read<std::uintptr_t>(the_game + off::kTheGameStateController);
    if (!controller || *controller == 0) {
        return std::nullopt;
    }
    const auto camera = game.read<std::uintptr_t>(
        *controller + off::kGameStateControllerCamera);
    if (!camera || *camera == 0) {
        return std::nullopt;
    }
    const auto vt =
        game.read<std::uintptr_t>(*camera + off::kCameraEmbeddedVtable);
    if (!vt || !game.pointer_in_image(*vt)) {
        return std::nullopt;
    }
    CameraSnapshot snap;
    const auto yaw = game.read<float>(*camera + off::kCameraZRotation);
    const auto ground = game.read<float>(*camera + off::kCameraGroundZ);
    if (!yaw || !ground || !std::isfinite(*yaw) || !std::isfinite(*ground) ||
        !game.read(*camera + off::kCameraView, snap.view.data(),
                   sizeof(float) * snap.view.size()) ||
        !game.read(*camera + off::kCameraProjection, snap.proj.data(),
                   sizeof(float) * snap.proj.size())) {
        return std::nullopt;
    }
    snap.yaw = *yaw;
    snap.ground_z = *ground;
    return snap;
}

void LocalPlayerLocator::reset() {
    ready_.store(false, std::memory_order_release);
    image_base_ = 0;
    escape_vtable_ = 0;
    session_holder_global_ = 0;
    the_game_global_ = 0;
}

bool LocalPlayerLocator::ensure_globals(const Game& game) {
    if (ready_.load(std::memory_order_acquire) &&
        game.image_base() == image_base_) {
        return true;
    }
    std::lock_guard<std::mutex> lock(mu_);
    if (game.image_base() != image_base_) {
        reset();
        image_base_ = game.image_base();
    }
    if (ready_.load(std::memory_order_acquire)) {
        return true;
    }
    const auto t0 = std::chrono::steady_clock::now();
    session_holder_global_ =
        global_from_rip_cmp(game, off::kSessionHolderAob, "SessionHolder");
    the_game_global_ = global_from_rip_cmp(game, off::kTheGameAob, "TheGame");
    escape_vtable_ = escape_vtable_from_ctor(game).value_or(0);
    const bool getters = ensure_component_getters(game);
    const bool ok =
        session_holder_global_ != 0 && the_game_global_ != 0 && getters;
    ready_.store(ok, std::memory_order_release);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    dbg("ensure_globals session=%p the_game=%p getters=%d escape_vt=%p ok=%d "
        "%lldms",
        reinterpret_cast<void*>(session_holder_global_),
        reinterpret_cast<void*>(the_game_global_), getters ? 1 : 0, reinterpret_cast<void*>(escape_vtable_), ok ? 1 : 0,
        static_cast<long long>(ms));
    return ok;
}

std::optional<PlayerSnapshot> LocalPlayerLocator::refresh(const Game& game) {
    if (!ready_.load(std::memory_order_acquire) ||
        game.image_base() != image_base_) {
        return std::nullopt;
    }
    auto snap = player_from_holder_global(game, session_holder_global_);
    if (!snap) {
        return std::nullopt;
    }
    const auto the_game = game.read<std::uintptr_t>(the_game_global_);
    if (the_game && *the_game != 0) {
        snap->the_game = *the_game;
        snap->ingame_state = ingame_from_the_game(game, *the_game);
        find_escape_menu(game, *the_game, escape_vtable_, *snap);
    }
    return snap;
}

bool escape_menu_on_stack(const Game& game, const PlayerSnapshot& snap) {
    if (snap.the_game == 0 || snap.escape_menu == 0) {
        return false;
    }
    const auto begin =
        game.read<std::uintptr_t>(snap.the_game + off::kTheGameStateStackBegin);
    const auto end =
        game.read<std::uintptr_t>(snap.the_game + off::kTheGameStateStackEnd);
    if (!begin || !end || *end == 0 || *end == *begin) {
        return false;
    }
    const auto top =
        game.read<std::uintptr_t>(*end - off::kGameStateSlotStride);
    return top && *top == snap.escape_menu;
}

}  // namespace poe
