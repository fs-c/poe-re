#include "game/player.hpp"

#include "game/log.hpp"
#include "game/offsets.hpp"
#include "game/pattern.hpp"

#include <chrono>
#include <mutex>
#include <string_view>

namespace poe {
namespace {

std::vector<std::uintptr_t> scan_code_aob(const Game& game,
                                          std::string_view aob,
                                          const char* tag) {
    const auto pattern = BytePattern::parse(aob);
    if (!pattern) {
        return {};
    }
    return game.find_pattern(*pattern, game.executable_image_regions(), 1, tag);
}

std::vector<std::uintptr_t> globals_from_rip_cmp(const Game& game,
                                                 std::string_view aob,
                                                 const char* tag) {
    // legacy: keep every RIP-rel hit; Actions already requires a unique AOB.
    std::vector<std::uintptr_t> globals;
    for (const auto hit : scan_code_aob(game, aob, tag)) {
        if (auto g = game.resolve_rip_rel32(hit, off::kRipRelCmpDisp,
                                            off::kRipRelCmpLen)) {
            globals.push_back(*g);
        }
    }
    return globals;
}

std::optional<std::uintptr_t> ingame_from_globals(
    const Game& game,
    const std::vector<std::uintptr_t>& globals) {
    for (const auto global : globals) {
        const auto the_game = game.read<std::uintptr_t>(global);
        if (!the_game || *the_game == 0) {
            continue;
        }
        const auto controller =
            game.read<std::uintptr_t>(*the_game + off::kTheGameStateController);
        if (!controller || *controller == 0) {
            continue;
        }
        const auto state = game.read<std::uintptr_t>(
            *controller + off::kGameStateControllerInGameState);
        if (!state || *state == 0) {
            continue;
        }
        const auto size =
            game.read<std::uint64_t>(*state + off::kInGameStateAllocSizeField);
        if (!size || *size != off::kInGameStateAllocSize) {
            continue;
        }
        return state;
    }
    return std::nullopt;
}

void fill_from_the_game(const Game& game,
                        const std::vector<std::uintptr_t>& globals,
                        PlayerSnapshot& snap) {
    const auto expected_vt =
        game.rva_to_va(off::kEscapeMenuControllerVtableRva);
    for (const auto global : globals) {
        const auto the_game = game.read<std::uintptr_t>(global);
        if (!the_game || *the_game == 0) {
            continue;
        }
        snap.the_game = *the_game;
        for (std::uint32_t i = 0; i < off::kGameStateSlotCount; ++i) {
            const auto slot = *the_game + off::kGameStateSlotTable +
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
    const auto player =
        game.read<std::uintptr_t>(*session + off::kSessionLocalPlayer);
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
    snap.address = player_addr;

    const auto vtable = game.read<std::uintptr_t>(player_addr);
    const auto handle_ptr =
        game.read<std::uintptr_t>(player_addr + off::kPlayerHandle);
    if (!vtable || !handle_ptr || *vtable == 0) {
        return std::nullopt;
    }
    snap.vtable = *vtable;
    snap.handle_ptr = *handle_ptr;

    if (auto handle = read_handle(game, *handle_ptr)) {
        snap.handle = *handle;
        const auto life_addr =
            get_component(game, *handle, game.rva_to_va(off::kLifeTypeNameRva));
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

void LocalPlayerLocator::reset() {
    ready_.store(false, std::memory_order_release);
    image_base_ = 0;
    session_holder_globals_.clear();
    the_game_globals_.clear();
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
    session_holder_globals_ =
        globals_from_rip_cmp(game, off::kSessionHolderAob, "SessionHolder");
    the_game_globals_ =
        globals_from_rip_cmp(game, off::kTheGameAob, "TheGame");
    const bool ok = !session_holder_globals_.empty();
    if (session_holder_globals_.size() != 1) {
        dbg("legacy SessionHolder extra_hits n=%zu",
            session_holder_globals_.size());
    }
    if (the_game_globals_.size() != 1) {
        dbg("legacy TheGame extra_hits n=%zu", the_game_globals_.size());
    }
    ready_.store(ok, std::memory_order_release);
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    dbg("ensure_globals session=%zu the_game=%zu ok=%d %lldms",
        session_holder_globals_.size(), the_game_globals_.size(), ok ? 1 : 0,
        static_cast<long long>(ms));
    return ok;
}

std::optional<PlayerSnapshot> LocalPlayerLocator::refresh(const Game& game) {
    if (!ready_.load(std::memory_order_acquire) ||
        game.image_base() != image_base_) {
        return std::nullopt;
    }
    const auto ingame = ingame_from_globals(game, the_game_globals_);
    for (const auto global : session_holder_globals_) {
        auto snap = player_from_holder_global(game, global);
        if (!snap) {
            continue;
        }
        if (ingame) {
            snap->ingame_state = *ingame;
        }
        fill_from_the_game(game, the_game_globals_, *snap);
        return snap;
    }
    return std::nullopt;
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
