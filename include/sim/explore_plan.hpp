#pragma once

#include <cstdint>
#include <vector>

namespace poe::sim {

// Location cells. The server stream distance varies by POI; 175 is the
// working radius for what counts as covered.
inline constexpr int kExploreCoarse = 8;
inline constexpr int kPoiDistance = 175;
inline constexpr int kPoiDistanceMin = 32;
inline constexpr int kPoiDistanceMax = 480;
inline constexpr int kExploreClickCap = 96;
inline constexpr int kExploreArrive = 14;

struct GridPoint {
    std::int32_t x = 0;
    std::int32_t y = 0;
};

// Fine-grid predicate. Out-of-range cells are closed.
using CellOpenFn = bool (*)(const void* ctx, int x, int y);

// True when the straight segment from the center of (x0, y0) to the center
// of (x1, y1) touches only open cells. The starting cell itself is not
// required to be open. A corner graze counts as a hit.
bool line_walkable(int x0, int y0, int x1, int y1, CellOpenFn open, const void* ctx);

// Furthest point along `path` from `cursor` that is still a straight walk
// from `from` and within `cap` cells. The walk stops where the route comes
// back onto ground it already covered, so a later retrace is not the click.
// A bend into new ground stays on the click. `cursor` advances only along
// the route already reached. Never returns a point whose segment crosses a
// closed cell.
bool choose_click(const std::vector<GridPoint>& path, GridPoint from, int cap,
                  CellOpenFn open, const void* ctx, GridPoint* click, int* index,
                  int* cursor = nullptr);

// Walk grid plus a route that covers the reachable floor.
// The route is a chain of open fine cells, so each step is a straight walk.
// Each visit stamps a coverage disk. The route keeps going to the nearest
// floor the disks have not reached, until every reachable cell is covered.
// Coverage is a disk of `set_coverage` cells around where the player has stood.
class ExploreMap {
   public:
    void clear();
    void set_coverage(int cells);
    void set_map(int width, int height, CellOpenFn open, const void* ctx);
    // Starts a search for a route that covers the reachable floor.
    void begin(const std::uint8_t* covered, int start_x, int start_y, CellOpenFn open,
               const void* ctx);
    // Continues that search. One call expands at most `budget` coarse cells,
    // so a large area does not stall the game tick.
    void step(int budget, CellOpenFn open, const void* ctx);

    [[nodiscard]] bool searching() const { return phase_ == Phase::Search; }
    [[nodiscard]] bool ready() const { return phase_ == Phase::Ready; }
    [[nodiscard]] bool nothing_left() const { return phase_ == Phase::Clear; }
    [[nodiscard]] bool no_route() const { return phase_ == Phase::NoRoute; }
    [[nodiscard]] int width_c() const { return width_c_; }
    [[nodiscard]] int height_c() const { return height_c_; }
    [[nodiscard]] int cell_count() const { return width_c_ * height_c_; }
    [[nodiscard]] const std::vector<GridPoint>& path() const { return path_; }
    [[nodiscard]] const std::vector<std::uint8_t>& walkable() const { return walkable_; }
    // Coarse index of the cell the current route is walking to. -1 if none.
    [[nodiscard]] int goal() const { return goal_; }

    void mark_covered(int px, int py, std::uint8_t* covered) const;

   private:
    enum class Phase { Idle, Search, Ready, Clear, NoRoute };

    struct Came {
        std::int32_t parent = -1;
        std::uint8_t entry_lx = 0;
        std::uint8_t entry_ly = 0;
        std::uint8_t from_lx = 0;
        std::uint8_t from_ly = 0;
    };

    // Walks one leg onto `target` and stamps coverage along it.
    // False leaves the search in NoRoute.
    bool extend_leg(int target, CellOpenFn open, const void* ctx);
    void finish_route(CellOpenFn open, const void* ctx);

    Phase phase_ = Phase::Idle;
    int coverage_ = kPoiDistance;
    int width_c_ = 0;
    int height_c_ = 0;
    int goal_ = -1;
    bool leg_ = false;
    int gen_ = 0;
    std::size_t queue_head_ = 0;
    int cur_cell_ = -1;
    int last_goal_ = -1;
    GridPoint cur_{};
    std::vector<std::uint8_t> walkable_;
    // Open fine cells in each coarse block, bit (ly * 8 + lx).
    std::vector<std::uint64_t> open_;
    std::vector<std::uint8_t> planned_;
    std::vector<Came> came_;
    std::vector<int> generation_;
    std::vector<int> queue_;
    std::vector<GridPoint> fine_;
    std::vector<GridPoint> path_;
};

}  // namespace poe::sim
