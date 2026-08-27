#include "game/handle.hpp"

#include "game/log.hpp"
#include "game/offsets.hpp"

#ifdef _MSC_VER
#include <intrin.h>
#endif

#include <cstdint>

namespace poe {
namespace {

constexpr int kMaxSlot = 512;
constexpr std::size_t kMaxBuckets = 4096;
constexpr std::size_t kMaxMapBytes = 0x4000;

std::uint64_t fnv1a_pointer(std::uintptr_t value) {
    auto bytes = value;
    std::uint64_t hash = 0xcbf29ce484222325ull;
    for (int i = 0; i < 8; ++i) {
        hash ^= bytes & 0xff;
        hash *= 0x100000001b3ull;
        bytes >>= 8;
    }
    return hash;
}

std::uint64_t golden_mix(std::uint64_t hash) {
    std::uint64_t hi = 0;
#ifdef _MSC_VER
    const auto lo = _umul128(hash, 0x9e3779b97f4a7c15ull, &hi);
#else
    const unsigned __int128 prod =
        static_cast<unsigned __int128>(hash) * 0x9e3779b97f4a7c15ull;
    const auto lo = static_cast<std::uint64_t>(prod);
    hi = static_cast<std::uint64_t>(prod >> 64);
#endif
    return lo ^ hi;
}

std::optional<std::uintptr_t> lookup_hash(const Game& game,
                                          std::uintptr_t map,
                                          std::uintptr_t slots,
                                          std::uintptr_t type_name_va) {
    const auto entries = game.read<std::uintptr_t>(map + 0x00);
    const auto sentinel = game.read<std::uintptr_t>(map + 0x08);
    const auto buckets = game.read<std::uintptr_t>(map + 0x18);
    const auto buckets_end = game.read<std::uintptr_t>(map + 0x20);
    const auto shift = game.read<std::uint8_t>(map + 0x3E);
    if (!entries || !sentinel || !buckets || !buckets_end || !shift) {
        return std::nullopt;
    }
    if (*entries == 0 || *entries == *sentinel || *buckets == 0 ||
        *buckets_end <= *buckets) {
        return std::nullopt;
    }

    const auto bucket_bytes = *buckets_end - *buckets;
    if ((bucket_bytes & 7) != 0 || bucket_bytes / 8 > kMaxBuckets ||
        bucket_bytes < 8) {
        return std::nullopt;
    }
    const auto bucket_count = bucket_bytes / 8;

    const auto mixed = golden_mix(fnv1a_pointer(type_name_va));
    auto tag = static_cast<std::uint32_t>(mixed & 0xff) | 0x100u;
    auto index = (mixed >> (*shift & 0x3f)) % bucket_count;

    for (std::size_t probe = 0; probe < bucket_count; ++probe) {
        const auto bucket = *buckets + index * 8;
        const auto stored_tag = game.read<std::uint32_t>(bucket);
        const auto entry_index = game.read<std::uint32_t>(bucket + 4);
        if (!stored_tag || !entry_index) {
            return std::nullopt;
        }
        if (*stored_tag == tag) {
            const auto entry =
                *entries + static_cast<std::uintptr_t>(*entry_index) * 0x10;
            const auto key =
                game.read<std::uintptr_t>(entry + off::kComponentMapKey);
            const auto slot =
                game.read<std::int32_t>(entry + off::kComponentMapSlot);
            if (key && slot && *key == type_name_va && *slot >= 0 &&
                *slot <= kMaxSlot) {
                return game.read<std::uintptr_t>(
                    slots + static_cast<std::uintptr_t>(*slot) * 8);
            }
        } else if (*stored_tag < tag) {
            return std::nullopt;
        }
        tag += 0x100;
        index = (index + 1) % bucket_count;
    }
    return std::nullopt;
}

std::optional<std::uintptr_t> lookup_linear(const Game& game,
                                            std::uintptr_t map,
                                            std::uintptr_t slots,
                                            std::uintptr_t type_name_va) {
    const auto begin = game.read<std::uintptr_t>(map + 0x00);
    const auto end = game.read<std::uintptr_t>(map + 0x08);
    if (!begin || !end || *begin == 0 || *end <= *begin ||
        (*end - *begin) > kMaxMapBytes) {
        return std::nullopt;
    }
    for (auto p = *begin; p + off::kComponentMapEntrySize <= *end;
         p += off::kComponentMapEntrySize) {
        const auto key = game.read<std::uintptr_t>(p + off::kComponentMapKey);
        const auto slot = game.read<std::int32_t>(p + off::kComponentMapSlot);
        if (key && slot && *key == type_name_va && *slot >= 0 &&
            *slot <= kMaxSlot) {
            return game.read<std::uintptr_t>(
                slots + static_cast<std::uintptr_t>(*slot) * 8);
        }
    }
    return std::nullopt;
}

}  // namespace

std::optional<GameObjectHandle> read_handle(const Game& game,
                                            std::uintptr_t handle_addr) {
    if (handle_addr == 0) {
        return std::nullopt;
    }
    const auto object_ref =
        game.read<std::uintptr_t>(handle_addr + off::kHandleObjectRef);
    const auto slots =
        game.read<std::uintptr_t>(handle_addr + off::kHandleComponentSlots);
    if (!object_ref || !slots || *object_ref == 0 || *slots == 0) {
        return std::nullopt;
    }
    const auto game_object =
        game.read<std::uintptr_t>(*object_ref + off::kObjectRefGameObject);
    if (!game_object || *game_object == 0) {
        return std::nullopt;
    }
    GameObjectHandle h{};
    h.address = handle_addr;
    h.object_ref = *object_ref;
    h.game_object = *game_object;
    h.slots = *slots;
    return h;
}

std::optional<std::uintptr_t> get_component(const Game& game,
                                            const GameObjectHandle& handle,
                                            std::uintptr_t type_name_va) {
    if (handle.game_object == 0 || handle.slots == 0 || type_name_va == 0) {
        return std::nullopt;
    }
    const auto map = handle.game_object + off::kGameObjectComponentMap;
    if (auto hit = lookup_hash(game, map, handle.slots, type_name_va)) {
        return hit;
    }
    // legacy: second interpretation of the same map bytes if the hash probe misses.
    auto hit = lookup_linear(game, map, handle.slots, type_name_va);
    static unsigned hits = 0;
    static unsigned misses = 0;
    if (hit) {
        dbg_legacy("lookup_linear hit", hits);
    } else {
        dbg_legacy("lookup_linear miss", misses, 128);
    }
    return hit;
}

std::optional<std::wstring> read_std_wstring(const Game& game,
                                             std::uintptr_t obj,
                                             std::uint32_t name_off,
                                             std::uint32_t size_off,
                                             std::uint32_t cap_off) {
    const auto size = game.read<std::uint64_t>(obj + size_off);
    const auto cap = game.read<std::uint64_t>(obj + cap_off);
    if (!size || !cap) {
        return std::nullopt;
    }
    std::uintptr_t data = obj + name_off;
    if (*cap > 7) {
        const auto heap = game.read<std::uintptr_t>(obj + name_off);
        if (!heap || *heap == 0) {
            return std::nullopt;
        }
        data = *heap;
    }
    const auto n = *size > 64 ? 64 : static_cast<std::size_t>(*size);
    return game.read_utf16(data, n + 1);
}

}  // namespace poe
