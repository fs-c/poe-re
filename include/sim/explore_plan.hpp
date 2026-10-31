#pragma once

#include "game/grid.hpp"
#include "sim/movement.hpp"

#include <atomic>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

// Exploration planning. Pure functions over the walk grid; no game reads, so
// it runs on a worker thread and in explore-plan-test.
//
// Points are location cells (the walk grid, Location grid x/y, 23 per tile).
// Two coarser grids, both row-major:
//   blocks       kNavBlock location cells square; nodes of the path graph
//   cover cells  kCoverBlock location cells square, used for coverage

namespace poe::sim {

inline constexpr int kNavBlock = 4;
inline constexpr int kCoverBlock = 32;
// A node lies in one cover cell.
static_assert(kCoverBlock % kNavBlock == 0);

using Cancel = std::atomic<bool>;
using FineOpenFn = bool (*)(const void* ctx, int x, int y);

// The walk grid as a graph for paths. A node is one 4-connected piece of
// floor inside a block; two nodes link when a location-cell step joins them
// (8-connected, a diagonal needing both side cells open).
// Nodes are connected exactly when their floor is: no gap closes however
// narrow, and no wall opens however thin.
class NavGrid {
   public:
    // Empty when cancelled.
    static NavGrid build(int fine_w, int fine_h, FineOpenFn open,
                         const void* ctx, const Cancel* cancel = nullptr);

    [[nodiscard]] int width() const { return w_; }
    [[nodiscard]] int height() const { return h_; }
    [[nodiscard]] bool empty() const { return w_ == 0; }
    [[nodiscard]] bool open(GridPoint p) const { return label(p) != 0; }
    // The segment between cell centres touches only open cells. `from` itself
    // may be closed (standing against a wall). A corner graze needs both
    // cells beside it open.
    [[nodiscard]] bool line_open(GridPoint from, GridPoint to) const;
    // Closest open cell within `max_r` rings, or empty.
    [[nodiscard]] std::optional<GridPoint> nearest_open(GridPoint p,
                                                        int max_r) const;
    // Blocks from p's block to the nearest block that is not all floor
    // (Chebyshev), capped at kClearCap; 0 when p's block is not all floor.
    [[nodiscard]] int clearance(GridPoint p) const;

    [[nodiscard]] int nodes() const { return static_cast<int>(spot_.size()); }
    // The node holding open cell p, or -1.
    [[nodiscard]] int node_at(GridPoint p) const;
    // The node's cell nearest its block's centre.
    [[nodiscard]] GridPoint node_point(int node) const;
    // Nodes one step from `node`, into `out`; returns how many.
    static constexpr int kMaxLinks = 12;
    int links(int node, int* out) const;

    static constexpr int kClearCap = 3;

   private:
    // Cell label in its block, 0 when closed.
    [[nodiscard]] int label(GridPoint p) const;
    [[nodiscard]] GridPoint block_of(int node) const;

    int w_ = 0;
    int h_ = 0;
    int bw_ = 0;
    int bh_ = 0;
    // Per block: 4-bit label per cell, row-major from the low bits; the
    // first node, labels counting from 1; clearance.
    std::vector<std::uint64_t> labels_;
    std::vector<std::uint32_t> first_;
    std::vector<std::uint8_t> clear_;
    // Per node: its block, and its cell there (fy * kNavBlock + fx).
    std::vector<std::uint32_t> block_;
    std::vector<std::uint8_t> spot_;
};

// A* between nodes, as each node's point, location cells. Steps next to a
// wall cost more, so the path keeps off walls where there is room. Both ends
// snap to the nearest open cell. Empty when unreachable or cancelled, or with
// `max_len` (cells, 0 for none) when no path is that short: the search then
// stays near the ends.
std::vector<GridPoint> find_path(const NavGrid& nav, GridPoint from,
                                 GridPoint to, const Cancel* cancel = nullptr,
                                 float max_len = 0.0f);

// `path` (find_path) as straight open stretches: of its points, the corners
// that make it quickest to move along under `model`, each stretch filled back
// in with points kStretchStep apart. find_path minimizes distance; this prices
// what the character can do, so with a travel skill it takes fewer, longer
// stretches. A stretch close to walls costs more. Empty when cancelled.
inline constexpr int kStretchStep = 8;
std::vector<GridPoint> straighten(const NavGrid& nav,
                                  const std::vector<GridPoint>& path,
                                  const MoveModel& model,
                                  const Cancel* cancel = nullptr);

// Walking distance from one place to everywhere within `max_len` location
// cells of walking, by the node graph (path length, no wall cost), with the
// way there. Points snap to open floor as find_path's ends do. Every goal off
// the route is priced and walked to with one of these.
class DistanceField {
   public:
    // From `from`, reusing the storage of the last build. Empty when `nav` is
    // null or there is no floor near `from`.
    void build(std::shared_ptr<const NavGrid> nav, GridPoint from, float max_len);
    void clear() { build(nullptr, {}, 0.0f); }

