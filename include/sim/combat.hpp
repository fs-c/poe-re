#pragma once

#include "model/activity.hpp"
#include "model/life.hpp"
#include "model/skills.hpp"
#include "sim/config.hpp"
#include "sim/decide.hpp"
#include "sim/learned.hpp"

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

// How crowded `p` is: every monster in sight, whatever the rules make of it,
// counts 1 at p, falling off to 0 at kCrowdReach.
[[nodiscard]] float crowd(const ActivitySnapshot& activity, GridPoint p);

// A step from `from` toward `aim` that does not walk into a monster's body:
// `aim` when its way is clear, else the least turn of it that is (a shorter
// step, floor on a straight line); `aim` when there is none.
[[nodiscard]] GridPoint sidestep(const ActivitySnapshot& activity, const NavGrid& nav,
                                 GridPoint from, GridPoint aim);

// Share of the attack's tooltip damage per second that lands on a monster
// (resistances, misses, projectiles' flight) until kills teach it: a guess.
inline constexpr float kDpsShare = 0.5f;

// Fleeing: when the damage coming in would empty health within kFleeTte
// seconds; over once nothing has hit for kFleeQuiet (and health is above the
// flee mark).
inline constexpr float kFleeTte = 2.0f;
inline constexpr auto kFleeQuiet = std::chrono::seconds(4);

// Monsters: tracks the ones in sight, learns the share of the attack's
// tooltip damage that lands (from kills), measures the damage taken,
// proposes what to fight, and fights it.
//
// Stances, from health and the damage coming in (over kDangerWindow).
// Monsters are walked round, not feared, until they show they are a threat:
//   careful  health below careful_health or damage at danger_space, and
//            kCarefulHold after: keeps further off the target, worths halve,
//            travel skills are not cast through monsters, no fight is started
//            with a monster out of range (but those by the POI stayed by),
//            errands into a crowd are a risk
//   flee     health below flee_health, the damage would empty it within
//            kFleeTte, or careful and pinned in a crowd (bodies block kPinned
//            of the ways out); until none of that holds and it is back at
//            recover_health with no damage coming in, or nothing has hit for
//            kFleeQuiet and it is above flee_health again
// Tasks:
//   leave  safety tier while fleeing: back along the way the player came (the
//          trail, cleared ground) or wherever is least crowded, through a gap
//          between the monsters; with no gap, it fights its way out
//   kill   per monster the rarity rules want; Kill without a limit for every
//          one near the POI stayed by, never given up. Kill: worth its rule's
//          worth, costing the detour to within range plus its expected time
//          to die; given up for good once it has taken that long or its
//          observed rate of dying says it will. On the way: one attack,
//          offered while it is in reach. Self-defence: one attack at a
//          monster in reach, whatever the rules or a give-up say, while
//          damage comes in, worth what that damage costs (kLifeWorth).
// Carrying out a Kill: attack when one may go out; between attacks (from the
// moment one shows until the next goes out, glide_s after it ends) glide:
// step to the least crowded spot in range of it, never standing still. A move
// during the attack is held by the game until the hit lands, then cuts its
// backswing. One out of range is closed in on while it has not been hit or
// would be left behind; else on along the route, attacking on the way.
class Combat {
   public:
    void reset() { *this = Combat{}; }

    // Every tick auto-play runs, before propose: monsters, damage, health,
    // stance. `gap` is time not played since the last tick, which does not
    // count against a target. `attack` is the bound attack skill, if any.
    void observe(const AutoPlayConfig& cfg, const ActivitySnapshot& activity,
                 const LifeSnapshot* life, const SkillSnapshot* attack,
                 const NavGrid* nav, EntityMemory& memory,
                 std::chrono::steady_clock::time_point now,
                 std::chrono::steady_clock::duration gap);

    [[nodiscard]] float danger() const { return danger_; }
    // Health left, fraction; 1 when unknown.
    [[nodiscard]] float health() const { return health_; }
    [[nodiscard]] bool careful() const { return careful_; }
    [[nodiscard]] float crowd_here() const { return crowd_; }
    [[nodiscard]] float enclosed_here() const { return enclosed_; }
    // Life per second the attack takes off a monster: the tooltip's damage
    // per second times the learned share of it that lands. 0 unknown.
    [[nodiscard]] float dps() const { return tooltip_dps_ * dps_share_.value(); }
    // Risk per second of doing something other than fighting now: the
    // monsters to kill in reach and the damage coming in. Set by propose.
    [[nodiscard]] float threat() const { return threat_; }
    // The risk of an errand (loot, activate): the fight left for its time,
    // and, careful, the crowd where it is.
    [[nodiscard]] float errand_risk(const ActivitySnapshot& activity, const Task& t) const;

