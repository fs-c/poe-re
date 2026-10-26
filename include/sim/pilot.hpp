#pragma once

#include "game/activity.hpp"
#include "game/actions.hpp"
#include "game/life.hpp"
#include "game/skills.hpp"
#include "sim/activate.hpp"
#include "sim/config.hpp"
#include "sim/door.hpp"
#include "sim/explore.hpp"
#include "sim/loot.hpp"
#include "sim/mover.hpp"

#include <chrono>
#include <cstdint>
#include <deque>
#include <string>
#include <unordered_map>
#include <vector>

namespace poe::sim {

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

// What the Pilot did this tick.
enum class PilotMode : std::uint8_t {
    Off,      // auto-play is not running
    Paused,   // the game is paused
    Manual,   // the player is in control
    Waiting,  // it cannot act yet (see the note)
    Leave,
    Attack,
    Stay,
    Space,  // stay, keeping further out while taking damage
    Door,   // opening a closed door on the route
    Loot,
    Activate,  // clicking a chest or strongbox open, or staying by one
    Route,
};

[[nodiscard]] const char* pilot_mode_name(PilotMode mode);

struct PilotSnapshot {
    PilotMode mode = PilotMode::Off;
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
//   door    a closed door the route crosses within reach is opened
//   loot    a wanted item on the ground within reach is picked up
//   activate a chest or strongbox close by is clicked open, no Kill focus;
//           one with a stay is stayed by until it is over (see Activator)
//   route   on along the route, with the movement skills
// At danger_space a stay keeps further out, budgets halve, and travel skills
// are not cast through monsters. Door, loot and activate click Interact: the
// game walks there, and while it does the others wait.
//
// The focus is the wanted monster (rarity rule; Kill for every one near the
// Seek POI being stayed by) in reach: highest rarity, then nearest, kept while
// it stays wanted. A Kill target is given up once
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

    // The POIs the route is to go by.
    [[nodiscard]] std::vector<Objective> objectives(
        const AutoPlayConfig& cfg, const ActivitySnapshot& activity) const {
        return activator_.objectives(cfg, activity);
    }

    PilotSnapshot tick(const AutoPlayConfig& cfg, const ActivitySnapshot& activity,
                       const SkillsSnapshot* skills, const LifeSnapshot* life,
                       const MoveSkills& move, Explorer& route,
                       const Controls& ctl,
                       std::chrono::steady_clock::time_point now,
                       PilotHold hold);

   private:
    PilotSnapshot decide(const AutoPlayConfig& cfg, const ActivitySnapshot& activity,
                         const SkillsSnapshot* skills, const LifeSnapshot* life,
                         const MoveSkills& move, Explorer& route,
                         const Controls& ctl,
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
    // The rule for it: its rarity's, or Kill near a Seek POI being stayed by.
    [[nodiscard]] RarityRule rule_for(const AutoPlayConfig& cfg, const Track& t) const;
    void sense_danger(const LifeSnapshot* life,
                      std::chrono::steady_clock::time_point now);
    // Wanted, in reach (a way there within range), not given up; budgets checked (and spent ones given
    // up) on the way. Null when nothing.
    std::pair<std::int32_t, const Track*> choose_focus(
        const AutoPlayConfig& cfg, bool spaced, const NavGrid& nav, GridPoint pos,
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
    // Some monster is within a few cells of the stretch pos..aim.
    [[nodiscard]] bool crowded(const ActivitySnapshot& activity, GridPoint pos,
                               GridPoint aim) const;

    Mover mover_;
    DoorOpener doors_;
    Looter looter_;
    Activator activator_;
    // Who made the last Interact click: its walk is theirs.
    enum class Clicker : std::uint8_t { None, Door, Loot, Activate };
    Clicker clicked_by_ = Clicker::None;
    std::unordered_map<std::int32_t, Track> tracks_;
    std::int32_t focus_ = 0;
    std::int32_t logged_focus_ = 0;
    float window_s_ = 0.0f;
    // The last scan of hostiles was incomplete: absent monsters may still be
    // there.
    bool blind_ = false;
    std::chrono::steady_clock::time_point last_tick_{};
    PilotMode logged_mode_ = PilotMode::Off;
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
