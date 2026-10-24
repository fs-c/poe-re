#pragma once

#include "game/activity.hpp"
#include "sim/explore_plan.hpp"
#include "sim/movement.hpp"

#include <atomic>
#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <optional>
#include <string>
#include <vector>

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
    // ActiveSkills ids of the movement skills auto-play uses. Empty walks.
    std::string travel_id;
    std::string blink_id;
};

// The route: a tour that sees every reachable part of the area, walked a leg
// at a time. It plans and tracks progress; the Pilot moves the character.
//
// Coverage is stamped from the player's position every tick, running or not,
// so manual play counts. Start plans a tour over whatever is still open from
// where the player stands, which is also how a stopped run resumes.
// Planning runs on a worker thread; the tick only polls it. Legs are priced
// with the MoveModel (straighten), so they suit the movement skills.
//
// Only following counts: a leg makes progress or is stuck while the Pilot
// follows it. Afterwards the leg continues from wherever the player is, or is
// planned again when the player is no longer near it. A leg that makes no
// progress is planned again, and after a few tries its stop is skipped.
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

    // Every tick: coverage, and planning while running. `model` prices the
    // next leg planned.
    void update(const ExploreConfig& cfg, const ActivitySnapshot& activity,
                const MoveModel& model);

    // Following the route from `pos`: the furthest leg point within `cap` on
    // a straight open line, or nothing while planning, after leaving the leg,
    // or when explored. `carried` while a movement skill moves the player,
    // which is never stuck.
    std::optional<GridPoint> follow(GridPoint pos, int cap, bool carried,
                                    std::chrono::steady_clock::time_point now);

    // The walk grid's floor, for goals off the route. Null before the first
    // plan.
    [[nodiscard]] const NavGrid* nav() const { return nav_.get(); }

    [[nodiscard]] ExploreSnapshot snapshot() const;

   private:
    struct JobResult {
        std::shared_ptr<const NavGrid> nav;
        std::optional<Tour> tour;
        std::vector<GridPoint> path;
    };

    void track_walk(const std::shared_ptr<const WalkMap>& walk);
    // Tour from `from` when `goal` is empty, else one leg to `goal`.
    void launch(GridPoint from, std::optional<GridPoint> goal);
    void cancel_job();
    void take_job();
    void plan(GridPoint pos);
    [[nodiscard]] bool stop_done(const TourStop& stop) const;
    // Leave the current stop. Targets it did not get to see are skipped.
    void skip_stop();
    void drop_path();
    void on_stuck();

    bool running_ = false;
    bool done_ = false;
    std::string note_;
    // Last note written to the debug log, which gets each change.
    std::string logged_note_;
    int radius_ = kExploreRadius;
    MoveModel model_;

    std::shared_ptr<const WalkMap> walk_;
    std::shared_ptr<const NavGrid> nav_;
    Coverage coverage_;
    std::vector<std::uint8_t> skipped_;
    std::optional<Tour> tour_;
    std::size_t stop_ = 0;

    // Current leg, location cells, and the index of the point we are nearest.
    std::vector<GridPoint> path_;
    std::size_t path_i_ = 0;

    GridPoint stuck_pos_{};
    std::chrono::steady_clock::time_point stuck_since_{};
    int stuck_count_ = 0;

    std::future<JobResult> job_;
    std::shared_ptr<Cancel> job_cancel_;
    bool job_tour_ = false;
};

}  // namespace poe::sim
