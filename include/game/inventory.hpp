#pragma once

#include "game/game.hpp"

#include <cstdint>
#include <vector>

namespace poe {

struct InventoryItem {
    int slot_index = -1;
    int grid_x = -1;
    int grid_y = -1;
    std::uintptr_t entity = 0;
};

std::vector<InventoryItem> read_inventory_items(const Game& game,
                                                std::uintptr_t inventory_obj);

}  // namespace poe
