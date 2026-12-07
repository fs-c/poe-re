#include "game/handle.hpp"

#include "base/event_log.hpp"
#include "game/offsets.hpp"
#include "game/pattern.hpp"

#include <array>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <span>
#include <string>
#include <unordered_map>
#include <vector>

namespace poe {
namespace {

constexpr std::size_t kMaxComponentMapEntries = 256;

struct Learned {
    std::array<std::uintptr_t, static_cast<std::size_t>(Component::Count)>
        keys{};
    std::uint32_t session_area = 0;
    std::uint32_t session_local_player = 0;
};

// Written by learn_components on the scanner thread before the locator
// publishes ready (release); read by the other threads only after (acquire).
Learned g_learned;

std::optional<Component> component_from_name(std::string_view name) {
    for (std::size_t i = 0; i < kComponentNames.size(); ++i) {
        if (kComponentNames[i] == name) {
            return static_cast<Component>(i);
        }
    }
    return std::nullopt;
}

bool plausible_session_disp(std::int32_t disp) {
    return disp >= 0x100 && disp < 0x20000 && (disp & 7) == 0;
}

bool learn_session_offsets(const Game& game, Learned& out) {
    const auto hit = game.find_unique_code(off::kUseFlaskSlotAob, "UseFlaskSlot");
    if (!hit) {
        return false;
    }
    const auto area =
        game.read<std::int32_t>(*hit + off::kUseFlaskSlotAreaDisp);
    if (!area || !plausible_session_disp(*area)) {
        auto e = events().event("scan");
        e.add("what", "rejected").add("tag", "UseFlaskSlot area disp").add("disp", area ? *area : -1);
        events().write(std::move(e));
        return false;
    }

    const auto local_pat = BytePattern::parse(off::kUseFlaskSlotLocalPlayerAob);
    std::uint8_t buf[off::kUseFlaskSlotScanBytes];
    if (!local_pat || !game.read(*hit, buf, sizeof(buf))) {
        auto e = events().event("scan");
        e.add("what", "rejected").add("tag", "UseFlaskSlot body unreadable");
        events().write(std::move(e));
        return false;
    }
    const auto pos = local_pat->find_all(std::span<const std::uint8_t>(buf));
    if (pos.size() != 1) {
        auto e = events().event("scan");
        e.add("what", "not_unique").add("tag", "UseFlaskSlot local-player");
        e.add("hits", std::uint64_t{pos.size()});
        events().write(std::move(e));
        return false;
    }
    std::int32_t player = 0;
    std::memcpy(&player, buf + pos[0] + off::kUseFlaskSlotLocalPlayerDisp,
                sizeof(player));
    if (!plausible_session_disp(player) || player == *area) {
        auto e = events().event("scan");
        e.add("what", "rejected").add("tag", "UseFlaskSlot local-player disp").add("disp", player);
        events().write(std::move(e));
        return false;
    }
    out.session_area = static_cast<std::uint32_t>(*area);
    out.session_local_player = static_cast<std::uint32_t>(player);
    return true;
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
    return GameObjectHandle{handle_addr, *object_ref, *game_object, *slots};
}

bool learn_components(const Game& game) {
    Learned learned;
    const auto hits = game.find_code(off::kGetComponentThunkAob, "GetComponent");
    for (const auto hit : hits) {
        const auto name_va =
            game.resolve_rip_rel32(hit + off::kGetComponentThunkLea, 3, 7);
        const auto name = name_va ? game.read_ascii(*name_va, 32) : std::nullopt;
        const auto kind = name ? component_from_name(*name) : std::nullopt;
        if (!kind) {
            continue;
        }
        auto& key = learned.keys[static_cast<std::size_t>(*kind)];
        if (key != 0) {
            auto e = events().event("scan");
            e.add("what", "component_twice").add("component", *name);
            events().write(std::move(e));
            continue;
        }
        key = *name_va;
    }
    std::size_t keyed = 0;
    std::vector<std::string> missing;
    for (std::size_t i = 0; i < kComponentNames.size(); ++i) {
        if (learned.keys[i] != 0) {
            ++keyed;
        } else {
            missing.emplace_back(kComponentNames[i]);
        }
    }
    const bool session = learn_session_offsets(game, learned);
    auto e = events().event("scan");
    e.add("what", "components").add("keyed", std::uint64_t{keyed});
    e.add("of", std::uint64_t{kComponentNames.size()}).add("missing", missing);
    e.add("thunks", std::uint64_t{hits.size()}).hex("session_area", learned.session_area);
    e.hex("session_player", learned.session_local_player);
    events().write(std::move(e));
    // Every component is needed: a missing one would read as absent on
    // every entity.
    if (keyed != kComponentNames.size() || !session) {
        return false;
    }
    g_learned = learned;
    return true;
}

std::uint32_t session_area_offset() {
    return g_learned.session_area;
}

std::uint32_t session_local_player_offset() {
    return g_learned.session_local_player;
}

struct ComponentMapEntry {
    std::uintptr_t key = 0;
    std::int32_t slot = 0;
    std::int32_t pad = 0;
};

static_assert(sizeof(ComponentMapEntry) == off::kComponentMapEntrySize);
static_assert(offsetof(ComponentMapEntry, key) == off::kComponentMapKey);
static_assert(offsetof(ComponentMapEntry, slot) == off::kComponentMapSlot);

// The entity's component map; its entry count, 0 when unreadable.
static std::size_t read_component_entries(const Game& game, const GameObjectHandle& handle,
                                   ComponentMapEntry (&entries)[kMaxComponentMapEntries]) {
    if (handle.address == 0 || handle.game_object == 0 || handle.slots == 0) {
        return 0;
    }
    const auto begin = game.read<std::uintptr_t>(
        handle.game_object + off::kGameObjectComponentMap);
    const auto end = game.read<std::uintptr_t>(
        handle.game_object + off::kGameObjectComponentMapEnd);
    if (!begin || !end || !plausible_ptr(*begin) || !plausible_ptr(*end) ||
        *end < *begin) {
        return 0;
    }
    const auto bytes = *end - *begin;
    const auto n = bytes / off::kComponentMapEntrySize;
    if (bytes % off::kComponentMapEntrySize != 0 || n == 0 ||
        n > kMaxComponentMapEntries) {
        return 0;
    }
    if (!game.read(*begin, entries, static_cast<std::size_t>(n) * sizeof(entries[0]))) {
        return 0;
    }
    return static_cast<std::size_t>(n);
}

ComponentSet read_components(const Game& game, const GameObjectHandle& handle) {
    ComponentSet out{};
    ComponentMapEntry entries[kMaxComponentMapEntries];
    const std::size_t n = read_component_entries(game, handle, entries);
    out.read = n > 0;
    const auto& keys = g_learned.keys;
    for (std::size_t t = 0; t < keys.size(); ++t) {
        for (std::size_t i = 0; i < n; ++i) {
            if (entries[i].key != keys[t] || entries[i].slot < 0) {
                continue;
            }
            const auto ptr = game.read<std::uintptr_t>(
                handle.slots + static_cast<std::uint32_t>(entries[i].slot) * 8);
            out.ptr[t] = ptr.value_or(0);
            break;
        }
    }
    return out;
}

std::vector<std::string> read_component_names(const Game& game,
                                              const GameObjectHandle& handle) {
    // A key is the address of its type name's literal: the same for the life
    // of the process.
    static std::mutex mu;
    static std::unordered_map<std::uintptr_t, std::string> names;
    ComponentMapEntry entries[kMaxComponentMapEntries];
    const std::size_t n = read_component_entries(game, handle, entries);
    std::vector<std::string> out;
    out.reserve(n);
    std::lock_guard<std::mutex> lock(mu);
    for (std::size_t i = 0; i < n; ++i) {
        auto it = names.find(entries[i].key);
        if (it == names.end()) {
            auto name = game.pointer_in_image(entries[i].key)
                            ? game.read_ascii(entries[i].key, 64)
                            : std::nullopt;
            if (!name) {
                continue;
            }
            it = names.emplace(entries[i].key, std::move(*name)).first;
        }
        out.push_back(it->second);
    }
    return out;
}

std::optional<std::wstring> read_std_wstring(const Game& game,
                                             std::uintptr_t obj,
                                             std::uint32_t name_off,
                                             std::uint32_t size_off,
                                             std::uint32_t cap_off,
                                             std::size_t max_chars) {
    constexpr std::uint64_t kMaxLen = 512;
    const auto size = game.read<std::uint64_t>(obj + size_off);
    const auto cap = game.read<std::uint64_t>(obj + cap_off);
    if (!size || !cap || *size == 0 || *size > kMaxLen || *cap > kMaxLen ||
        *cap < *size) {
        return std::nullopt;
    }
    // Inline buffer while the capacity fits it (8 wchar_t), else a pointer.
    std::uintptr_t data = obj + name_off;
    if (*cap > 7) {
        const auto heap = game.read<std::uintptr_t>(obj + name_off);
        if (!heap || *heap == 0) {
            return std::nullopt;
        }
        data = *heap;
    }
    const auto n = (std::min)(static_cast<std::size_t>(*size), max_chars);
    std::wstring out(n, L'\0');
    if (!game.read(data, out.data(), n * sizeof(wchar_t))) {
        return std::nullopt;
    }
    return out;
}

std::optional<std::wstring> read_entity_path(const Game& game,
                                             std::uintptr_t entity) {
    const auto details = game.read<std::uintptr_t>(entity + off::kEntityDetails);
    if (!details || !plausible_ptr(*details)) {
        return std::nullopt;
    }
    return read_std_wstring(game, *details, off::kEntityDetailsPath,
                            off::kEntityDetailsPathSize,
                            off::kEntityDetailsPathCap, 192);
}

}  // namespace poe
