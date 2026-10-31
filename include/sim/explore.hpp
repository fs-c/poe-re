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
#include <utility>
#include <vector>

namespace poe::sim {

enum class CoverState : std::uint8_t {
    None = 0,     // no reachable floor, or no plan yet and not covered
    Open = 1,     // reachable, not seen yet
    Covered = 2,  // within the radius of where the player has been
    Skipped = 3,  // a stop for it was stuck or unreachable
};

// What became of a tour stop.
enum class StopState : std::uint8_t {
    Pending = 0,  // still to walk to (the first one is the current stop)
    Reached = 1,  // walked to
    Passed = 2,   // everything it was for got seen on the way to another
    Skipped = 3,  // stuck or unreachable; what it was for is given up
};

struct ExploreStop {
    GridPoint at{};
    int number = 0;  // position in the tour, from 1
    StopState state = StopState::Pending;
    bool objective = false;
    // The planned walk from the previous stop (empty for the first).
    std::vector<GridPoint> link;
};

struct ExploreSnapshot {
    bool running = false;
    bool done = false;
    std::string note;
    int stops_left = 0;
    // Reachable cover cells, not yet seen and seen.
    int open_left = 0;
    int covered = 0;
    // Location cells around the player that count as seen.
    int radius = 0;
    // Seconds until auto-play takes over again after manual input. 0 when
    // auto-play is not waiting on the player.
    float manual_left_s = 0.0f;
    // Location cells: the rest of the current leg, and every stop of the tour
    // in its fixed walking order.
    std::vector<GridPoint> path;
    std::vector<ExploreStop> stops;
    // `tour` counts the plans of the tour; `tour_reason` says why the last one
    // happened.
    int tour = 0;
    std::string tour_reason;
    int stop_total = 0;
    int stop_current = 0;  // number of the stop being walked to, 0 when none
    int stuck = 0;         // stucks on the current stop
    float leg_left = 0.0f;  // location cells to go on the current leg
    // CoverState per cover cell (kCoverBlock location cells), row-major.
    int cover_w = 0;
    int cover_h = 0;
    std::vector<std::uint8_t> cover;
    // Per cover cell: the number of the stop planned to see it, 0 for none.
    std::vector<std::uint16_t> owner;
    // Where the route goes instead of exploring (Explorer::go_to).
    std::optional<GridPoint> destination;
};

// The route: a tour that sees every reachable part of the area and goes by
// every objective worth the walking its stop adds, walked a leg at a time. It
// plans and tracks progress; the Pilot moves the character.
//
// An objective turning up after the tour was planned is put into the rest of
// it where it adds the least walking, if that is worth it. The route does not
// leave an objective's stop on arriving: the stop is the Pilot's step
// (objective_step) until the objective is no longer wanted (opened, given
// up), and then counts as passed. Each objective gets at most one stop a tour.
//
// The whole tour is planned again, at most every kReplanEvery, when an
// objective turned up or the route was left for a while (a detour), so its
// order suits where the player is now. The old tour is followed meanwhile.
//
// Going to a destination (go_to) instead, the tour is a trip there: a stop
// by each objective worth the walking it adds on the way, then the
// destination, which is stayed at like an objective's stop: following the
// route there walks back to it, until start, stop or another go_to.
//
// Coverage is stamped from the player's position every tick, running or not,
// so manual play counts. Start plans a tour over whatever is still open from
// where the player stands, which is also how a stopped run resumes.
// Planning runs on a worker thread; the tick only polls it. Legs are priced
// with the MoveModel (straighten), so they suit the movement skills.
//
// Only following counts: a leg makes progress or is stuck while the Pilot
// follows it. Afterwards the leg continues from wherever the player is; away
// from it, by the way back (the Pilot's DistanceField) to where rejoining it
// costs the least, or it is planned again when there is none. A leg that
// makes no progress wiggles free (walks towards points all around), is
// planned again, and after a few tries its stop is skipped.
class Explorer {
   public:
    Explorer() = default;
    ~Explorer();
    Explorer(const Explorer&) = delete;
    Explorer& operator=(const Explorer&) = delete;

    // Area change: forget the area, coverage included.
    void reset();
    // Explore, from where the player stands (going to a destination ends).
    void start();
    // Go to `at` instead (again while running there).
    void go_to(GridPoint at);
    void stop();
    [[nodiscard]] bool running() const { return running_; }
    // Every tick: coverage within `radius` of the player, and planning while
    // running. `model` prices the next leg planned; `objectives` are the ones
    // wanted now.
    void update(int radius, const ActivitySnapshot& activity, const MoveModel& model,
                std::vector<Objective> objectives,
                std::chrono::steady_clock::time_point now);

