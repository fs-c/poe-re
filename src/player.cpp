#include "poe/player.hpp"

#include "poe/offsets.hpp"
#include "poe/pattern.hpp"

#include <string_view>

namespace poe {
namespace {

std::optional<GameObjectHandle> handle_from_pointer(const Process& proc, std::uintptr_t maybe_ptr) {
    if (maybe_ptr == 0) {
        return std::nullopt;
    }
    if (auto h = read_handle(proc, maybe_ptr)) {
        return h;
    }
    const auto inner = proc.read<std::uintptr_t>(maybe_ptr);
    if (!inner || *inner == 0) {
        return std::nullopt;
    }
    return read_handle(proc, *inner);
}

std::vector<std::uintptr_t> scan_code_aob(const Process& proc, std::string_view aob) {
    const auto pattern = BytePattern::parse(aob);
    if (!pattern) {
        return {};
    }
    return proc.find_pattern(*pattern, proc.executable_image_regions(), 1);
}

std::vector<std::uintptr_t> globals_from_rip_cmp(const Process& proc, std::string_view aob) {
    std::vector<std::uintptr_t> globals;
    for (const auto hit : scan_code_aob(proc, aob)) {
        if (auto g = proc.resolve_rip_rel32(hit, off::kRipRelCmpDisp, off::kRipRelCmpLen)) {
            globals.push_back(*g);
        }
    }
    return globals;
}

std::optional<std::uintptr_t> ingame_from_globals(const Process& proc,
                                                  const std::vector<std::uintptr_t>& globals) {
    for (const auto global : globals) {
        const auto game = proc.read<std::uintptr_t>(global);
        if (!game || *game == 0) {
            continue;
        }
        const auto controller = proc.read<std::uintptr_t>(*game + off::kTheGameStateController);
        if (!controller || *controller == 0) {
            continue;
        }
        const auto state = proc.read<std::uintptr_t>(*controller + off::kGameStateControllerInGameState);
        if (!state || *state == 0) {
            continue;
        }
        const auto size = proc.read<std::uint64_t>(*state + off::kInGameStateAllocSizeField);
        if (!size || *size != off::kInGameStateAllocSize) {
            continue;
        }
        return state;
    }
    return std::nullopt;
}

std::optional<PlayerSnapshot> player_from_holder_global(const Process& proc, std::uintptr_t global) {
    const auto holder = proc.read<std::uintptr_t>(global);
    if (!holder || *holder == 0) {
        return std::nullopt;
    }
    const auto session = proc.read<std::uintptr_t>(*holder + off::kSessionHolderSession);
    if (!session || *session == 0) {
        return std::nullopt;
    }
    const auto player = proc.read<std::uintptr_t>(*session + off::kSessionLocalPlayer);
    if (!player || *player == 0) {
        return std::nullopt;
    }
    auto snap = read_player(proc, *player);
    if (!snap) {
        return std::nullopt;
    }
    snap->session = *session;
    return snap;
}

} // namespace

std::optional<PlayerSnapshot> read_player(const Process& proc, std::uintptr_t player_addr) {
    if (player_addr == 0) {
        return std::nullopt;
    }
    PlayerSnapshot snap{};
    snap.address = player_addr;

    const auto vtable = proc.read<std::uintptr_t>(player_addr);
    const auto handle_ptr = proc.read<std::uintptr_t>(player_addr + off::kPlayerHandle);
    if (!vtable || !handle_ptr || *vtable == 0) {
        return std::nullopt;
    }
    snap.vtable = *vtable;
    snap.handle_ptr = *handle_ptr;

    if (auto handle = handle_from_pointer(proc, *handle_ptr)) {
        snap.handle = *handle;
        const auto life_addr = get_component(proc, *handle, proc.rva_to_va(off::kLifeTypeNameRva));
        if (life_addr && *life_addr != 0) {
            snap.life = read_life(proc, *life_addr);
        }
    }

    if (auto name = read_std_wstring(proc, player_addr, off::kPlayerName, off::kPlayerNameSize,
                                     off::kPlayerNameCap)) {
        snap.name = *name;
    }
    return snap;
}

std::vector<std::uintptr_t> scan_session_holder(const Process& proc) {
    return scan_code_aob(proc, off::kSessionHolderAob);
}

void LocalPlayerLocator::reset() {
    image_base_ = 0;
    session_holder_globals_.clear();
    the_game_globals_.clear();
}

bool LocalPlayerLocator::ensure_globals(const Process& proc) {
    if (proc.image_base() != image_base_) {
        reset();
        image_base_ = proc.image_base();
    }
    if (!session_holder_globals_.empty()) {
        return true;
    }
    session_holder_globals_ = globals_from_rip_cmp(proc, off::kSessionHolderAob);
    the_game_globals_ = globals_from_rip_cmp(proc, off::kTheGameAob);
    return !session_holder_globals_.empty();
}

std::optional<PlayerSnapshot> LocalPlayerLocator::refresh(const Process& proc) {
    if (!ensure_globals(proc)) {
        return std::nullopt;
    }
    const auto ingame = ingame_from_globals(proc, the_game_globals_);
    for (const auto global : session_holder_globals_) {
        auto snap = player_from_holder_global(proc, global);
        if (!snap) {
            continue;
        }
        if (ingame) {
            snap->ingame_state = *ingame;
        }
        return snap;
    }
    return std::nullopt;
}

std::optional<PlayerSnapshot> find_local_player(const Process& proc) {
    LocalPlayerLocator locator;
    return locator.refresh(proc);
}

} // namespace poe
