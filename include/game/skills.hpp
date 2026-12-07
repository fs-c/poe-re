#pragma once

#include "game/game.hpp"
#include "game/handle.hpp"
#include "game/stats.hpp"
#include "model/buffs.hpp"
#include "model/skills.hpp"

#include <cstdint>
#include <optional>

namespace poe {

std::optional<SkillsSnapshot> read_skills(const Game& game,
                                          const GameObjectHandle& player,
                                          std::uintptr_t ingame_state,
                                          const BuffsSnapshot* buffs,
                                          const StatIds& stat_ids);

}  // namespace poe
