#pragma once

#include "game/activity.hpp"
#include "game/offsets.hpp"
#include "sim/explore.hpp"
#include "sim/loot.hpp"
#include "sim/mover.hpp"

#include <array>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

namespace poe {
class Actions;
class Game;
struct LifeSnapshot;
struct PlayerSnapshot;
struct SkillSnapshot;
struct SkillsSnapshot;
}  // namespace poe

namespace poe::sim {

// What auto-play does about a monster of one rarity. Saved as an int: add new
// values at the end.
enum class TargetPolicy : int {
    Ignore = 0,    // never attacked
    OnTheWay = 1,  // attacked when in range, never stopped for
    Kill = 2,      // stayed for until dead or its budget is spent
};

inline constexpr const char* kTargetPolicyCombo = "Ignore\0On the way\0Kill\0";

inline TargetPolicy target_policy_from_int(int v) {
    if (v == static_cast<int>(TargetPolicy::OnTheWay)) {
        return TargetPolicy::OnTheWay;
    }
    if (v == static_cast<int>(TargetPolicy::Kill)) {
        return TargetPolicy::Kill;
    }
    return TargetPolicy::Ignore;
}

// Seconds a Kill target may take. 0 has no limit.
inline constexpr float kBudgetMax = 60.0f;

struct RarityRule {
    TargetPolicy policy = TargetPolicy::Ignore;
    float budget_s = 0.0f;
};

inline constexpr std::array<const char*, 4> kRarityNames = {"Normal", "Magic",
                                                            "Rare", "Unique"};

// Attack range, world units (a skill's range) and location cells.
inline constexpr float kAttackRangeWorldMin = 15.0f;
inline constexpr float kAttackRangeWorldMax = 70.0f;
inline constexpr int kAttackRangeCellsMin = 32;
inline constexpr int kAttackRangeCellsMax = 148;
inline constexpr int kAttackRangeCells = 76;

inline int clamp_attack_range(int cells) {
    return cells < kAttackRangeCellsMin   ? kAttackRangeCellsMin
           : cells > kAttackRangeCellsMax ? kAttackRangeCellsMax
                                          : cells;
}

inline float attack_range_world(int cells) {
    return static_cast<float>(cells) * poe::kTileWorld /
           static_cast<float>(poe::off::kLocationCellsPerTile);
}

inline int attack_range_cells(float world) {
    const float cells = world *
                        static_cast<float>(poe::off::kLocationCellsPerTile) /
                        poe::kTileWorld;
    return clamp_attack_range(static_cast<int>(std::lround(cells)));
}

// Seconds from one attack to the next, whatever the skill's own cooldown.
// A trigger skill (spellslinger) can be fired far faster than is useful.
inline constexpr float kAttackPauseMin = 0.1f;
inline constexpr float kAttackPauseMax = 10.0f;
inline constexpr float kAttackPauseDefault = 0.4f;

// How long the damage dealt to a target is averaged over for its kill-time
// estimate. A long window evens out spiky damage; a short one reacts sooner.
// No estimate is made before a full window has passed since the first hit.
inline constexpr float kDpsWindowMin = 0.5f;
inline constexpr float kDpsWindowMax = 15.0f;
inline constexpr float kDpsWindowDefault = 3.0f;

// Incoming damage, as a fraction of health max per second (see LifeSnapshot).
inline constexpr float kDangerMin = 0.02f;
inline constexpr float kDangerMax = 1.0f;

struct PilotConfig {
    std::string attack_id;
    int range_cells = kAttackRangeCells;
    float attack_pause_s = kAttackPauseDefault;
    float dps_window_s = kDpsWindowDefault;
    // By rarity: Normal, Magic, Rare, Unique.
    std::array<RarityRule, 4> rules{{{TargetPolicy::Ignore, 0.0f},
                                     {TargetPolicy::Kill, 3.0f},
                                     {TargetPolicy::Kill, 8.0f},
                                     {TargetPolicy::Kill, 0.0f}}};
    // Keep more distance from at this much incoming damage, leave at this.
    float danger_space = 0.08f;
    float danger_leave = 0.25f;
    LootConfig loot;
};

// Why the Pilot is not acting this tick.
enum class PilotHold {
    None,
    Manual,  // the player is in control
    Paused,  // the game is paused (escape menu)
};

// A monster the Pilot is tracking, with what the rules make of it.
struct PilotTrackView {
    std::int32_t id = 0;
    GridPoint at{};
    std::uint8_t rarity = 0;
    TargetPolicy policy = TargetPolicy::Ignore;
    bool gave_up = false;
};

struct PilotSnapshot {
    // "route", "attack", "stay", "space", "leave", or why it waits.
    std::string mode;
    std::string note;
    bool has_aim = false;
    GridPoint aim{};
    bool has_focus = false;
    GridPoint focus{};
    std::uint8_t focus_rarity = 0;
    float focus_life = 0.0f;  // fraction left
    float focus_eta_s = -1.0f;  // unknown when < 0
    std::int32_t focus_id = 0;
    float focus_elapsed_s = -1.0f;  // since the first attack, unknown when < 0
    float focus_budget_s = 0.0f;    // 0 has no limit
    float focus_dps = 0.0f;  // life/s taken off the focus since first hit, 0 unknown
    float danger = 0.0f;  // incoming, fraction per second
    float dps = 0.0f;  // learned from kills, 0 until one
    MoveModel model;
    // The attack range in location cells, and which skills could go out now.
    float range = 0.0f;
    bool attack_ready = false;
    bool blink_ready = false;
    bool travel_ready = false;
    bool travelling = false;  // a travel skill is carrying the player
    std::vector<PilotTrackView> tracks;
};

// Plays: follows the route, attacks what the rules want on the way, stays by
// a target that is not dying fast enough, keeps more distance while taking a
// lot of damage, and leaves when taking too much.
//
// One decision a tick, in this order:
//   leave   damage at danger_leave: away from the monsters, nothing attacked
//   attack  the focus is in range and an attack may go out
//   stay    a Kill focus not hit yet, or one that would be left behind: stand in range of it, in the
//           time between attacks strafing round it (never delaying one)
//   loot    a wanted item on the ground within reach is picked up
//   route   on along the route, with the movement skills
// At danger_space a stay keeps further out, budgets halve, and travel skills
// are not cast through monsters.
//
// The focus is the wanted monster (rarity rule) in reach: highest rarity,
// then nearest, kept while it stays wanted. A Kill target is given up once
// its budget is spent or its observed rate of dying says it will be; before it
// is hit, when the damage per second learned from kills says it would take
// longer than its budget.
class Pilot {
   public:
    void reset();

