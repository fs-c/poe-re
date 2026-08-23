#include "poe/inventory.hpp"

namespace poe {

std::optional<InventoriesSnapshot> read_inventories(const Process& proc, std::uintptr_t inventories_addr) {
    const auto begin = proc.read<std::uintptr_t>(inventories_addr + off::kInventoriesSlotBegin);
    const auto end = proc.read<std::uintptr_t>(inventories_addr + off::kInventoriesSlotEnd);
    if (!begin || !end || *end < *begin) {
        return std::nullopt;
    }

    const auto bytes = *end - *begin;
    if (bytes % off::kInventorySlotStride != 0) {
        return std::nullopt;
    }
    const auto count = bytes / off::kInventorySlotStride;
    if (count == 0 || count > 64) {
        return std::nullopt;
    }

    InventoriesSnapshot snap{};
    snap.address = inventories_addr;
    snap.slot_begin = *begin;
    snap.slot_end = *end;
    snap.slots.reserve(static_cast<std::size_t>(count));

    std::uint8_t prev_type = 0;
    for (std::uint64_t i = 0; i < count; ++i) {
        const auto slot_addr = *begin + i * off::kInventorySlotStride;
        const auto type = proc.read<std::uint8_t>(slot_addr + off::kInventorySlotType);
        const auto tag = proc.read<std::int32_t>(slot_addr + off::kInventorySlotPayload);
        if (!type || !tag) {
            return std::nullopt;
        }
        // Slots are binary-searched, so type ids are sorted non-decreasing.
        if (*type < prev_type) {
            return std::nullopt;
        }
        prev_type = *type;
        snap.slots.push_back({*type, slot_addr, *tag});
    }
    return snap;
}

} // namespace poe
