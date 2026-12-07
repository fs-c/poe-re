#pragma once

#include "model/grid.hpp"
#include "model/skills.hpp"

#include <cstdint>
#include <optional>

namespace poe {

// One use of a skill (QueueSkill): a bound skill, or the detonate button.
// With `aim`, the hover is put on that cell first.
struct SkillUse {
    std::uintptr_t skill = 0;
    std::uintptr_t control = 0;
    std::uint32_t action_index = 0;
    std::optional<GridPoint> aim;
    // Its SkillId, for the record (frames).
    std::int16_t id = 0;
};

[[nodiscard]] inline SkillUse skill_use(const SkillSnapshot& skill,
                                        std::optional<GridPoint> aim = {}) {
    return {skill.address, skill.control, skill.action_index, aim, skill.id};
}

// Everything the overlay hands the game: auto-play's moves, casts and clicks,
// the flask and skill automation's uses, and those the UI asks for. The
// overlay's go to the game's functions (GameControls, game/actions.hpp); a
// test's go to a world of its own, so everything that decides what to hand
// over runs without the game. The Core records every call (frames).
class Controls {
   public:
    // A skill, aimed at a cell when `use.aim` is set.
    virtual void use_skill(const SkillUse& use) = 0;
    // A flask slot (0 to kFlaskSlots - 1).
    virtual void use_flask(int slot) = 0;
    // The Move skill (by its key, SkillsSnapshot::move_key) toward a cell.
    virtual void move(std::uint16_t move_key, GridPoint at) = 0;
    // A left click on an entity (Interact): the game walks there and picks it
    // up or uses it.
    virtual void interact(std::int32_t entity_id, GridPoint at) = 0;

   protected:
    ~Controls() = default;
};

}  // namespace poe
