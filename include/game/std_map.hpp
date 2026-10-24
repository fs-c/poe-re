#pragma once

#include "game/game.hpp"
#include "game/offsets.hpp"

#include <cstddef>
#include <cstdint>
#include <optional>

namespace poe {

// MSVC std::map node with an 8-byte key and a pointer value. The head is a
// sentinel (is_nil set); its left child is the first element.
#pragma pack(push, 1)
struct StdMapNode {
    std::uintptr_t left = 0;
    std::uintptr_t parent = 0;
    std::uintptr_t right = 0;
    std::uint8_t color = 0;
    std::uint8_t is_nil = 1;
    std::uint8_t pad[6]{};
    std::int32_t key_a = 0;
    std::int32_t key_b = 0;
    std::uintptr_t value = 0;
};
#pragma pack(pop)
static_assert(sizeof(StdMapNode) == 0x30);
static_assert(offsetof(StdMapNode, left) == off::kTreeLeft);
static_assert(offsetof(StdMapNode, parent) == off::kTreeParent);
static_assert(offsetof(StdMapNode, right) == off::kTreeRight);
static_assert(offsetof(StdMapNode, is_nil) == off::kTreeIsNil);
static_assert(offsetof(StdMapNode, key_a) == off::kTreeKeyX);
static_assert(offsetof(StdMapNode, key_b) == off::kTreeKeyY);
static_assert(offsetof(StdMapNode, value) == off::kTreeHolderPtr);

inline std::optional<StdMapNode> read_map_node(const Game& game,
                                               std::uintptr_t node) {
    if (!plausible_ptr(node)) {
        return std::nullopt;
    }
    return game.read<StdMapNode>(node);
}

// In-order successor. 0 when the walk runs too deep or a node is unreadable.
inline std::uintptr_t map_successor(const Game& game,
                                    std::uintptr_t node,
                                    const StdMapNode& cur) {
    if (const auto right = read_map_node(game, cur.right);
        right && right->is_nil == 0) {
        auto addr = cur.right;
        auto next = *right;
        for (int i = 0; i < 64; ++i) {
            const auto left = read_map_node(game, next.left);
            if (!left || left->is_nil != 0) {
                return addr;
            }
            addr = next.left;
            next = *left;
        }
        return 0;
    }

    auto addr = node;
    auto next = cur;
    for (int i = 0; i < 64; ++i) {
        const auto parent = read_map_node(game, next.parent);
        if (!parent || parent->is_nil != 0 || parent->right != addr) {
            return next.parent;
        }
        addr = next.parent;
        next = *parent;
    }
    return 0;
}

// Calls fn(const StdMapNode&) in key order for at most `max` nodes.
template <typename Fn>
void walk_std_map(const Game& game, std::uintptr_t head, int max, Fn&& fn) {
    const auto head_node = read_map_node(game, head);
    if (!head_node || head_node->is_nil == 0) {
        return;
    }
    auto addr = head_node->left;
    auto node = read_map_node(game, addr);
    for (int n = 0; n < max && node && addr != head && node->is_nil == 0;
         ++n) {
        const StdMapNode cur = *node;
        addr = map_successor(game, addr, cur);
        node = read_map_node(game, addr);
        fn(cur);
    }
}

}  // namespace poe
