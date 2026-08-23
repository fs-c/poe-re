#pragma once

#include "poe/offsets.hpp"
#include "poe/process.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace poe {

struct InventorySlot {
    std::uint8_t type_id = 0;
    std::uintptr_t address = 0;
    std::int32_t payload_tag = 0;
};

struct InventoriesSnapshot {
    std::uintptr_t address = 0;
    std::uintptr_t slot_begin = 0;
    std::uintptr_t slot_end = 0;
    std::vector<InventorySlot> slots;
};

std::optional<InventoriesSnapshot> read_inventories(const Process& proc, std::uintptr_t inventories_addr);

} // namespace poe
