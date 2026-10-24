#pragma once

#include <atomic>
#include <cstdint>
#include <optional>
#include <vector>

// Exploration planning. Pure functions over the walk grid; no game reads, so
// it runs on a worker thread and in explore-plan-test.
//
// Three resolutions, all row-major:
//   location cells  the walk grid (Location grid x/y), 23 per tile
//   nav cells       kNavBlock location cells square, used for paths
//   cover cells     kCoverBlock location cells square, used for coverage

namespace poe::sim {

inline constexpr int kNavBlock = 4;
inline constexpr int kCoverBlock = 32;

// Location cells around the player that count as explored.
inline constexpr int kExploreRadius = 175;
inline constexpr int kExploreRadiusMin = 48;
inline constexpr int kExploreRadiusMax = 400;

struct GridPoint {
    std::int32_t x = 0;
    std::int32_t y = 0;

    friend bool operator==(GridPoint, GridPoint) = default;
};

using Cancel = std::atomic<bool>;
using FineOpenFn = bool (*)(const void* ctx, int x, int y);

[[nodiscard]] inline GridPoint nav_from_fine(GridPoint fine) {
    return {fine.x / kNavBlock, fine.y / kNavBlock};
}

// Centre of a nav cell, in location cells.
[[nodiscard]] inline GridPoint fine_from_nav(GridPoint nav) {
    return {nav.x * kNavBlock + kNavBlock / 2,
            nav.y * kNavBlock + kNavBlock / 2};
}

// A nav cell is open only when every location cell in it is walkable, so a
// step between adjacent open cells never crosses a wall. Narrow gaps close;
// the player would scrape through those anyway.
class NavGrid {
   public:
    // Empty when cancelled.
    static NavGrid build(int fine_w, int fine_h, FineOpenFn open,
                         const void* ctx, const Cancel* cancel = nullptr);

    [[nodiscard]] int width() const { return w_; }
    [[nodiscard]] int height() const { return h_; }
    [[nodiscard]] bool empty() const { return w_ == 0; }
    [[nodiscard]] int index(GridPoint p) const { return p.y * w_ + p.x; }
    [[nodiscard]] GridPoint point(int index) const {
        return {index % w_, index / w_};
    }
    [[nodiscard]] bool inside(GridPoint p) const {
        return p.x >= 0 && p.y >= 0 && p.x < w_ && p.y < h_;
    }
    [[nodiscard]] bool open(GridPoint p) const {
        return inside(p) && cells_[static_cast<std::size_t>(index(p))] != 0;
    }
    // Nav cells to the nearest closed cell (Chebyshev), 0 when closed, capped
    // at kClearCap.
    [[nodiscard]] int clearance(GridPoint p) const {
        return inside(p) ? cells_[static_cast<std::size_t>(index(p))] : 0;
    }
    // One 8-connected step. A diagonal needs both side cells open.
    [[nodiscard]] bool can_step(GridPoint from, int dx, int dy) const;
    // The segment between cell centres touches only open cells. `from` itself
    // may be closed (standing against a wall). A corner graze needs both
    // cells beside it open.
    [[nodiscard]] bool line_open(GridPoint from, GridPoint to) const;
    // Closest open cell within `max_r` rings, or empty.
    [[nodiscard]] std::optional<GridPoint> nearest_open(GridPoint p,
                                                        int max_r) const;

    static constexpr int kClearCap = 3;

   private:
    int w_ = 0;
    int h_ = 0;
    std::vector<std::uint8_t> cells_;
};

// 8-connected A* between nav cells. Steps next to a wall cost more, so the
// path keeps off walls where there is room. Both ends snap to the nearest
// open cell. Empty when unreachable or cancelled.
std::vector<GridPoint> find_path(const NavGrid& nav, GridPoint from,
                                 GridPoint to, const Cancel* cancel = nullptr);

// Cover cells the player has been within the radius of, for one area.
// A cell counts when its centre is inside the radius.
class Coverage {
   public:
    void reset(int fine_w, int fine_h);
    void stamp(GridPoint fine, int radius);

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

// A place to stand, and the cover cells it was chosen to see.
struct TourStop {
    GridPoint nav{};
    std::vector<int> targets;
};

struct Tour {
    std::vector<TourStop> stops;
    // Per cover cell: some floor in it is reachable from the start.
    std::vector<std::uint8_t> reachable;
};

// Stops that together see every reachable cover cell not yet covered, in a
// short walking order from `start`. The stops are a greedy set cover; the
// order is nearest-neighbour improved by 2-opt and Or-opt over walking
// distances. Empty when there is no open floor near `start` or when
// cancelled.
std::optional<Tour> plan_tour(const NavGrid& nav, const Coverage& coverage,
                              GridPoint start, int radius,
                              const Cancel* cancel = nullptr);

// Open-path ordering of `dist` (n x n, row-major, symmetric) starting at
// node 0. Exposed for the test.
std::vector<int> order_open_path(const std::vector<int>& dist, int n,
                                 const Cancel* cancel = nullptr);

}  // namespace poe::sim