    // The movement the planner prices legs with.
    [[nodiscard]] MoveModel model(const MoveSkills& move) const {
        return mover_.model(move);
    }

    PilotSnapshot tick(const PilotConfig& cfg, const ActivitySnapshot& activity,
                       const SkillsSnapshot* skills, const LifeSnapshot* life,
                       const MoveSkills& move, Explorer& route,
                       Actions& actions, const Game& game,
                       const PlayerSnapshot& player,
                       std::chrono::steady_clock::time_point now,
                       PilotHold hold);

   private:
    PilotSnapshot decide(const PilotConfig& cfg, const ActivitySnapshot& activity,
                         const SkillsSnapshot* skills, const LifeSnapshot* life,
                         const MoveSkills& move, Explorer& route,
                         Actions& actions, const Game& game,
                         const PlayerSnapshot& player,
                         std::chrono::steady_clock::time_point now,
                         PilotHold hold);
    // Debug log: a change of mode, of the focus.
    void log_changes(const PilotSnapshot& s);

    struct Track {
        GridPoint at{};
        std::uint8_t rarity = 0;
        std::int32_t life = 0;
        std::int32_t life_max = 0;
        float dist = 0.0f;
        std::chrono::steady_clock::time_point seen{};
        // First attack at it, and its life then. Zero time when never hit.
        std::chrono::steady_clock::time_point hit{};
        std::int32_t life_at_hit = 0;
        bool gave_up = false;
        // Length of the walk there when no straight line leads to it, and when
        // that was planned.
        float way = 0.0f;
        std::chrono::steady_clock::time_point way_at{};
        // The last decision logged for it, so a log line is a change.
        const char* why = "";
        // Its life over time since the first hit, newest last.
        std::deque<std::pair<std::chrono::steady_clock::time_point, std::int32_t>>
            samples;
    };

    void track(const ActivitySnapshot& activity, GridPoint pos,
               std::chrono::steady_clock::time_point now);
    void sense_danger(const LifeSnapshot* life,
                      std::chrono::steady_clock::time_point now);
    // Wanted, in reach (a way there within range), not given up; budgets checked (and spent ones given
    // up) on the way. Null when nothing.
    std::pair<std::int32_t, const Track*> choose_focus(
        const PilotConfig& cfg, bool spaced, const NavGrid& nav, GridPoint pos,
        std::chrono::steady_clock::time_point now);
    // Life per second taken off `t` over the window, unknown (< 0) until a
    // full window has passed since the first hit.
    [[nodiscard]] float damage_rate(
        const Track& t, std::chrono::steady_clock::time_point now) const;
    [[nodiscard]] float eta(const Track& t,
                            std::chrono::steady_clock::time_point now) const;
    // True from the tick we attack until the actor's action has been seen
    // and then destroyed. Covers the gap before UsingAbility is set.
    bool attack_busy(const SkillsSnapshot& skills,
                     std::chrono::steady_clock::time_point now);
    // `p` is floor on a straight open line from `pos`.
    [[nodiscard]] bool reachable(const Explorer& route, GridPoint pos,
                                 GridPoint p) const;
    // Some hostile is within a few cells of the stretch pos..aim.
    [[nodiscard]] bool crowded(const ActivitySnapshot& activity, GridPoint pos,
                               GridPoint aim) const;

    Mover mover_;
    Looter looter_;
    std::unordered_map<std::int32_t, Track> tracks_;
    std::int32_t focus_ = 0;
    std::int32_t logged_focus_ = 0;
    float window_s_ = kDpsWindowDefault;
    // The last scan of hostiles was incomplete: absent monsters may still be
    // there.
    bool blind_ = false;
    std::chrono::steady_clock::time_point last_tick_{};
    std::string logged_mode_;
    float dps_ = 0.0f;

    // Health lost, per tick, over the danger window.
    std::deque<std::pair<std::chrono::steady_clock::time_point, std::int32_t>>
        losses_;
    std::int32_t last_ehp_ = -1;
    std::int32_t last_ehp_max_ = 0;
    float danger_ = 0.0f;
    std::chrono::steady_clock::time_point leave_until_{};

    // Direction the route last went, for whether a target is ahead.
    float route_dx_ = 0.0f;
    float route_dy_ = 0.0f;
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
