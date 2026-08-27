#include "game/inventory.hpp"

#include "game/log.hpp"
#include "game/offsets.hpp"

#include <vector>

namespace poe {
namespace {

bool plausible_heap_ptr(std::uintptr_t p) {
    return p >= 0x10000 && (p >> 47) == 0 && (p & 7) == 0;
}

bool is_nil_node(const Game& game, std::uintptr_t node) {
    if (node == 0) {
        return true;
    }
    const auto is_nil = game.read<std::uint8_t>(node + off::kTreeIsNil);
    return !is_nil || *is_nil != 0;
}

std::uintptr_t tree_left(const Game& game, std::uintptr_t node) {
    const auto p = game.read<std::uintptr_t>(node + off::kTreeLeft);
    return p ? *p : 0;
}

std::uintptr_t tree_right(const Game& game, std::uintptr_t node) {
    const auto p = game.read<std::uintptr_t>(node + off::kTreeRight);
    return p ? *p : 0;
}

std::uintptr_t tree_parent(const Game& game, std::uintptr_t node) {
    const auto p = game.read<std::uintptr_t>(node + off::kTreeParent);
    return p ? *p : 0;
}

std::uintptr_t tree_successor(const Game& game, std::uintptr_t node) {
    const auto right = tree_right(game, node);
    if (!is_nil_node(game, right)) {
        auto cur = right;
        for (int i = 0; i < 16; ++i) {
            const auto left = tree_left(game, cur);
            if (is_nil_node(game, left)) {
                return cur;
            }
            cur = left;
        }
        return 0;
    }

    auto cur = node;
    auto parent = tree_parent(game, cur);
    for (int i = 0; i < 16; ++i) {
        if (is_nil_node(game, parent)) {
            return parent;
        }
        if (tree_right(game, parent) != cur) {
            return parent;
        }
        cur = parent;
        parent = tree_parent(game, cur);
    }
    return 0;
}

std::vector<InventoryItem> walk_item_tree(const Game& game,
                                          std::uintptr_t header) {
    std::vector<InventoryItem> items;
    if (header == 0 || !is_nil_node(game, header)) {
        return items;
    }

    auto node = tree_left(game, header);
    for (int n = 0;
         n < 16 && node != 0 && node != header && !is_nil_node(game, node);
         ++n) {
        const auto holder =
            game.read<std::uintptr_t>(node + off::kTreeHolderPtr);
        const auto key_x = game.read<std::int32_t>(node + off::kTreeKeyX);
        const auto key_y = game.read<std::int32_t>(node + off::kTreeKeyY);
        if (!holder || *holder == 0) {
            node = tree_successor(game, node);
            continue;
        }

        InventoryItem item{};
        item.grid_x = key_x.value_or(-1);
        item.grid_y = key_y.value_or(-1);

        // FlaskBar_UpdateSlotFromItem: holder = *(node+0x28), item = *holder,
        // slot = *(int*)(holder+8).
        const auto inner =
            game.read<std::uintptr_t>(*holder + off::kInvHolderItem);
        if (!inner || *inner == 0) {
            node = tree_successor(game, node);
            continue;
        }
        item.entity = *inner;

        const auto from_holder =
            game.read<std::int32_t>(*holder + off::kInvHolderSlot);
        if (!from_holder || *from_holder < 0 ||
            *from_holder >= static_cast<int>(off::kFlaskBarSlots)) {
            node = tree_successor(game, node);
            continue;
        }
        item.slot_index = *from_holder;
        items.push_back(item);
        node = tree_successor(game, node);
    }
    return items;
}

}  // namespace

std::optional<InventoriesSnapshot> read_inventories(
    const Game& game,
    std::uintptr_t inventories_addr) {
    const auto begin = game.read<std::uintptr_t>(inventories_addr +
                                                 off::kInventoriesSlotBegin);
    const auto end =
        game.read<std::uintptr_t>(inventories_addr + off::kInventoriesSlotEnd);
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
        const auto type =
            game.read<std::uint8_t>(slot_addr + off::kInventorySlotType);
        const auto tag =
            game.read<std::int32_t>(slot_addr + off::kInventorySlotPayload);
        if (!type.has_value() || !tag.has_value()) {
            return std::nullopt;
        }
        if (*type < prev_type) {
            return std::nullopt;
        }
        prev_type = *type;

        InventorySlot slot{};
        slot.type_id = *type;
        slot.address = slot_addr;
        slot.inventory = slot_addr + off::kInventorySlotPayload;
        slot.payload_tag = *tag;
        if (const auto inner = game.read<std::uintptr_t>(
                slot.inventory + off::kInventoryInner)) {
            slot.inner = *inner;
        }
        snap.slots.push_back(slot);
    }
    return snap;
}

