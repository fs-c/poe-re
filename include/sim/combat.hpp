#pragma once

#include "game/activity.hpp"
#include "game/life.hpp"
#include "game/skills.hpp"
#include "sim/config.hpp"
#include "sim/decide.hpp"

#include <chrono>
#include <cstdint>
#include <deque>
#include <optional>
#include <unordered_map>
#include <vector>

namespace poe::sim {

// A monster being tracked, with what the rules make of it.
struct TrackView {
    std::int32_t id = 0;
    GridPoint at{};
    std::uint8_t rarity = 0;
    TargetPolicy policy = TargetPolicy::Ignore;
    bool gave_up = false;
};

// The monster being fought.
struct FocusView {
    std::int32_t id = 0;
    GridPoint at{};
    std::uint8_t rarity = 0;
    float life = 0.0f;         // fraction left
    float eta_s = -1.0f;       // unknown when < 0
    float elapsed_s = -1.0f;   // since the first attack, unknown when < 0
    float worth = 0.0f;        // 0 has no limit
    float dps = 0.0f;          // life/s taken off it since the first hit, 0 unknown
};

// Some monster is within a few cells of the stretch from..to: a travel skill
// would stop there.
[[nodiscard]] bool crowded(const ActivitySnapshot& activity, GridPoint from, GridPoint to);

// Monsters: tracks the ones in sight, learns the damage dealt (from kills)
// and taken, proposes what to fight, and fights it.
//
// Tasks:
//   leave  safety tier, from danger_leave until the damage is down to
//          danger_space: away from the monsters, nothing attacked
//   kill   per monster the rarity rules want (Kill for every one near the POI
//          stayed by). Kill: worth its rule's worth (halved at danger_space, no
//          limit at 0), costing the detour to within range plus its expected
//          time to die; given up for good once it has taken that long or its
//          observed rate of dying says it will be. On the way: one attack,
//          offered only while one can go out at it.
// Carrying out a Kill: attack when one may go out; else, while it has not
// been hit or would be left behind, stay in range of it, out of its face,
// strafing between attacks; else on along the route, attacking on the way.
class Combat {
   public:
    void reset() { *this = Combat{}; }

    // Every tick auto-play runs, before propose. `gap` is time not played
    // since the last tick, which does not count against a target.
    void observe(const ActivitySnapshot& activity, const LifeSnapshot* life,
                 float window_s, EntityMemory& memory,
                 std::chrono::steady_clock::time_point now,
                 std::chrono::steady_clock::duration gap);

    [[nodiscard]] float danger() const { return danger_; }
    [[nodiscard]] float dps() const { return dps_; }
    // Risk per second of doing something other than fighting now: the
    // monsters to kill in reach and the damage coming in. Set by propose.
    [[nodiscard]] float threat() const { return threat_; }

    // An attack is out: moving would cancel it. From the tick it is cast
    // until the actor's action has been seen and destroyed.
    bool swinging(const SkillsSnapshot& skills, std::chrono::steady_clock::time_point now);

    // True when a fight is on: a Kill task in reach.
    bool propose(const World& w, EntityMemory& memory, std::vector<Task>& out);
    Intent run(const World& w, const Task& task, EntityMemory& memory);

    [[nodiscard]] std::vector<TrackView> tracks(const AutoPlayConfig& cfg,
                                                const std::optional<GridPoint>& guard,
                                                const EntityMemory& memory) const;
    [[nodiscard]] std::optional<FocusView> focus(
        std::int32_t id, const AutoPlayConfig& cfg, const std::optional<GridPoint>& guard,
        const EntityMemory& memory, std::chrono::steady_clock::time_point now) const;

   private:
    struct Track {
        GridPoint at{};
        std::uint8_t rarity = 0;
        std::int32_t life = 0;
        std::int32_t life_max = 0;
        float dist = 0.0f;
        std::chrono::steady_clock::time_point seen{};
        // Its life when first hit, and over time since, newest last.
        std::int32_t life_at_hit = 0;
        std::deque<std::pair<std::chrono::steady_clock::time_point, std::int32_t>>
            samples;
    };

    void sense_danger(const LifeSnapshot* life, std::chrono::steady_clock::time_point now);
    void track(const ActivitySnapshot& activity, EntityMemory& memory,
               std::chrono::steady_clock::time_point now);
    // Its rarity's rule, or Kill without a limit near the POI stayed by.
    [[nodiscard]] RarityRule rule_for(const AutoPlayConfig& cfg,
                                      const std::optional<GridPoint>& guard,
                                      const Track& t) const;
    [[nodiscard]] static float worth(const RarityRule& rule, bool spaced);
    // Life per second taken off it over the window, unknown (< 0) until a
    // full window has passed since the first hit (`hit`).
    [[nodiscard]] float damage_rate(const Track& t, std::chrono::steady_clock::time_point hit,
                                    std::chrono::steady_clock::time_point now) const;
    [[nodiscard]] float eta(const Track& t, std::chrono::steady_clock::time_point hit,
                            std::chrono::steady_clock::time_point now) const;
    // Seconds it should still take: eta, else its life at the learned dps,
    // else a guess.
    [[nodiscard]] float expected_s(const Track& t, std::chrono::steady_clock::time_point hit,
                                   std::chrono::steady_clock::time_point now) const;
    [[nodiscard]] bool can_attack(const World& w, const Track& t) const;
    Intent leave(const World& w) const;
    Intent stay(const World& w, const Track& t);

    std::unordered_map<std::int32_t, Track> tracks_;
    // The last scan of hostiles was incomplete: absent monsters may still be
    // there.
    bool blind_ = false;
    float window_s_ = 0.0f;
    float dps_ = 0.0f;
    float threat_ = 0.0f;

    // Health lost, per tick, over the danger window.
    std::deque<std::pair<std::chrono::steady_clock::time_point, std::int32_t>> losses_;
    std::int32_t last_ehp_ = -1;
    std::int32_t last_ehp_max_ = 0;
    float danger_ = 0.0f;
    bool leaving_ = false;

    int strafe_side_ = 1;
    std::chrono::steady_clock::time_point next_attack_{};
    std::chrono::steady_clock::time_point attack_issued_{};
    bool waiting_attack_ = false;
    bool saw_attack_ = false;
    // CurrentAction outlived one swing. Ignore UsingAbility until it drops,
    // otherwise a channel that is never destroyed holds the Pilot forever.
    bool ignore_live_ = false;
};

}  // namespace poe::sim