    // An attack is out: no other cast goes out. From the tick it is cast
    // until the actor's action has been seen and destroyed. Call every tick.
    bool swinging(const SkillsSnapshot& skills, std::chrono::steady_clock::time_point now);
    // Moves may be handed to the game: not while an attack cast has not shown
    // up yet (the move would replace it).
    [[nodiscard]] bool can_move() const { return !waiting_attack_ || saw_attack_; }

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
    // The share of the ways out of `pos` (straight, kExit cells, not into
    // walls) that monsters' bodies block.
    [[nodiscard]] static float enclosed(const ActivitySnapshot& activity, const NavGrid& nav,
                                        GridPoint pos);
    void track(const ActivitySnapshot& activity, EntityMemory& memory,
               std::chrono::steady_clock::time_point now);
    void take_stance(const AutoPlayConfig& cfg, std::chrono::steady_clock::time_point now);
    // Its rarity's rule, or Kill without a limit near the POI stayed by.
    [[nodiscard]] RarityRule rule_for(const AutoPlayConfig& cfg,
                                      const std::optional<GridPoint>& guard,
                                      const Track& t) const;
    [[nodiscard]] static bool guarded(const std::optional<GridPoint>& guard, const Track& t);
    [[nodiscard]] static float worth(const RarityRule& rule, bool careful);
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
    // An attack could reach it: in range, in sight.
    [[nodiscard]] bool in_reach(const World& w, const Track& t) const;
    // In reach, and one may go out now.
    [[nodiscard]] bool can_attack(const World& w, const Track& t) const;
    // The attack at it.
    Intent attack(const World& w, const TaskKey& key, Track& t, EntityMemory& memory);
    // The least crowded floor point among `candidates`, `bonus` added per
    // candidate, at least kExit away with no monster's body in the first
    // kExit cells of the way; nothing when there is none.
    [[nodiscard]] std::optional<GridPoint> safest(
        const World& w, const std::vector<std::pair<GridPoint, float>>& candidates) const;
    Intent leave(const World& w, EntityMemory& memory);
    // Between attacks: a step to the least crowded spot in range of it.
    Intent glide(const World& w, const Track& t);
    Intent close_in(const World& w, const Track& t) const;

    std::unordered_map<std::int32_t, Track> tracks_;
    // The last scan of hostiles was incomplete: absent monsters may still be
    // there.
    bool blind_ = false;
    // The attack's tooltip damage per second, and the share of it that lands
    // (resistances, misses, projectiles' flight), learned from kills.
    float tooltip_dps_ = 0.0f;
    Learned dps_share_{kDpsShare};
    float threat_ = 0.0f;
    float window_s_ = 0.0f;
    float glide_s_ = 0.0f;

    // Health lost, per tick, over the danger window; the last loss.
    std::deque<std::pair<std::chrono::steady_clock::time_point, std::int32_t>> losses_;
    std::int32_t last_ehp_ = -1;
    std::int32_t last_ehp_max_ = 0;
    float danger_ = 0.0f;
    float health_ = 1.0f;
    // At the player: the crowd, and the share of the ways out blocked.
    float crowd_ = 0.0f;
    float enclosed_ = 0.0f;
    std::chrono::steady_clock::time_point hurt_at_{};
    bool leaving_ = false;
    bool careful_ = false;
    std::chrono::steady_clock::time_point careful_until_{};

    // Where the player has been, every kTrailStep cells, newest last.
    std::deque<GridPoint> trail_;

    // The last glide's direction (unit), kept to rather than turned back on.
    float glide_dx_ = 0.0f;
    float glide_dy_ = 0.0f;
    std::chrono::steady_clock::time_point next_attack_{};
    std::chrono::steady_clock::time_point attack_issued_{};
    bool waiting_attack_ = false;
    bool saw_attack_ = false;
    // CurrentAction outlived one swing. Ignore UsingAbility until it drops,
    // otherwise a channel that is never destroyed holds the Pilot forever.
    bool ignore_live_ = false;
};

}  // namespace poe::sim
