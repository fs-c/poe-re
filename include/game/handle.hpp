#pragma once

#include "game/game.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace poe {

struct GameObjectHandle {
    std::uintptr_t address = 0;
    std::uintptr_t object_ref = 0;
    std::uintptr_t game_object = 0;
    std::uintptr_t slots = 0;
};

enum class Component : std::uint8_t {
    Actor = 0,
    Base,
    Buffs,
    Charges,
    Flask,
    Inventories,
    Life,
    Mods,
    ObjectMagicProperties,
    Monster,
    PetAi,
    Player,
    Render,
    Tincture,
    AreaTransition,
    Animated,
    Targetable,
    WorldItem,
    Count
};

inline constexpr std::array<std::string_view,
                            static_cast<std::size_t>(Component::Count)>
    kComponentNames = {
        "Actor",
        "Base",
        "Buffs",
        "Charges",
        "Flask",
        "Inventories",
        "Life",
        "Mods",
        "ObjectMagicProperties",
        "Monster",
        "PetAi",
        "Player",
        "Render",
        "Tincture",
        "AreaTransition",
        "Animated",
        "Targetable",
        "WorldItem",
};

std::optional<GameObjectHandle> read_handle(const Game& game,
                                            std::uintptr_t handle_addr);

// Scan Get*Component thunks; store the LEA'd type-name VA as the map key.
// Also learns session area / local-player from UseFlaskSlot. Scanner thread
// only. Requires Life and Monster.
bool ensure_component_getters(const Game& game);

[[nodiscard]] std::uint32_t session_area_offset();
[[nodiscard]] std::uint32_t session_local_player_offset();

// One read of the component map, then every learned type on this object.
struct ComponentSet {
    std::array<std::uintptr_t, static_cast<std::size_t>(Component::Count)> ptr{};

    [[nodiscard]] std::uintptr_t get(Component type) const {
        return ptr[static_cast<std::size_t>(type)];
    }
};

ComponentSet read_components(const Game& game, const GameObjectHandle& handle);

std::optional<std::uintptr_t> get_component(const Game& game,
                                            const GameObjectHandle& handle,
                                            Component type);

inline bool has_component(const Game& game,
                          const GameObjectHandle& handle,
                          Component type) {
    const auto c = get_component(game, handle, type);
    return c && *c != 0;
}

// Metadata path of an entity (GameObject address), e.g.
// "Metadata/MiscellaneousObjects/WorldItem".
std::optional<std::wstring> read_entity_path(const Game& game,
                                             std::uintptr_t entity);

std::optional<std::wstring> read_std_wstring(const Game& game,
                                             std::uintptr_t obj,
                                             std::uint32_t name_off,
                                             std::uint32_t size_off,
                                             std::uint32_t cap_off,
                                             std::size_t max_chars = 64);

}  // namespace poe
