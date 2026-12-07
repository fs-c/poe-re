#include "sim/auto_play.hpp"

#include "sim/mover.hpp"

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

float ms(Clock::time_point from, Clock::time_point to) {
    return std::chrono::duration<float, std::milli>(to - from).count();
}

}  // namespace

void AutoPlay::reset() {
    explorer_.reset();
    pilot_.reset();
    on_ = false;
    learning_ = false;
}

void AutoPlay::restore(const std::shared_ptr<const WalkMap>& walk,
                       const std::vector<GridPoint>& seen,
                       const std::vector<GridPoint>& skipped) {
    explorer_.restore(walk, seen, skipped);
}

void AutoPlay::resume(std::optional<GridPoint> destination, bool learning,
                      const std::vector<std::pair<TaskKey, Memo>>& memos) {
    on_ = true;
    learning_ = learning && destination.has_value();
    if (destination) {
        explorer_.go_to(*destination);
    } else {
        explorer_.start();
    }
    for (const auto& [key, memo] : memos) {
        pilot_.memory()[key] = memo;
    }
}

AutoPlayFrame AutoPlay::tick(const AutoPlayConfig& cfg, const AutoPlayCommands& commands,
                             const ActivitySnapshot& activity, const SkillsSnapshot* skills,
                             const LifeSnapshot* life, Controls& ctl,
                             std::chrono::steady_clock::time_point now, PilotHold hold) {
    AutoPlayFrame frame;
    if (commands.toggle) {
        on_ = !on_;
        if (on_) {
            explorer_.start();
        }
    }
    std::optional<GridPoint> go_to = commands.go_to;
    if (commands.toggle_learning && !learning_ && activity.valid) {
        // Stays here, as a trip to where the player stands.
        go_to = activity.pos;
        learning_ = true;
    } else if (commands.toggle_learning && learning_) {
        on_ = false;
    }
    if (go_to) {
        on_ = true;
        explorer_.go_to(*go_to);
        frame.went_to = go_to;
    }
    if (!on_ && explorer_.running()) {
        explorer_.stop();
    }
    // The route plans with the movement the Pilot has.
    const MoveSkills move =
        skills != nullptr ? movement_skills(*skills, cfg.travel_id, cfg.blink_id)
                          : MoveSkills{};
    const auto explore_from = Clock::now();
    explorer_.update(activity, pilot_.model(move), now);
    // The Explorer ends auto-play when the area is explored; the learning
    // mode ends with it, and ends it when its plan is over.
    on_ = on_ && explorer_.running() && !pilot_.learn_done();
    learning_ = learning_ && on_;
    pilot_.learn(learning_);
    const auto pilot_from = Clock::now();
    frame.pilot = pilot_.tick(cfg, activity, skills, life, move, explorer_, ctl, now, hold);
    const auto snapshot_from = Clock::now();
    frame.explore = explorer_.snapshot();
    frame.explore.running = on_;
    frame.explore.learning = learning_;
    frame.explore_ms = ms(explore_from, pilot_from);
    frame.pilot_ms = ms(pilot_from, snapshot_from);
    frame.snapshot_ms = ms(snapshot_from, Clock::now());
    return frame;
}

}  // namespace poe::sim
