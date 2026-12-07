#pragma once

#include "model/grid.hpp"

#include <cstdint>
#include <string>
#include <vector>

namespace poe {

// Rarity of items (Mods) and monsters (ObjectMagicProperties).
inline constexpr std::uint8_t kRarityNormal = 0;
inline constexpr std::uint8_t kRarityMagic = 1;
inline constexpr std::uint8_t kRarityRare = 2;
inline constexpr std::uint8_t kRarityUnique = 3;
inline constexpr const char* kRarityNames[] = {"Normal", "Magic", "Rare",
                                               "Unique"};

// One mod rolled on an item: its Mods.dat Id and its rolled values.
struct ItemMod {
    std::string id;
    std::vector<std::int32_t> values;

    bool operator==(const ItemMod&) const = default;
};

struct ItemMods {
    std::vector<ItemMod> implicits;
    std::vector<ItemMod> explicits;
};

// An item lying on the ground: a WorldItem entity whose component points at
// the item entity.
struct GroundItem {
    std::int32_t id = 0;  // WorldItem entity id, what the player clicks
    GridPoint at{};
    std::string name;
    std::uint8_t rarity = kRarityNormal;
    // Item metadata path, e.g. "Metadata/Items/Armours/BodyArmours/BodyStrInt7".
    std::string path;
};

}  // namespace poe
