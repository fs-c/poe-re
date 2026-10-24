#pragma once

#include "game/game.hpp"
#include "game/handle.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace poe {

// Localized base type name from the Base component ("Holy Chainmail").
// Empty when unreadable.
std::string read_item_type_name(const Game& game, std::uintptr_t base);

// An item lying on the ground: a WorldItem entity whose component points at
// the item entity.
struct GroundItem {
    std::int32_t id = 0;  // WorldItem entity id, what the player clicks
    std::int32_t grid_x = 0;
    std::int32_t grid_y = 0;
    std::string name;
    // Mods rarity: 1 Normal, 2 Magic, 3 Rare, 4 Unique (3 and 4 unconfirmed).
    std::int32_t rarity = 0;
    // Item metadata path, e.g. "Metadata/Items/Armours/BodyArmours/BodyStrInt7".
    std::string path;
};

[[nodiscard]] const char* item_rarity_name(std::int32_t rarity);

// `world_item` is the WorldItem component of the ground entity.
std::optional<GroundItem> read_ground_item(const Game& game,
                                           std::uintptr_t world_item);

}  // namespace poe
