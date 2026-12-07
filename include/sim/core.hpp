#pragma once

#include "base/event_log.hpp"
#include "model/activity.hpp"
#include "model/buffs.hpp"
#include "model/controls.hpp"
#include "model/flask.hpp"
#include "model/game_ui.hpp"
#include "model/life.hpp"
#include "model/skills.hpp"
#include "sim/auto_play.hpp"
#include "sim/config.hpp"
#include "sim/flask_auto.hpp"
#include "sim/frame_log.hpp"
#include "sim/low_life_pause.hpp"
#include "sim/observer.hpp"
#include "sim/resume.hpp"
#include "sim/skill_auto.hpp"
#include "sim/snapshot.hpp"

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <vector>

namespace poe::sim {

// What the game showed one tick: the Sim reads it from the game, a test's
// world (tests/toy_world.hpp) makes it.
struct TickInput {
    std::chrono::steady_clock::time_point now;
    // The area, its Area* (0 between areas): what Core::enter was given.
    std::uintptr_t area = 0;
    // The escape menu is open.
    bool paused = false;
    // When human input last reached the game; zero for none.
    std::chrono::steady_clock::time_point manual_at{};
    std::optional<LifeSnapshot> life;
    std::optional<GameUiSnapshot> game_ui;
    std::optional<BuffsSnapshot> buffs;
    std::optional<FlaskBarSnapshot> flasks;
    std::optional<SkillsSnapshot> skills;
    ActivitySnapshot activity;
};

// What the UI asked for since the last tick.
struct Commands {
    AutoPlayCommands auto_play;
    std::vector<int> flasks;
    std::vector<SkillUse> skills;
};

// What one tick came to.
struct CoreTick {
    // Everything but what only the Sim has (player, camera, action_note,
    // event_log) and the times of the reads.
    FrameSnapshot snap;
    // Health fell to the pause threshold: open the escape menu.
    bool pause = false;
};

// Everything a tick decides, without the game: the flask and skill
// automation, the uses the UI asked for, auto-play (and whether the player or
// the escape menu holds it), going on from a reload, and what goes to the
// event log: the area, frames, the Observer's events, memos, the route's
// skipped cells, movement records. What it hands the game goes through
// Controls, every call of it recorded (frames).
//
// The Sim runs it on what it reads of the game; tests run it on a world of
// their own (ToyRun), so the tick is the same in both.
class Core {
   public:
    using Clock = std::chrono::steady_clock;

    explicit Core(EventSink& log, Planning planning = Planning::Worker)
        : auto_play_(planning), log_(log) {}

    // A reload, before the first tick: the event log's lines of the area the
    // last overlay was in (EventLog::take_resume), its "area" line first.
    // What they fold to (sim/resume.hpp) is put back once in that area with
    // its walk grid read, within kResumeWait of the first tick; else dropped.
    void resume_from(const std::vector<std::string>& lines);
    // What is put back from the event log, until it is (Resume::items and
    // ::pois are for the Sim's ActivityTracker).
    [[nodiscard]] const std::optional<Resume>& resuming() const { return resume_; }
    // Movement skill uses from before (log_move's lines), learned from.
    void seed_moves(const std::vector<std::string>& lines);

    // The area of this tick, its Area* (0 between areas). Another one is
    // written to the log ("area", with the player's cell `pos`; the log
    // numbers it) and everything of the last is forgotten: true then.
    bool enter(std::uintptr_t area, GridPoint pos);
    // Not in an instance: everything of the area is forgotten (not which
    // area it was).
    void leave();

    CoreTick tick(const Config& cfg, Commands commands, TickInput in, Controls& ctl);

    [[nodiscard]] const AutoPlay& auto_play() const { return auto_play_; }

   private:
    void reset();
    void resume(const ActivitySnapshot& activity, Clock::time_point now);

    FlaskAutomator flasks_;
    SkillAutomator skills_;
    LowLifePauser pauser_;
    AutoPlay auto_play_;
    FrameWriter frames_;
    Observer observer_;
    MemoLog memo_log_;
    EventSink& log_;
    std::uintptr_t area_ = 0;
    std::optional<Resume> resume_;
    // Dropped when not put back by then; set on the first tick.
    std::optional<Clock::time_point> resume_by_;
};

}  // namespace poe::sim
