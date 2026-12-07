#pragma once

#include "model/activity.hpp"
#include "model/controls.hpp"
#include "model/life.hpp"
#include "model/skills.hpp"
#include "sim/config.hpp"
#include "sim/decide.hpp"
#include "sim/explore.hpp"
#include "sim/movement.hpp"
#include "sim/pilot.hpp"

#include <chrono>
#include <memory>
#include <optional>
#include <utility>
#include <vector>

namespace poe::sim {

// What auto-play is told to do, one tick.
struct AutoPlayCommands {
    // Exploring on, or auto-play (whatever it is doing) off.
    bool toggle = false;
    // The learning mode on (where the player stands), or off.
    bool toggle_learning = false;
    // To this cell instead of exploring.
    std::optional<GridPoint> go_to;
};

// What auto-play did, one tick.
struct AutoPlayFrame {
    // `running` is auto-play being on.
    ExploreSnapshot explore;
    PilotSnapshot pilot;
    // A trip began this tick (go_to, or the learning mode's to where the
    // player stands).
    std::optional<GridPoint> went_to;
    // Milliseconds spent: the route, the Pilot, and the route's snapshot.
    float explore_ms = 0.0f;
    float pilot_ms = 0.0f;
    float snapshot_ms = 0.0f;
};

// Auto-play: the Explorer's route and the Pilot that plays along it, and
// whether they are on. It explores the area, fighting on the way, until the
// area is explored or it is toggled off; or goes to a cell and stays there
// (go_to); or, in the learning mode (sim/trainer.hpp), stays where the player
// stood and runs trials of the movement skills until they are done.
//
// No game reads: what it sees comes in with each tick, what it does goes out
// through Controls. The Sim runs it on the game; tests run it on a world of
// their own (tests/toy_world.hpp).
class AutoPlay {
   public:
    explicit AutoPlay(Planning planning = Planning::Worker) : explorer_(planning) {}

    // Another area: everything of the last is forgotten, and auto-play is off.
    void reset();

    // A reload: the area as the last overlay left it (Explorer::restore) ...
    void restore(const std::shared_ptr<const WalkMap>& walk, const std::vector<GridPoint>& seen,
                 const std::vector<GridPoint>& skipped);
    // ... and auto-play running again as it did: exploring, or to
    // `destination` (in the learning mode when `learning`: its trials begin
    // again), with what it remembered of each entity.
    void resume(std::optional<GridPoint> destination, bool learning,
                const std::vector<std::pair<TaskKey, Memo>>& memos);
    // Records of movement skill uses from before (the event log), learned from.
    void seed_moves(const std::vector<MoveRecord>& records) { pilot_.seed_moves(records); }

    // One tick. Coverage counts whether it is on or not; `hold` keeps the
    // Pilot from acting (planning carries on).
    AutoPlayFrame tick(const AutoPlayConfig& cfg, const AutoPlayCommands& commands,
                       const ActivitySnapshot& activity, const SkillsSnapshot* skills,
                       const LifeSnapshot* life, Controls& ctl,
                       std::chrono::steady_clock::time_point now, PilotHold hold);

    [[nodiscard]] bool on() const { return on_; }
    [[nodiscard]] bool learning() const { return learning_; }

    // For the event log: the cells the route gave up and the movement records
    // done since the last call, and what is remembered of each entity.
    [[nodiscard]] std::vector<GridPoint> take_skipped() { return explorer_.take_skipped(); }
    [[nodiscard]] std::vector<MoveRecord> take_move_records() {
        return pilot_.take_move_records();
    }
    [[nodiscard]] const EntityMemory& memory() const { return pilot_.memory(); }

   private:
    Explorer explorer_;
    Pilot pilot_;
    bool on_ = false;
    bool learning_ = false;
};

}  // namespace poe::sim
