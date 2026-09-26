#include "game/inventory.hpp"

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

std::vector<InventoryItem> read_inventory_items(const Game& game,
                                                std::uintptr_t inventory_obj) {
    if (inventory_obj == 0) {
        return {};
    }
    const auto header =
        game.read<std::uintptr_t>(inventory_obj + off::kInventoryItemTree);
    if (!header || !plausible_heap_ptr(*header)) {
        return {};
    }
    return walk_item_tree(game, *header);
}

}  // namespace poe
