#pragma once

#include "game/game.hpp"

#include <array>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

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
    TriggerableBlockage,
    Chest,
    Transitionable,
    MinimapIcon,
    Stats,
    Count
};

inline constexpr std::array<std::string_view,
                            static_cast<std::size_t>(Component::Count)>
    kComponentNames = {
        "Actor",          "Base",
        "Buffs",          "Charges",
        "Flask",          "Life",
        "Mods",           "ObjectMagicProperties",
        "Monster",        "PetAi",
        "Player",         "Render",
        "Tincture",       "AreaTransition",
        "Animated",       "Targetable",
        "WorldItem",       "TriggerableBlockage",
        "Chest",          "Transitionable",
        "MinimapIcon",    "Stats",
};

std::optional<GameObjectHandle> read_handle(const Game& game,
                                            std::uintptr_t handle_addr);

// Scans the Get*Component thunks and keys each component by the type-name
// VA it LEAs, and learns the session's area and local-player displacements
// from UseFlaskSlot. Scanner thread, before LocalPlayerLocator is ready;
// everything below reads what it learned only after that.
bool learn_components(const Game& game);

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

// The type name of every component on the object (Positioned, Life, ...), in
// the map's order; ones whose name cannot be read are left out.
std::vector<std::string> read_component_names(const Game& game,
                                              const GameObjectHandle& handle);

// One component, 0 when the object has none.
[[nodiscard]] inline std::uintptr_t component(const Game& game,
                                              const GameObjectHandle& handle,
                                              Component type) {
    return read_components(game, handle).get(type);
}

// Metadata path of an entity, e.g. "Metadata/MiscellaneousObjects/WorldItem".
std::optional<std::wstring> read_entity_path(const Game& game,
                                             std::uintptr_t entity);

// MSVC std::wstring embedded in `obj`.
std::optional<std::wstring> read_std_wstring(const Game& game,
                                             std::uintptr_t obj,
                                             std::uint32_t name_off,
                                             std::uint32_t size_off,
                                             std::uint32_t cap_off,
                                             std::size_t max_chars = 64);

}  // namespace poe
