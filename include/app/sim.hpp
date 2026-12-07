#pragma once

#include "base/event_log.hpp"
#include "game/actions.hpp"
#include "game/activity.hpp"
#include "game/census.hpp"
#include "game/game.hpp"
#include "game/player.hpp"
#include "game/stats.hpp"
#include "sim/config.hpp"
#include "sim/core.hpp"
#include "sim/observer.hpp"
#include "sim/snapshot.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <vector>

namespace poe::sim {

// Reads the game each tick into what the Core (sim/core.hpp) decides from,
// runs it, and publishes what it saw. The tick runs on the game's Area_Tick (a
// worker thread); game calls are made from there, except the escape menu,
// which belongs to the window thread. The EntityCensus logs every entity.
//
// Loaded again into the same game (a reload), it goes on from the event log:
// the Core puts back what auto-play had, the census and the ActivityTracker
// what they knew of the area.
class Sim {
   public:
    // `events`: the log events() writes to while the Sim runs (its resume
    // lines, its cap, its path for the panel).
    Sim(const Game& game, EventLog& events) : game_(game), actions_(game), events_(events) {}

    // Scanner thread: AOB scans, until everything is found. The first call
    // also reads what was learned of the movement skills before (the newest
    // log_move lines of the event log), for the first tick.
    void scan();
    [[nodiscard]] bool ready() const;

    // Area_Tick. `request_pause` asks the window thread to toggle_pause().
    void tick(const std::function<void()>& request_pause);

    // Any thread.
    [[nodiscard]] std::shared_ptr<const FrameSnapshot> snapshot() const;
    [[nodiscard]] Config config() const;
    void set_config(Config cfg);
    // Auto-play: explore the area, fighting on the way. Stops on area change
    // and when the area is explored. Starting again resumes from what is
    // already covered.
    void toggle_auto_play();
    // Auto-play to `at` (location cells) instead of exploring: on the way it
    // fights, loots and opens what is worth it, as when exploring, and stays
    // there, fighting, until toggled off. Waiting on manual input ends.
    void go_to(GridPoint at);
    // The learning mode (sim/trainer.hpp): auto-play stays where the player
    // stands and runs trials of the movement skills, fighting what comes;
    // it stops when they are done. Toggled again, or auto-play toggled, ends it.
    void toggle_learning();
    // Human input that reaches the game: auto-play waits until there has been
    // none for AutoPlayConfig::manual_pause_s.
    void note_manual_input();
    // Any input that reached the window, for the event log. Window thread.
    void note_input(const InputEvent& e);
    // Run on the next tick.
    void use_flask(int slot);
    void use_skill(SkillUse use);

    // Window thread: opens the escape menu, or closes it.
    void toggle_pause();

    // The camera and the player's position, read now rather than as of the
    // last tick: the game draws more often than it ticks, so a world overlay
    // projected from the snapshot trails the picture. Present thread.
    struct LiveView {
        CameraSnapshot camera;
        float x = 0.0f;
        float y = 0.0f;
    };
    [[nodiscard]] std::optional<LiveView> live_view() const;

   private:
    void publish(FrameSnapshot snap);

    const Game& game_;
    LocalPlayerLocator locator_;
    Actions actions_;
    // Stat ids, from Data/Stats.dat once the game has it loaded.
    StatIds stat_ids_;
    std::chrono::steady_clock::time_point stat_ids_retry_{};
    ActivityTracker activity_;
    EntityCensus census_;
    EventLog& events_;
    Core core_;
    // scan()'s movement lines, for the first tick (under mu_).
    bool moves_read_ = false;
    std::vector<std::string> move_lines_;
    // The first tick took the event log's lines to go on from.
    bool loaded_ = false;
    // A tick has run since the overlay loaded.
    bool ticked_ = false;

    mutable std::mutex mu_;
    Config cfg_;
    std::shared_ptr<const FrameSnapshot> snap_ = std::make_shared<FrameSnapshot>();
    // What the UI asked for, for the next tick (under mu_).
    Commands commands_;
    // Window thread: when the mouse moving was last logged.
    std::chrono::steady_clock::time_point input_moved_{};
    // steady_clock ticks of the last human input, 0 for none.
    std::atomic<std::int64_t> manual_at_{0};
    // The escape menu is open: input then belongs to the menu, not the game.
    std::atomic<bool> paused_{false};
    // TickTimes::peak, since when, and when a slow tick was last logged.
    float peak_ms_ = 0.0f;
    std::chrono::steady_clock::time_point peak_at_{};
    std::chrono::steady_clock::time_point slow_logged_{};
};

}  // namespace poe::sim
