#pragma once

#include "model/activity.hpp"
#include "model/controls.hpp"
#include "model/life.hpp"
#include "model/skills.hpp"
#include "sim/activate.hpp"
#include "sim/combat.hpp"
#include "sim/config.hpp"
#include "sim/decide.hpp"
#include "sim/door.hpp"
#include "sim/explore.hpp"
#include "sim/loot.hpp"
#include "sim/mover.hpp"
#include "sim/trainer.hpp"

#include <chrono>
#include <optional>
#include <string>
#include <vector>

namespace poe::sim {

// Ticks further apart than this mean the game was not running (paused).
inline constexpr auto kTickGap = std::chrono::milliseconds(250);

// Why the Pilot is not acting this tick.
enum class PilotHold {
    None,
    Manual,  // the player is in control
    Paused,  // the game is paused (escape menu)
};

struct PilotSnapshot {
    PilotMode mode = PilotMode::Off;
    std::string note;
    bool has_aim = false;
    GridPoint aim{};
    std::optional<FocusView> focus;
    float danger = 0.0f;  // incoming, fraction per second
    float health = 1.0f;  // left, fraction
    bool careful = false;  // Combat's careful stance
    // At the player: the crowd (sim::crowd) and the share of the ways out
    // monsters block.
    float crowd = 0.0f;
    float enclosed = 0.0f;
    // The actor's current action (its SkillId, 0 for none) and UsingAbility.
    std::int16_t action = 0;
    bool using_skill = false;
    float dps = 0.0f;     // learned from kills, 0 until one
    MoveModel model;
    // The attack range in location cells, and which skills could go out now.
    float range = 0.0f;
    bool attack_ready = false;
    bool blink_ready = false;
    bool travel_ready = false;
    bool travelling = false;  // a travel skill is carrying the player
    std::vector<TrackView> tracks;
    // Every task on offer this tick, scored, and the one chosen; what carrying
    // it out handed the game (Wait for nothing), and where.
    DecisionTrace decision;
    Intent::Do did = Intent::Do::Wait;
    GridPoint did_at{};
    // Risk per second of an errand (loot, chests) now: Combat::threat.
    float threat = 0.0f;
    // How the Mover's estimates stand; the learning mode's progress (empty
    // when off).
    std::string move_estimates;
    std::string learn;
};

// Plays. Each tick (see sim/decide.hpp):
//   1. the World: where decisions are made from (the player, or where the
//      travel skill that is out lands), walking distances from there and from
//      the route ahead, damage taken
//   2. proposals: Combat (leave, kill), Looter, Activator (activate, guard),
//      the Trainer (the learning mode's trials), and following the route,
//      always on offer at a rate of 1. Loot and
//      chests risk what Combat's threat says while doing them, and the crowd
//      where they are
//   3. the Arbiter picks one, given the lock of the action in flight: a swing
//      is never cut, but the winner's moves go out during it (the game holds
//      them until the hit lands: that is gliding); while a travel skill is
//      out the Mover finishes it toward the winner; an Interact walk is cut
//      only by a wide margin
//   4. its part carries it out as an Intent: moves through the Mover, casts
//      and clicks through Controls. A task whose moves get the player nowhere
//      (StallWatch) is left alone kStallBan, and given up after kMaxStalls. A move
//      whose way crosses a closed door (the walk grid has them open) opens
//      it first, whichever part moves.
// The event log gets each change of the chosen task whole, as a "decision"
// event (sim/observer.hpp).
class Pilot {
   public:
    void reset();

    // The movement the planner prices legs with.
    [[nodiscard]] MoveModel model(const MoveSkills& move) const {
        return mover_.model(move);
    }

    // What it remembers of each entity: logged, and put back on a reload.
    // Cleared whenever auto-play is not running.
    [[nodiscard]] const EntityMemory& memory() const { return memory_; }
    [[nodiscard]] EntityMemory& memory() { return memory_; }

    // The learning mode (Trainer): a new plan when turned on.
    void learn(bool on);
    // Its plan is over.
    [[nodiscard]] bool learn_done() const { return trainer_.done(); }
    // Records of movement skill uses from before (the event log), learned
    // from (Mover::seed).
    void seed_moves(const std::vector<MoveRecord>& records) { mover_.seed(records); }
    // The Mover's records done since the last call, for the event log.
    [[nodiscard]] std::vector<MoveRecord> take_move_records() {
        return mover_.take_records();
    }

    PilotSnapshot tick(const AutoPlayConfig& cfg, const ActivitySnapshot& activity,
                       const SkillsSnapshot* skills, const LifeSnapshot* life,
                       const MoveSkills& move, Explorer& route, Controls& ctl,
                       std::chrono::steady_clock::time_point now, PilotHold hold);

   private:
    PilotSnapshot decide(const AutoPlayConfig& cfg, const ActivitySnapshot& activity,
                         const SkillsSnapshot* skills, const LifeSnapshot* life,
                         const MoveSkills& move, Explorer& route, Controls& ctl,
                         std::chrono::steady_clock::time_point now, PilotHold hold);
    // Walking distances from `pos` and from the route ahead, built again once
    // their origin has moved on.
    void refresh_fields(const Explorer& route, GridPoint pos);
    Intent run(const World& w, const Task& task);
    // Following the route from `here`: on toward the next leg point.
    Intent follow_route(const World& w, Explorer& route, GridPoint here);
    // A move from `here` whose straight line crosses a closed door (the walk
    // grid has them open) opens the door instead, whichever part it is for.
    void open_doors(const World& w, GridPoint here, Intent& in);
    // Debug log: a change of mode.
    void log_changes(const PilotSnapshot& s);

    Mover mover_;
    Combat combat_;
    DoorOpener doors_;
    Looter looter_;
    Activator activator_;
    Trainer trainer_;
    Arbiter arbiter_;
    EntityMemory memory_;
    StallWatch stalls_;
    DistanceField around_;
    DistanceField ahead_;
    // The task carried out last tick.
    std::optional<TaskKey> acting_;
    std::chrono::steady_clock::time_point last_tick_{};
    PilotMode logged_mode_ = PilotMode::Off;
};

}  // namespace poe::sim
