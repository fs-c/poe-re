#include "game/handle.hpp"

#include "game/log.hpp"
#include "game/offsets.hpp"
#include "game/pattern.hpp"

#include <array>
#include <cstddef>
#include <cstring>
#include <mutex>
#include <span>

namespace poe {
namespace {

constexpr std::size_t kMaxComponentMapEntries = 256;

std::mutex g_mu;
std::uintptr_t g_image_base = 0;
std::array<std::uintptr_t, static_cast<std::size_t>(Component::Count)>
    g_type_keys{};
std::uint32_t g_session_area = 0;
std::uint32_t g_session_local_player = 0;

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

bool learn_session_offsets(const Game& game) {
    const auto hit = game.find_unique_code(off::kUseFlaskSlotAob, "UseFlaskSlot");
    if (!hit) {
        return false;
    }

    const auto area =
        game.read<std::int32_t>(*hit + off::kUseFlaskSlotAreaDisp);
    if (!area || !plausible_session_disp(*area)) {
        dbg("UseFlaskSlot area disp=%d rejected", area ? *area : -1);
        return false;
    }

    const auto local_pat = BytePattern::parse(off::kUseFlaskSlotLocalPlayerAob);
    if (!local_pat) {
        return false;
    }
    std::uint8_t buf[off::kUseFlaskSlotScanBytes];
    if (!game.read(*hit, buf, sizeof(buf))) {
        dbg("UseFlaskSlot body read failed");
        return false;
    }
    const auto pos = local_pat->find_all(std::span<const std::uint8_t>(buf));
    if (pos.size() != 1) {
        dbg("UseFlaskSlot local-player AOB hits=%zu", pos.size());
        return false;
    }
    std::int32_t player = 0;
    std::memcpy(&player, buf + pos[0] + off::kUseFlaskSlotLocalPlayerDisp,
                sizeof(player));
    if (!plausible_session_disp(player) || player == *area) {
        dbg("UseFlaskSlot local-player disp=%d rejected", player);
        return false;
    }

    g_session_area = static_cast<std::uint32_t>(*area);
    g_session_local_player = static_cast<std::uint32_t>(player);
    dbg("session area=0x%X local_player=0x%X", g_session_area,
        g_session_local_player);
    return true;
}

std::size_t keyed_count() {
    std::size_t n = 0;
    for (const auto key : g_type_keys) {
        if (key != 0) {
            ++n;
        }
    }
    return n;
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

bool ensure_component_getters(const Game& game) {
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_image_base == game.image_base() &&
        g_type_keys[static_cast<std::size_t>(Component::Life)] != 0 &&
        g_type_keys[static_cast<std::size_t>(Component::Monster)] != 0 &&
        g_session_area != 0 && g_session_local_player != 0) {
        return true;
    }
    g_type_keys.fill(0);
    g_session_area = 0;
    g_session_local_player = 0;
    g_image_base = game.image_base();

    const auto hits = game.find_code(off::kGetComponentThunkAob, "GetComponent");

    for (const auto hit : hits) {
        const auto name_va =
            game.resolve_rip_rel32(hit + off::kGetComponentThunkLea, 3, 7);
        if (!name_va) {
            continue;
        }
        const auto name = game.read_ascii(*name_va, 32);
        if (!name) {
            continue;
        }
        const auto kind = component_from_name(*name);
        if (!kind) {
            continue;
        }
        const auto idx = static_cast<std::size_t>(*kind);
        if (g_type_keys[idx] != 0) {
            dbg("GetComponent duplicate %.*s", static_cast<int>(name->size()),
                name->data());
            continue;
        }
        g_type_keys[idx] = *name_va;
    }
    const bool session = learn_session_offsets(game);
    const bool life =
        g_type_keys[static_cast<std::size_t>(Component::Life)] != 0;
    const bool monster =
        g_type_keys[static_cast<std::size_t>(Component::Monster)] != 0;
    if (!life || !monster) {
        for (std::size_t i = 0; i < kComponentNames.size(); ++i) {
            if (g_type_keys[i] == 0) {
                dbg("component key missing %.*s",
                    static_cast<int>(kComponentNames[i].size()),
                    kComponentNames[i].data());
            }
        }
    }
    dbg("component keys %zu/%zu thunks=%zu area=0x%X player=0x%X",
        keyed_count(), kComponentNames.size(), hits.size(), g_session_area,
        g_session_local_player);
    return life && monster && session;
}

std::uint32_t session_area_offset() {
    std::lock_guard<std::mutex> lock(g_mu);
    return g_session_area;
}

std::uint32_t session_local_player_offset() {
    std::lock_guard<std::mutex> lock(g_mu);
    return g_session_local_player;
}

struct ComponentMapEntry {
    std::uintptr_t key = 0;
    std::int32_t slot = 0;
    std::int32_t pad = 0;
};

static_assert(sizeof(ComponentMapEntry) == off::kComponentMapEntrySize);
static_assert(offsetof(ComponentMapEntry, key) == off::kComponentMapKey);
static_assert(offsetof(ComponentMapEntry, slot) == off::kComponentMapSlot);

ComponentSet read_components(const Game& game, const GameObjectHandle& handle) {
    ComponentSet out{};
    if (handle.address == 0 || handle.game_object == 0 || handle.slots == 0) {
        return out;
    }
    std::array<std::uintptr_t, static_cast<std::size_t>(Component::Count)> keys{};
    {
        std::lock_guard<std::mutex> lock(g_mu);
        keys = g_type_keys;
    }

    const auto begin = game.read<std::uintptr_t>(
        handle.game_object + off::kGameObjectComponentMap);
    const auto end = game.read<std::uintptr_t>(
        handle.game_object + off::kGameObjectComponentMapEnd);
    if (!begin || !end || !plausible_ptr(*begin) || !plausible_ptr(*end) ||
        *end < *begin) {
        return out;
    }
    const auto bytes = *end - *begin;
    if (bytes % off::kComponentMapEntrySize != 0) {
        return out;
    }
    const auto n = bytes / off::kComponentMapEntrySize;
    if (n == 0 || n > kMaxComponentMapEntries) {
        return out;
    }

    ComponentMapEntry entries[kMaxComponentMapEntries];
    if (!game.read(*begin, entries, static_cast<std::size_t>(n) * sizeof(entries[0]))) {
        return out;
    }

    std::int32_t slot_of[static_cast<std::size_t>(Component::Count)];
    for (auto& slot : slot_of) {
        slot = -1;
    }
    for (std::uint64_t i = 0; i < n; ++i) {
        if (entries[i].slot < 0) {
            continue;
        }
        for (std::size_t t = 0; t < keys.size(); ++t) {
            if (slot_of[t] == -1 && keys[t] != 0 &&
                entries[i].key == keys[t]) {
                slot_of[t] = entries[i].slot;
            }
        }
    }
    for (std::size_t t = 0; t < keys.size(); ++t) {
        if (slot_of[t] < 0) {
            continue;
        }
        const auto ptr = game.read<std::uintptr_t>(
            handle.slots + static_cast<std::uint32_t>(slot_of[t]) * 8);
        if (ptr && *ptr != 0) {
            out.ptr[t] = *ptr;
        }
    }
    return out;
}

std::optional<std::uintptr_t> get_component(const Game& game,
                                            const GameObjectHandle& handle,
                                            Component type) {
    if (type >= Component::Count) {
        return std::nullopt;
    }
    const auto ptr = read_components(game, handle).get(type);
    if (ptr == 0) {
        return std::nullopt;
    }
    return ptr;
}

std::optional<std::wstring> read_std_wstring(const Game& game,
                                             std::uintptr_t obj,
                                             std::uint32_t name_off,
                                             std::uint32_t size_off,
                                             std::uint32_t cap_off,
                                             std::size_t max_chars) {
    if (max_chars == 0 || max_chars > 512) {
        max_chars = 64;
    }
    const auto size = game.read<std::uint64_t>(obj + size_off);
    const auto cap = game.read<std::uint64_t>(obj + cap_off);
    if (!size || !cap || *size == 0 || *size > 512 || *cap > 512 ||
        *cap < *size) {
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
    const auto n =
        *size > max_chars ? max_chars : static_cast<std::size_t>(*size);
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
