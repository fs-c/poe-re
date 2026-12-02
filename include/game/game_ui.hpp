#pragma once

#include "game/game.hpp"
#include "game/offsets.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace poe {

// One element of the game's UI tree (see off::kUiElement*). Rectangles are in
// the game's UI reference space, 1600 high (2560 wide at 16:10), relative to
// the parent.
struct UiElement {
    std::uintptr_t address = 0;
    std::uint32_t flags = 0;
    float x = 0.0f;
    float y = 0.0f;
    float w = 0.0f;
    float h = 0.0f;

    [[nodiscard]] bool visible() const { return (flags & off::kUiFlagVisible) != 0; }
    [[nodiscard]] bool panel() const { return (flags & off::kUiFlagPanel) != 0; }
    [[nodiscard]] bool takes_input() const { return (flags & off::kUiFlagInput) != 0; }
    [[nodiscard]] bool has_area() const { return w > 0.0f && h > 0.0f; }
};

[[nodiscard]] std::optional<UiElement> read_ui_element(const Game& game,
                                                       std::uintptr_t address);
// Its children, in the game's order; empty when unreadable.
[[nodiscard]] std::vector<std::uintptr_t> ui_children(const Game& game,
                                                      std::uintptr_t element);

// What of the game's own UI is open over the world.
struct GameUiSnapshot {
    // A game state above the in-game one: the Esc menu, ...
    bool state_above = false;
    struct Panel {
        int index = 0;  // among the in-game UI root's children
        UiElement element;
    };
    // The open windows, visible children of the in-game UI root: those the
    // game marks as panels (inventory, character, passive tree, stash beside
    // the inventory, settings, events, ...), and those above the world's own
    // input element that take input too (league windows and their backdrop).
    std::vector<Panel> panels;

    [[nodiscard]] bool menu_open() const { return state_above || !panels.empty(); }
};

[[nodiscard]] std::optional<GameUiSnapshot> read_game_ui(const Game& game,
                                                         std::uintptr_t the_game,
                                                         std::uintptr_t ingame_state);

}  // namespace poe
