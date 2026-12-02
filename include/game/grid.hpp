#pragma once

#include <cmath>
#include <cstdint>

namespace poe {

// Location cells: the walk grid, and every entity's Location grid x/y. A
// terrain tile is 23 cells square. Distances everywhere (ranges, radii) are
// in these cells.
struct GridPoint {
    std::int32_t x = 0;
    std::int32_t y = 0;

    friend bool operator==(GridPoint, GridPoint) = default;
};

inline constexpr int kCellsPerTile = 23;

// World units per location cell (a tile is 250).
inline constexpr float kCellWorld = 250.0f / kCellsPerTile;

// World coordinate of a cell's centre.
[[nodiscard]] inline float cell_world(std::int32_t cell) {
    return (static_cast<float>(cell) + 0.5f) * kCellWorld;
}

[[nodiscard]] inline long long dist_sq(GridPoint a, GridPoint b) {
    const long long dx = static_cast<long long>(a.x) - b.x;
    const long long dy = static_cast<long long>(a.y) - b.y;
    return dx * dx + dy * dy;
}

[[nodiscard]] inline float dist(GridPoint a, GridPoint b) {
    return static_cast<float>(std::sqrt(static_cast<double>(dist_sq(a, b))));
}

// The larger of |dx| and |dy|: `b` is within the square of half side r about
// `a` when this is at most r.
[[nodiscard]] inline int square_dist(GridPoint a, GridPoint b) {
    const int dx = a.x > b.x ? a.x - b.x : b.x - a.x;
    const int dy = a.y > b.y ? a.y - b.y : b.y - a.y;
    return dx > dy ? dx : dy;
}

}  // namespace poe
