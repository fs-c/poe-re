#pragma once

#include "game/game.hpp"
#include "model/buffs.hpp"
#include "model/flask.hpp"

#include <cstdint>
#include <optional>

namespace poe {

// The bar with each slot's effect matched against the player's buffs.
std::optional<FlaskBarSnapshot> read_flask_bar(const Game& game,
                                               std::uintptr_t session,
                                               const BuffsSnapshot& buffs);

}  // namespace poe