    // Following the route from `pos`: the furthest leg point within `cap` on
    // a straight open line, or the way back to the leg by `around` (walking from
    // `pos`); nothing while planning a leg, or when explored. `carried` while
    // a movement skill moves the player, which is never stuck.
    std::optional<GridPoint> follow(GridPoint pos, int cap, bool carried,
                                    const DistanceField& around,
                                    std::chrono::steady_clock::time_point now);

    // The Pilot does something else this tick (opening a door): standing
    // still is not being stuck.
    void hold() { stuck_since_ = {}; }

    // The player walks on their own while the Pilot only watches: progress
    // along the leg as they go, a new leg from wherever they have gone. Never
    // stuck, never a detour.
    void watch(GridPoint pos);

    // The rest of the leg from the player's place on it, as far as `reach`
    // cells of walking. Empty when there is no leg.
    [[nodiscard]] std::vector<GridPoint> ahead(float reach) const;

    // The objective the current stop is for, while it is still wanted:
    // following the route now means going to it and doing it.
    [[nodiscard]] std::optional<Objective> objective_step() const;

    // The walk grid's floor, for goals off the route. Null before the first
    // plan.
    [[nodiscard]] const std::shared_ptr<const NavGrid>& nav() const { return nav_; }

    [[nodiscard]] ExploreSnapshot snapshot() const;

   private:
    // The leg point nearest `pos` a little way ahead, and its squared distance.
    [[nodiscard]] std::pair<std::size_t, long long> nearest_on_leg(GridPoint pos) const;
    struct JobResult {
        std::shared_ptr<const NavGrid> nav;
        std::optional<Tour> tour;
        std::vector<GridPoint> path;
        // The objectives the tour was planned with.
        std::vector<Objective> objectives;
    };

    void begin(std::optional<GridPoint> destination);
    void track_walk(const std::shared_ptr<const WalkMap>& walk);
    // Tour from `from` when `goal` is empty, else one leg to `goal`.
    void launch(GridPoint from, std::optional<GridPoint> goal);
    void cancel_job();
    void take_job();
    void plan(GridPoint pos, std::chrono::steady_clock::time_point now);
    [[nodiscard]] bool stop_done(const TourStop& stop) const;
    // The wanted objectives that have had no stop yet, into the tour.
    void insert_objectives(GridPoint pos);
    void drop_path();
    // The tour is to be planned again, for `reason`.
    void want_tour(const char* reason);
    // Where to walk to get back onto the leg, by `around`.
    [[nodiscard]] std::optional<GridPoint> rejoin(GridPoint pos, int cap,
                                                  const DistanceField& around) const;
    // Count a stuck and start wiggling; the stop is skipped after a few.
    void on_stuck(GridPoint pos, std::chrono::steady_clock::time_point now);
    // Aim for walking this way and that, then the leg is planned again.
    std::optional<GridPoint> wiggle(GridPoint pos,
                                    std::chrono::steady_clock::time_point now);
    // Leave the current stop for good with `state` and go on to the next.
    void leave_stop(StopState state);

    bool running_ = false;
    bool done_ = false;
    std::optional<GridPoint> destination_;
    std::string note_;
    // Last note written to the debug log, which gets each change.
    std::string logged_note_;
    int radius_ = 0;
    MoveModel model_;

    std::shared_ptr<const WalkMap> walk_;
    std::shared_ptr<const NavGrid> nav_;
    Coverage coverage_;
    std::vector<std::uint8_t> skipped_;
    std::optional<Tour> tour_;
    std::size_t stop_ = 0;
    std::vector<Objective> objectives_;
    // Every objective that was given a stop (or was planned with and could
    // not be walked to), this tour.
    std::vector<Objective> planned_;
    std::vector<StopState> stop_state_;
    int tour_id_ = 0;
    // Why the tour is being planned, and why it was.
    std::string replan_reason_;
    std::string tour_reason_;
    // Why the tour is to be planned again (empty when not), when it last was,
    // and when the route was last followed.
    std::string tour_wanted_;
    std::chrono::steady_clock::time_point tour_at_{};
    std::chrono::steady_clock::time_point followed_at_{};

    // Current leg, location cells, and the index of the point we are nearest.
    std::vector<GridPoint> path_;
    std::size_t path_i_ = 0;

    GridPoint stuck_pos_{};
    std::chrono::steady_clock::time_point stuck_since_{};
    int stuck_count_ = 0;
    // Wiggling after a stuck, until wiggle_until_ (unset when not).
    std::chrono::steady_clock::time_point wiggle_from_{};
    std::chrono::steady_clock::time_point wiggle_until_{};
    float wiggle_base_ = 0.0f;

    std::future<JobResult> job_;
    std::shared_ptr<Cancel> job_cancel_;
    bool job_tour_ = false;
};

}  // namespace poe::sim
