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
    int open_left = 0;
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

struct ExploreConfig {
    int radius = kExploreRadius;
};

// Walks a tour that sees every reachable part of the area.
//
// Coverage is stamped from the player's position every tick, running or not,
// so manual play counts. Start plans a tour over whatever is still open from
// where the player stands, which is also how a stopped run resumes.
// Planning runs on a worker thread; the tick only polls it.
//
// While `hold` is set (combat engaged) nothing is clicked. Afterwards the
// leg continues from wherever the player is, or is planned again when the
// player is no longer near it. A leg that makes no progress is planned again,
// and after a few tries its stop is skipped.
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

    ExploreSnapshot update(const ExploreConfig& cfg,
                           const ActivitySnapshot& activity,
                           const SkillsSnapshot* skills,
                           Actions& actions,
                           const Game& game,
                           const PlayerSnapshot& player,
                           std::chrono::steady_clock::time_point now,
                           bool hold);

   private:
    struct JobResult {
        std::shared_ptr<const NavGrid> nav;
        std::optional<Tour> tour;
        std::vector<GridPoint> path;
    };

    void track_walk(const std::shared_ptr<const WalkMap>& walk);
    // Tour from `from` when `goal` is empty, else one leg to `goal` (nav).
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
              bool hold);
    void follow(GridPoint pos, std::uint16_t move_key, Actions& actions,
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

    std::shared_ptr<const WalkMap> walk_;
    std::shared_ptr<const NavGrid> nav_;
    Coverage coverage_;
    std::vector<std::uint8_t> skipped_;
    std::optional<Tour> tour_;
    std::size_t stop_ = 0;

    // Current leg, nav cells, and the index of the cell we are nearest.
    std::vector<GridPoint> path_;
    std::size_t path_i_ = 0;
    bool has_click_ = false;
    GridPoint click_{};
    std::chrono::steady_clock::time_point next_click_{};

    GridPoint stuck_pos_{};
    std::chrono::steady_clock::time_point stuck_since_{};
    int stuck_count_ = 0;

    std::future<JobResult> job_;
    std::shared_ptr<Cancel> job_cancel_;
    bool job_tour_ = false;
};

}  // namespace poe::sim
