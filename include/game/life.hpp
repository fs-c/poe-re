#pragma once

#include "game/game.hpp"
#include "model/life.hpp"

#include <cstdint>
#include <optional>

namespace poe {

std::optional<LifeSnapshot> read_life(const Game& game,
                                      std::uintptr_t life_addr);

}  // namespace poe
