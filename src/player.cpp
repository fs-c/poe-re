#include "poe/player.hpp"

#include "poe/offsets.hpp"
#include "poe/pattern.hpp"

namespace poe {
namespace {

BytePattern make_vtable_pattern(std::uintptr_t vtable) {
    auto pat = BytePattern::from_bytes(std::vector<std::uint8_t>(8, 0), std::vector<std::uint8_t>(8, 0));
    pat.put_u64(0, vtable);
    return pat;
}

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

std::optional<PlayerSnapshot> find_local_player(const Process& proc) {
    const auto vtable = proc.rva_to_va(off::kInGameStateVtableRva);
    const auto hits = proc.find_pattern(make_vtable_pattern(vtable), proc.readable_data_regions(), 8);
    for (const auto state : hits) {
        const auto size = proc.read<std::uint64_t>(state + off::kInGameStateAllocSizeField);
        if (!size || *size != off::kInGameStateAllocSize) {
            continue;
        }
        const auto session = proc.read<std::uintptr_t>(state + off::kInGameStateSession);
        if (!session || *session == 0) {
            continue;
        }
        const auto player = proc.read<std::uintptr_t>(*session + off::kSessionLocalPlayer);
        if (!player || *player == 0) {
            continue;
        }
        auto snap = read_player(proc, *player);
        if (!snap) {
            continue;
        }
        snap->ingame_state = state;
        snap->session = *session;
        return snap;
    }
    return std::nullopt;
}

} // namespace poe
