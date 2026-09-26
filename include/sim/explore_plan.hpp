#pragma once

#include <cstdint>
#include <queue>
#include <vector>

namespace poe::sim {

// Location cells. The server stream distance varies by POI; 175 is the
// working radius for what counts as covered.
inline constexpr int kExploreCoarse = 8;
inline constexpr int kPoiDistance = 175;
inline constexpr int kPoiDistanceMin = 32;
inline constexpr int kPoiDistanceMax = 480;
// Coarse block used when picking where to stand. Stops themselves are spaced
// by the coverage disk, not by this block.
inline constexpr int kExploreStamp = 64;
inline constexpr int kExploreClickCap = 96;
inline constexpr int kExploreArrive = 14;

struct GridPoint {
    std::int32_t x = 0;
    std::int32_t y = 0;
};

// Fine-grid predicate. Out-of-range cells are closed.
using CellOpenFn = bool (*)(const void* ctx, int x, int y);

struct PlanViewpoint {
    int cell = -1;
    GridPoint at{};
    // Index on the tour polyline. Negative until the tour visits this cell.
    int path_index = -1;
};

// True when every cell the segment crosses, expanded by `clearance`, is open.
bool line_walkable(int x0, int y0, int x1, int y1, int clearance,
                   CellOpenFn open, const void* ctx);

// Click the furthest tour vertex that is still a straight walk from `from`
// and that stays on the current straight stretch. A right-angle bend is not
// cut: the click stops at the corner until the character reaches it.
// `progress` advances only while the polyline gets closer, so a later visit
// to the same junction does not skip the branch in between.
bool choose_click(const std::vector<GridPoint>& path, int cursor, GridPoint from,
                  int cap, CellOpenFn open, const void* ctx, GridPoint* click,
                  int* progress);

// Coverage tour over the walk grid. One search is spread across step() calls.
// At each junction the shorter side branches are walked first; the tour does
// not return from the longest branch.
class TourSearch {
   public:
    void clear();
    void set_coverage(int cells);
    void set_map(int width, int height, CellOpenFn open, const void* ctx);
    // `covered` and `blocked` are coarse masks, size cell_count(), or null.
    void begin(const std::uint8_t* covered, const std::uint8_t* blocked,
               int start_x, int start_y);
    // Returns true once the tour is ready, the map is already covered, or
    // there is no route.
    bool step(int budget);

    [[nodiscard]] bool searching() const { return phase_ == Phase::Search; }
    [[nodiscard]] bool ready() const { return phase_ == Phase::Ready; }
    [[nodiscard]] bool nothing_left() const { return phase_ == Phase::Clear; }
    [[nodiscard]] bool no_route() const { return phase_ == Phase::NoRoute; }
    [[nodiscard]] int width_c() const { return width_c_; }
    [[nodiscard]] int height_c() const { return height_c_; }
    [[nodiscard]] int cell_count() const { return width_c_ * height_c_; }
    [[nodiscard]] const std::vector<GridPoint>& path() const { return path_; }
    [[nodiscard]] const std::vector<std::uint8_t>& walkable() const {
        return walkable_;
    }
    [[nodiscard]] const std::vector<PlanViewpoint>& viewpoints() const {
        return viewpoints_;
    }

    void mark_covered(int px, int py, std::uint8_t* covered) const;
    [[nodiscard]] bool disk_covered(const PlanViewpoint& vp,
                                    const std::uint8_t* covered,
                                    const std::uint8_t* blocked) const;
    [[nodiscard]] bool missed_behind(int cursor, int px, int py,
                                     const std::uint8_t* covered,
                                     const std::uint8_t* blocked) const;
    [[nodiscard]] bool reachable_done(const std::uint8_t* covered,
                                      const std::uint8_t* blocked) const;

   private:
    enum class Phase { Idle, Search, Ready, Clear, NoRoute };

    struct Edge {
        int to = 0;
        int cost = 0;
        std::vector<int> cells;
    };
    struct Item {
        int g = 0;
        int idx = 0;
    };
    struct ItemOrder {
        bool operator()(const Item& a, const Item& b) const {
            if (a.g != b.g) {
                return a.g > b.g;
            }
            return a.idx > b.idx;
        }
    };

    void build_clearance();
    void build_viewpoints(const std::uint8_t* covered);
    void connect_city(int city, int from_city, int cost, std::vector<int> cells);
    void relax(int idx);
    int measure(int city);
    void note_cell(int cell);
    void append_cells(const std::vector<int>& cells, bool reverse);
    void walk(int city, bool must_return);
    void build_tour();

    Phase phase_ = Phase::Idle;
    int coverage_ = kPoiDistance;
    int width_c_ = 0;
    int height_c_ = 0;
    std::vector<std::uint8_t> walkable_;
    std::vector<std::uint8_t> clearance_;
    std::vector<GridPoint> fine_;
    std::vector<std::uint8_t> blocked_;
    std::vector<PlanViewpoint> viewpoints_;
    std::vector<int> vp_at_;
    std::vector<int> city_cell_;
    std::vector<int> city_of_;
    std::vector<std::vector<Edge>> children_;
    std::vector<int> sub_;
    std::vector<int> g_;
    std::vector<int> parent_;
    std::vector<int> tree_src_;
    std::vector<std::uint8_t> city_in_;
    int connected_ = 0;
    std::priority_queue<Item, std::vector<Item>, ItemOrder> open_;
    std::vector<GridPoint> path_;
};

}  // namespace poe::sim
