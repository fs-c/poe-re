#pragma once

#include "game/game.hpp"
#include "model/game_ui.hpp"

#include <cstdint>
#include <optional>
#include <vector>

namespace poe {

[[nodiscard]] std::optional<UiElement> read_ui_element(const Game& game,
                                                       std::uintptr_t address);
// Its children, in the game's order; empty when unreadable.
[[nodiscard]] std::vector<std::uintptr_t> ui_children(const Game& game,
                                                      std::uintptr_t element);

[[nodiscard]] std::optional<GameUiSnapshot> read_game_ui(const Game& game,
                                                         std::uintptr_t the_game,
                                                         std::uintptr_t ingame_state);

}  // namespace poe