std::optional<std::uintptr_t> get_inventories_component(
    const Game& game,
    const GameObjectHandle& handle) {
    const auto addr = get_component(
        game, handle, game.rva_to_va(off::kInventoriesTypeNameRva));
    if (!addr || *addr == 0) {
        return std::nullopt;
    }
    return addr;
}

std::optional<InventorySlot> find_inventory_slot(
    const InventoriesSnapshot& snap,
    std::uint8_t type_id) {
    for (const auto& slot : snap.slots) {
        if (slot.type_id == type_id && slot.payload_tag != 0) {
            return slot;
        }
    }
    return std::nullopt;
}

std::vector<InventoryItem> read_inventory_items(const Game& game,
                                                std::uintptr_t inventory_obj) {
    if (inventory_obj == 0) {
        return {};
    }

    auto try_tree = [&](std::uintptr_t obj) -> std::vector<InventoryItem> {
        if (obj == 0) {
            return {};
        }
        const auto header =
            game.read<std::uintptr_t>(obj + off::kInventoryItemTree);
        if (!header || !plausible_heap_ptr(*header)) {
            return {};
        }
        return walk_item_tree(game, *header);
    };

    auto try_slot_vector =
        // legacy: scan object bytes for a 5-slot vector if the item tree is empty.
        [&](std::uintptr_t obj) -> std::vector<InventoryItem> {
        std::vector<InventoryItem> items;
        if (obj == 0) {
            return items;
        }
        constexpr std::uint32_t kStrides[] = {8, 16, 24, 32, 40, 48};
        for (std::uint32_t off = 0x20; off <= 0xA0; off += 8) {
            const auto begin = game.read<std::uintptr_t>(obj + off);
            const auto end = game.read<std::uintptr_t>(obj + off + 8);
            if (!begin || !end || *end < *begin ||
                !plausible_heap_ptr(*begin)) {
                continue;
            }
            const auto bytes = *end - *begin;
            for (const auto stride : kStrides) {
                if (bytes !=
                    static_cast<std::uint64_t>(off::kFlaskBarSlots) * stride) {
                    continue;
                }
                for (std::uint32_t i = 0; i < off::kFlaskBarSlots; ++i) {
                    const auto entity =
                        game.read<std::uintptr_t>(*begin + i * stride);
                    if (!entity || *entity == 0 ||
                        !plausible_heap_ptr(*entity)) {
                        continue;
                    }
                    InventoryItem item{};
                    item.entity = *entity;
                    item.slot_index = static_cast<int>(i);
                    items.push_back(item);
                }
                if (!items.empty()) {
                    return items;
                }
            }
        }
        return items;
    };

    if (auto items = try_tree(inventory_obj); !items.empty()) {
        return items;
    }
    if (auto items = try_slot_vector(inventory_obj); !items.empty()) {
        static unsigned n = 0;
        dbg_legacy("inventory slot_vector", n);
        return items;
    }
    // legacy: some inventory objects wrap the real container at +0x18.
    const auto inner =
        game.read<std::uintptr_t>(inventory_obj + off::kInventoryInner);
    if (inner && *inner != 0) {
        if (auto items = try_tree(*inner); !items.empty()) {
            static unsigned n = 0;
            dbg_legacy("inventory inner tree", n);
            return items;
        }
        auto items = try_slot_vector(*inner);
        if (!items.empty()) {
            static unsigned n = 0;
            dbg_legacy("inventory inner vector", n);
        }
        return items;
    }
    return {};
}

}  // namespace poe
