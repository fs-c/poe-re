#pragma once

#include "game/game.hpp"
#include "game/handle.hpp"
#include "game/offsets.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace poe {

struct InventorySlot {
    std::uint8_t type_id = 0;
    std::uintptr_t address = 0;
    std::uintptr_t inventory = 0;
    std::int32_t payload_tag = 0;
    std::uintptr_t inner = 0;
};

struct InventoriesSnapshot {
    std::uintptr_t address = 0;
    std::uintptr_t slot_begin = 0;
    std::uintptr_t slot_end = 0;
    std::vector<InventorySlot> slots;
};

struct InventoryItem {
    int slot_index = -1;
    int grid_x = -1;
    int grid_y = -1;
    std::uintptr_t entity = 0;
};

std::optional<InventoriesSnapshot> read_inventories(
    const Game& game,
    std::uintptr_t inventories_addr);
std::optional<std::uintptr_t> get_inventories_component(
    const Game& game,
    const GameObjectHandle& handle);
std::optional<InventorySlot> find_inventory_slot(
    const InventoriesSnapshot& snap,
    std::uint8_t type_id);
std::vector<InventoryItem> read_inventory_items(const Game& game,
                                                std::uintptr_t inventory_obj);

}  // namespace poe
