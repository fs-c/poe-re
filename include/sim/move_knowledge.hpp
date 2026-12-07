#pragma once

#include "model/skills.hpp"
#include "sim/learned.hpp"
#include "sim/movement.hpp"

#include <cstdint>
#include <limits>
#include <string>
#include <unordered_map>

namespace poe::sim {

// The bound movement skills auto-play was given (either may be null), and the
// player's stats.
struct MoveSkills {
    const SkillSnapshot* travel = nullptr;
    const SkillSnapshot* blink = nullptr;
    StatValues player;
};

// 1 + a "+%" stat: what it scales a base by.
[[nodiscard]] float stat_scale(int pct);
// A skill's attack time in seconds; 1 for a skill without attack speed, so
// its use time is learned in seconds.
[[nodiscard]] float attack_time(const SkillSnapshot& skill);

// What is known of how the character moves: the walking pace (Learned, it
// changes with flasks and buffs), and the constants of the movement skills
// (movement.hpp; Estimate, the travel skill's per skill), learned from the
// MoveRecords of its uses: those the Mover makes, and those in the event log
// from before (seeded at load). It outlives the Mover's state of one area.
class MoveKnowledge {
   public:
    struct Travel {
        Estimate use{kTravelUse};
        Estimate share{kTravelShare};
        Estimate reach{kTravelReachBase};
        Estimate recover{kTravelRecover};
    };

    // The model to plan with: the bound skills, priced with what is known.
    [[nodiscard]] MoveModel model(const MoveSkills& skills) const;
    // A travel skill's constants; the priors for one never used.
    [[nodiscard]] const Travel& travel(std::int16_t skill) const;
    [[nodiscard]] float walk_speed() const { return walk_.value(); }
    // How far out a click or cast is aimed at most: as far as went out, or a
    // probe beyond while none has been dropped there.
    [[nodiscard]] float aim_cap() const;

    // Walking, cells per second over a stretch between clicks; slower is
    // arriving or bumping into something, not the pace.
    void walked(float speed);
    // A use's record: what it shows of the constants. `quiet`: no log line
    // for a sample the model did not expect (seeding).
    void learn(const MoveRecord& r, bool quiet = false);

    // How the estimates stand, for the HUD.
    [[nodiscard]] std::string note(std::int16_t travel_skill) const;

   private:
    Learned walk_{kWalkSpeed};
    std::unordered_map<std::int16_t, Travel> travel_;
    Estimate blink_base_{kBlinkBase};
    // The furthest aim that went out, and the nearest beyond it dropped.
    float aim_ok_ = static_cast<float>(kAimCap);
    float aim_bad_ = std::numeric_limits<float>::infinity();
};

}  // namespace poe::sim
