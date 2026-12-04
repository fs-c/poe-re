#pragma once

#include "game/grid.hpp"
#include "game/skills.hpp"

#include <cstdint>

namespace poe {

// What auto-play hands the game. The overlay's go to the game's functions
// (GameControls, game/actions.hpp); a test's go to a world of its own, so
// everything that decides what to hand over runs without the game.
class Controls {
   public:
    // A bound skill, aimed at a cell.
    virtual void cast(const SkillSnapshot& skill, GridPoint at) = 0;
    // The Move skill (by its key, SkillsSnapshot::move_key) toward a cell.
    virtual void move(std::uint16_t move_key, GridPoint at) = 0;
    // A left click on an entity (Interact): the game walks there and picks it
    // up or uses it.
    virtual void interact(std::int32_t entity_id, GridPoint at) = 0;

   protected:
    ~Controls() = default;
};

}  // namespace poe
