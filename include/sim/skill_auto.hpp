#pragma once

#include "model/controls.hpp"
#include "model/activity.hpp"
#include "model/life.hpp"
#include "model/skills.hpp"
#include "sim/config.hpp"
#include "sim/keep_up.hpp"

#include <random>
#include <string>
#include <unordered_map>
#include <vector>

namespace poe::sim {

// What one skill's automation is doing, for the HUD.
struct SkillStatus {
    std::string id;
    const char* why = "";
};

// Casts bound skills by their rules. Every cast waits for the skill to be
// ready, for kRecastPad since its last one, for other skills' animations
// (`wait_for_animation`), and while `hold_at_low_mana` for mana.
//   KeepUp      toggle auras while off; warcries once their exerts are spent;
//               a skill with a buff recast around its expiry (KeepUp); one
//               without, each time its cooldown ends. With `near_enemies`
//               (not auras), only while enemies are near.
//   OnInterval  every `interval_s`, with `near_enemies` as KeepUp.
//   OnRares     a curse on near rare and unique monsters: cast at one when
//               the curse is about to end on them (not when a new one shows
//               up), aimed at it. `interval_s` stands in for the curse's
//               duration until it has been seen on one.
//   OnDamage    when life or energy shield falls while their max and
//               reservation stay put (only life, with ES counting against
//               mana); a hit stays pending for a second so a cooldown or an
//               animation can end first. Not while its own buff is up, and
//               not for falls right after a cast (its life cost).
// With `detonate_mines`, the detonate button is pressed whenever it is up,
// gated by nothing.
class SkillAutomator {
   public:
    // `seed` is for the jitter of recasts: a test gives one to play the same
    // every time.
    explicit SkillAutomator(std::uint32_t seed = std::random_device{}()) : rng_(seed) {}

    // Another area: what it kept track of is forgotten (not the jitter's seed).
    void reset();

    [[nodiscard]] std::vector<SkillUse> tick(const Config& cfg,
                                             const SkillsSnapshot& skills,
                                             const ActivitySnapshot& activity,
                                             const LifeSnapshot* life,
                                             std::chrono::steady_clock::time_point now,
                                             std::vector<SkillStatus>& why);

   private:
    struct Watch {
        std::uintptr_t skill = 0;
        KeepUp keep_up{};
        std::chrono::steady_clock::time_point last_cast{};
        // OnDamage: the hit to answer.
        std::chrono::steady_clock::time_point hit_at{};
        // OnRares: cast and not yet seen on a monster, and the longest the
        // curse was seen to last.
        bool curse_cast = false;
        float curse_duration = 0.0f;
    };

    // The fall of health since the last tick, 0 when none or not comparable.
    int damage_taken(const LifeSnapshot* life);

    std::unordered_map<std::string, Watch> watch_;
    struct Vitals {
        std::uintptr_t address = 0;
        VitalPool life{};
        VitalPool es{};
    };
    std::optional<Vitals> vitals_;
    // Health falls before this are the cost of our own cast.
    std::chrono::steady_clock::time_point damage_ignore_until_{};
    std::chrono::steady_clock::time_point last_detonate_{};
    std::mt19937 rng_;
};

}  // namespace poe::sim