    [[nodiscard]] bool empty() const { return !built_; }
    [[nodiscard]] GridPoint origin() const { return origin_; }
    [[nodiscard]] const NavGrid* nav() const { return nav_.get(); }
    // Location cells of walking to `p`; nothing when it is not within reach.
    [[nodiscard]] std::optional<float> to(GridPoint p) const;
    // Node points from the origin to `p`; empty when it is not within reach.
    [[nodiscard]] std::vector<GridPoint> path(GridPoint p) const;

   private:
    // The reached node by `p`, or -1.
    [[nodiscard]] int node(GridPoint p) const;

    std::shared_ptr<const NavGrid> nav_;
    GridPoint origin_{};
    bool built_ = false;
    // Per node, tenths of a cell (kFar when not reached), and where from. The
    // nodes reached, the origin's first.
    std::vector<int> dist_;
    std::vector<int> parent_;
    std::vector<int> reached_;
    std::vector<std::vector<int>> buckets_;
};

// Cover cells the player has been within the radius of, for one area.
// A cell counts when its centre is inside the radius.
class Coverage {
   public:
    void reset(int fine_w, int fine_h);
    void stamp(GridPoint fine, int radius);
    // Counts `cell` as seen (a cell given up, so a new tour leaves it out).
    void mark(int cell);

    [[nodiscard]] int width() const { return w_; }
    [[nodiscard]] int height() const { return h_; }
    [[nodiscard]] int size() const { return w_ * h_; }
    [[nodiscard]] bool covered(int cell) const { return cells_[cell] != 0; }
    [[nodiscard]] int cell_of(GridPoint fine) const {
        return (fine.y / kCoverBlock) * w_ + fine.x / kCoverBlock;
    }
    [[nodiscard]] static GridPoint centre(int cx, int cy) {
        return {cx * kCoverBlock + kCoverBlock / 2,
                cy * kCoverBlock + kCoverBlock / 2};
    }

   private:
    int w_ = 0;
    int h_ = 0;
    std::vector<std::uint8_t> cells_;
};

// A place the tour goes to for its own sake (a chest to open), when that is
// worth the walking: `worth` seconds of exploring. Ids are only unique within
// an area, so `at` is part of who it is.
struct Objective {
    std::int32_t id = 0;
    GridPoint at{};
    float worth = 0.0f;

    friend bool operator==(const Objective& a, const Objective& b) {
        return a.id == b.id && a.at == b.at;
    }
};

// A place to stand (a node's point), and the cover cells it was chosen to
// see; or the floor by an objective (id not 0), which sees nothing; or, with
// neither, the end of a trip (plan_tour's `end`).
struct TourStop {
    GridPoint at{};
    std::vector<int> targets;
    Objective objective;
};

struct Tour {
    std::vector<TourStop> stops;
    // Per stop: the straightened walk to it from the stop before (the first
    // from the start), as a leg between them would be planned.
    std::vector<std::vector<GridPoint>> legs;
    // Per cover cell: some floor in it is reachable from the start.
    std::vector<std::uint8_t> reachable;
};

// Stops that together see every reachable cover cell not yet covered, and one
// by each reachable objective worth its stop, in a quick walking order from
// `start`. The cover stops are a greedy set cover; the order is
// nearest-neighbour improved by 2-opt and Or-opt over the time to move between
// stops under `model`. Then the objective whose stop adds the most time over
// its worth is left out, again until each left pays for itself. Empty when
// there is no open floor near `start` or when cancelled.
//
// With an `end`, a trip there instead: no cover stops, the objectives worth
// their stop on the way, and last a stop at the floor by `end` (no targets,
// no objective). No stops when there is no way there.
std::optional<Tour> plan_tour(const NavGrid& nav, const Coverage& coverage,
                              GridPoint start, int radius,
                              const MoveModel& model,
                              const std::vector<Objective>& objectives,
                              std::optional<GridPoint> end = std::nullopt,
                              const Cancel* cancel = nullptr);

// Where in `stops` from index `from` on (`pos` before it) an objective at `at`
// adds the least straight-line walking: the index to insert it at, and the
// location cells it adds. Not after the last stop unless `past_last`.
struct Insertion {
    std::size_t index = 0;
    float cells = 0.0f;
};
Insertion cheapest_insertion(const std::vector<TourStop>& stops, std::size_t from,
                             GridPoint pos, GridPoint at, bool past_last = true);

// Open-path ordering of `dist` (n x n, row-major, symmetric) starting at
// node 0. Exposed for the test.
std::vector<int> order_open_path(const std::vector<int>& dist, int n,
                                 const Cancel* cancel = nullptr);

}  // namespace poe::sim
