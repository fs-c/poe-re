#include "game/player.hpp"
#include "game/life.hpp"

#include "base/event_log.hpp"
#include "game/offsets.hpp"

#include <chrono>
#include <cmath>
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
    return game.resolve_rip_rel32(*hit, off::kRipRelCmpDisp, off::kRipRelCmpLen)
        .value_or(0);
}

std::uintptr_t escape_vtable_from_ctor(const Game& game) {
    const auto hit =
        game.find_unique_code(off::kEscapeMenuCtorAob, "EscapeMenuCtor");
    if (!hit) {
        return 0;
    }
    const auto vt = game.resolve_rip_rel32(
        *hit + off::kEscapeMenuCtorVtableLea, off::kRipRelCmpDisp,
        off::kRipRelCmpLen);
    if (!vt || !game.pointer_in_image(*vt)) {
        auto e = events().event("scan");
        e.add("what", "rejected").add("tag", "EscapeMenu vtable");
        events().write(std::move(e));
        return 0;
    }
    return *vt;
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
    return size && *size == off::kInGameStateAllocSize ? *state : 0;
}

// The EscapeMenuController among TheGame's state slots.
void find_escape_menu(const Game& game, PlayerSnapshot& snap) {
    for (std::uint32_t i = 0; i < off::kGameStateSlotCount; ++i) {
        const auto slot = snap.the_game + off::kGameStateSlotTable +
                          i * off::kGameStateSlotStride;
        const auto obj = game.read<std::uintptr_t>(slot);
        if (!obj || *obj == 0) {
            continue;
        }
        const auto vt = game.read<std::uintptr_t>(*obj);
        if (vt && *vt == snap.escape_vtable) {
            snap.escape_menu = *obj;
            snap.escape_slot = slot;
            return;
        }
    }
}

std::optional<PlayerSnapshot> read_player(const Game& game,
                                          std::uintptr_t player) {
    const auto handle_ptr =
        game.read<std::uintptr_t>(player + off::kPlayerHandle);
    const auto handle = handle_ptr ? read_handle(game, *handle_ptr) : std::nullopt;
    if (!handle) {
        return std::nullopt;
    }
    PlayerSnapshot snap;
    snap.handle = *handle;
    if (const auto life = component(game, *handle, Component::Life)) {
        snap.life = read_life(game, life);
    }
    snap.name = read_std_wstring(game, player, off::kPlayerName,
                                 off::kPlayerNameSize, off::kPlayerNameCap)
                    .value_or(L"");
    return snap;
}

}  // namespace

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

std::optional<std::pair<float, float>> read_world_xy(
    const Game& game, const GameObjectHandle& entity) {
    struct Vec2 {
        float x;
        float y;
    };
    const auto render = component(game, entity, Component::Render);
    const auto xy = render != 0
                        ? game.read<Vec2>(render + off::kRenderWorldXY)
                        : std::nullopt;
    if (!xy || !std::isfinite(xy->x) || !std::isfinite(xy->y)) {
        return std::nullopt;
    }
    return std::make_pair(xy->x, xy->y);
}

bool LocalPlayerLocator::scan(const Game& game) {
    if (ready()) {
        return true;
    }
    const auto t0 = std::chrono::steady_clock::now();
    session_holder_global_ =
        global_from_rip_cmp(game, off::kSessionHolderAob, "SessionHolder");
    the_game_global_ = global_from_rip_cmp(game, off::kTheGameAob, "TheGame");
    escape_vtable_ = escape_vtable_from_ctor(game);
    const bool components = learn_components(game);
    const bool ok = session_holder_global_ != 0 && the_game_global_ != 0 &&
                    escape_vtable_ != 0 && components;
    auto e = events().event("scan");
    e.add("what", "player").add("ok", ok).hex("session", session_holder_global_);
    e.hex("the_game", the_game_global_).hex("escape_vtable", escape_vtable_);
    e.add("components", components);
    e.add("ms", static_cast<std::int64_t>(std::chrono::duration_cast<std::chrono::milliseconds>(
                                              std::chrono::steady_clock::now() - t0)
                                              .count()));
    events().write(std::move(e));
    ready_.store(ok, std::memory_order_release);
    return ok;
}

std::optional<PlayerSnapshot> LocalPlayerLocator::refresh(
    const Game& game) const {
    if (!ready()) {
        return std::nullopt;
    }
    const auto holder = game.read<std::uintptr_t>(session_holder_global_);
    const auto session =
        holder && *holder != 0
            ? game.read<std::uintptr_t>(*holder + off::kSessionHolderSession)
            : std::nullopt;
    if (!session || *session == 0) {
        return std::nullopt;
    }
    const auto player =
        game.read<std::uintptr_t>(*session + session_local_player_offset());
    if (!player || *player == 0) {
        return std::nullopt;
    }
    auto snap = read_player(game, *player);
    if (!snap) {
        return std::nullopt;
    }
    snap->session = *session;
    snap->escape_vtable = escape_vtable_;
    if (const auto the_game = game.read<std::uintptr_t>(the_game_global_);
        the_game && *the_game != 0) {
        snap->the_game = *the_game;
        snap->ingame_state = ingame_from_the_game(game, *the_game);
        find_escape_menu(game, *snap);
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
