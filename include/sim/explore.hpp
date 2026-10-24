#pragma once

#include "game/activity.hpp"
#include "sim/explore_plan.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>

namespace poe {
class Actions;
class Game;
struct PlayerSnapshot;
struct SkillSnapshot;
struct SkillsSnapshot;
}  // namespace poe

namespace poe::sim {

enum class CoverState : std::uint8_t {
    None = 0,     // no reachable floor, or no plan yet and not covered
    Open = 1,     // reachable, not seen yet
    Covered = 2,  // within the radius of where the player has been
    Skipped = 3,  // a stop for it was stuck or unreachable
};

struct ExploreSnapshot {
    bool running = false;
    bool done = false;
    std::string note;
    int stops_left = 0;
    // Reachable cover cells, not yet seen and seen.
    int open_left = 0;
    int covered = 0;
    // Seconds until auto-play takes over again after manual input. 0 when
    // auto-play is not waiting on the player.
    float manual_left_s = 0.0f;
    // Location cells: the rest of the current leg, and the remaining stops.
    std::vector<GridPoint> path;
    std::vector<GridPoint> stops;
    bool has_click = false;
    GridPoint click{};
    // CoverState per cover cell (kCoverBlock location cells), row-major.
    int cover_w = 0;
    int cover_h = 0;
    std::vector<std::uint8_t> cover;
};

// Seconds without human input before auto-play takes over again.
inline constexpr float kManualPauseMin = 0.5f;
inline constexpr float kManualPauseMax = 30.0f;
inline constexpr float kManualPauseDefault = 1.0f;

struct ExploreConfig {
    int radius = kExploreRadius;
    float manual_pause_s = kManualPauseDefault;
    // ActiveSkills ids of the movement skills used along the route. Empty
    // walks.
    std::string travel_id;
    std::string blink_id;
};

// Why the explorer is not clicking this tick.
enum class ExploreHold {
    None,
    Fight,   // combat is engaged and moves the player
    Manual,  // the player is in control
    Paused,  // the game is paused (escape menu)
};

// Walks a tour that sees every reachable part of the area.
//
// Coverage is stamped from the player's position every tick, running or not,
// so manual play counts. Start plans a tour over whatever is still open from
// where the player stands, which is also how a stopped run resumes.
// Planning runs on a worker thread; the tick only polls it.
//
// While held (combat engaged, the player in control, the game paused)
// nothing is clicked and nothing counts as stuck. Afterwards the leg continues from wherever the player is, or is planned again when the
// player is no longer near it. A leg that makes no progress is planned again,
// and after a few tries its stop is skipped.
//
// Along a long enough straight stretch of the leg the blink skill is cast
// whenever it is ready, and the travel skill in between. When a travel skill
// is about to end (near where it was aimed or its learned reach, or stopped)
// a ready blink goes out, which cuts recovery such as a slam's; otherwise the
// move is clicked, which a held move input does: the character walks on.
class Explorer {
   public:
    Explorer() = default;
    ~Explorer();
    Explorer(const Explorer&) = delete;
    Explorer& operator=(const Explorer&) = delete;

    // Area change: forget the area, coverage included.
    void reset();
    void start();
    void stop();
    [[nodiscard]] bool running() const { return running_; }
    // A travel skill it cast is out. It finishes it (blink or walk on), so
    // combat stands down meanwhile.
    [[nodiscard]] bool travelling() const { return running_ && travel_; }

    ExploreSnapshot update(const ExploreConfig& cfg,
                           const ActivitySnapshot& activity,
                           const SkillsSnapshot* skills,
                           Actions& actions,
                           const Game& game,
                           const PlayerSnapshot& player,
                           std::chrono::steady_clock::time_point now,
                           ExploreHold hold);

   private:
    struct JobResult {
        std::shared_ptr<const NavGrid> nav;
        std::optional<Tour> tour;
        std::vector<GridPoint> path;
    };

    void track_walk(const std::shared_ptr<const WalkMap>& walk);
    // Tour from `from` when `goal` is empty, else one leg to `goal`.
    void launch(GridPoint from, std::optional<GridPoint> goal, int radius);
    void cancel_job();
    void take_job();
    void step(const ExploreConfig& cfg,
              const ActivitySnapshot& activity,
              const SkillsSnapshot* skills,
              Actions& actions,
              const Game& game,
              const PlayerSnapshot& player,
              std::chrono::steady_clock::time_point now,
              ExploreHold hold);
    void follow(const ExploreConfig& cfg, GridPoint pos,
                const SkillsSnapshot& skills, Actions& actions,
                const Game& game, const PlayerSnapshot& player,
                std::chrono::steady_clock::time_point now);
    // While a travel cast is out: true, and casts the blink when it is about
    // to end. False once it has ended or never went out.
    bool follow_travel(const SkillSnapshot* travel, const SkillSnapshot* blink,
                       GridPoint pos, const SkillsSnapshot& skills,
                       Actions& actions, const Game& game,
                       const PlayerSnapshot& player,
                       std::chrono::steady_clock::time_point now);
    // Furthest leg cell within `cap` location cells on a straight open line.
    [[nodiscard]] std::optional<GridPoint> straight_ahead(GridPoint pos,
                                                          int cap) const;
    void cast(const SkillSnapshot& skill, GridPoint at, Actions& actions,
              const Game& game, const PlayerSnapshot& player);
    // Move toward `at`, at most every kClickInterval.
    void click(GridPoint at, std::uint16_t move_key, Actions& actions,
               const Game& game, const PlayerSnapshot& player,
               std::chrono::steady_clock::time_point now);
    [[nodiscard]] bool stop_done(const TourStop& stop) const;
    // Leave the current stop. Targets it did not get to see are skipped.
    void skip_stop();
    void drop_path();
    void on_stuck();
    [[nodiscard]] ExploreSnapshot snapshot() const;

    bool running_ = false;
    bool done_ = false;
    std::string note_;
    // Last note written to the debug log, which gets each change.
    std::string logged_note_;

    std::shared_ptr<const WalkMap> walk_;
    std::shared_ptr<const NavGrid> nav_;
    Coverage coverage_;
    std::vector<std::uint8_t> skipped_;
    std::optional<Tour> tour_;
    std::size_t stop_ = 0;

    // Current leg, a point per node, and the index of the point we are
    // nearest.
    std::vector<GridPoint> path_;
    std::size_t path_i_ = 0;
    bool has_click_ = false;
    GridPoint click_{};
    std::chrono::steady_clock::time_point next_click_{};

    // Movement skills. When each may be cast again, and the travel cast
    // that is out: when and where from it went out, where it was aimed,
    // whether its action has shown up or its end has been reached, and where
    // and when the player last moved.
    std::chrono::steady_clock::time_point next_travel_{};
    std::chrono::steady_clock::time_point next_blink_{};
    bool travel_ = false;
    bool travel_seen_ = false;
    bool travel_ending_ = false;
    std::chrono::steady_clock::time_point travel_at_{};
    GridPoint travel_from_{};
    GridPoint travel_to_{};
    GridPoint travel_pos_{};
    std::chrono::steady_clock::time_point travel_moved_{};
    // Furthest a travel skill of this id went before stopping on its own,
    // in location cells. 0 until one has.
    std::int16_t travel_reach_skill_ = 0;
    int travel_reach_ = 0;

    GridPoint stuck_pos_{};
    std::chrono::steady_clock::time_point stuck_since_{};
    int stuck_count_ = 0;

    std::future<JobResult> job_;
    std::shared_ptr<Cancel> job_cancel_;
    bool job_tour_ = false;
};

}  // namespace poe::sim
