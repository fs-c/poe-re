#pragma once

#include "game/game.hpp"
#include "model/item.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace poe {

// Localized base type name from the Base component ("Holy Chainmail").
// Empty when unreadable.
std::string read_item_type_name(const Game& game, std::uintptr_t base);

// The mods of an item's Mods component; empty when unreadable.
std::optional<ItemMods> read_item_mods(const Game& game, std::uintptr_t mods);

// `world_item` is the WorldItem component of the ground entity. Empty when
// the name or rarity is unreadable.
std::optional<GroundItem> read_ground_item(const Game& game,
                                           std::uintptr_t world_item);

}  // namespace poe
