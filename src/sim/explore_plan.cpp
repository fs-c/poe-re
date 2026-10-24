#include "sim/explore_plan.hpp"

#include <algorithm>
#include <cstdint>
#include <cstdlib>
#include <utility>
#include <vector>

namespace poe::sim {
namespace {

static_assert(kExploreCoarse == 8, "coarse cell mask is 8x8");

constexpr int kSnap = 48;
constexpr int kDx[4] = {1, -1, 0, 0};
constexpr int kDy[4] = {0, 0, 1, -1};

int dist_sq(int ax, int ay, int bx, int by) {
    const long long dx = static_cast<long long>(ax) - bx;
    const long long dy = static_cast<long long>(ay) - by;
    const long long d = dx * dx + dy * dy;
    if (d > 0x7fffffffLL) {
        return 0x7fffffff;
    }
    return static_cast<int>(d);
}

int coarse_floor(int v) {
    if (v >= 0) {
        return v / kExploreCoarse;
    }
    return -((-v + kExploreCoarse - 1) / kExploreCoarse);
}

int cell_center(int c) {
    return c * kExploreCoarse + kExploreCoarse / 2;
}

template <typename Fn>
void for_disk(int width_c, int height_c, int px, int py, int coverage, Fn&& fn) {
    if (width_c <= 0 || height_c <= 0) {
        return;
    }
    const int rad = coverage / kExploreCoarse + 2;
    const int pcx = coarse_floor(px);
    const int pcy = coarse_floor(py);
    const int limit = coverage * coverage;
    for (int dy = -rad; dy <= rad; ++dy) {
        const int cy = pcy + dy;
        if (cy < 0 || cy >= height_c) {
            continue;
        }
        for (int dx = -rad; dx <= rad; ++dx) {
            const int cx = pcx + dx;
            if (cx < 0 || cx >= width_c) {
                continue;
            }
            if (dist_sq(px, py, cell_center(cx), cell_center(cy)) > limit) {
                continue;
            }
            fn(cy * width_c + cx);
        }
    }
}

// Visits every cell the center-to-center segment enters after the start.
// Corner touches visit both side cells and reject the segment when either is
// closed. `fn` sees only the cells the line steps into; returning false stops
// on a still-clear prefix (used to clamp a click).
template <typename Fn>
bool for_each_entered(int x0, int y0, int x1, int y1, CellOpenFn open, const void* ctx,
                      Fn&& fn) {
    if (open == nullptr) {
        return false;
    }
    if (x0 == x1 && y0 == y1) {
        return true;
    }
    const int dx = std::abs(x1 - x0);
    const int dy = std::abs(y1 - y0);
    const int sx = x0 < x1 ? 1 : -1;
    const int sy = y0 < y1 ? 1 : -1;
    int x = x0;
    int y = y0;
    // Time scaled by 2*dx*dy. The first grid line is half a cell from the center.
    long long t_max_x = dy;
    long long t_max_y = dx;
    const long long t_delta_x = 2LL * dy;
    const long long t_delta_y = 2LL * dx;
    const int limit = dx + dy + 2;
    for (int n = 0; n < limit; ++n) {
        if (x == x1 && y == y1) {
            return true;
        }
        if (dy == 0 || (dx != 0 && t_max_x < t_max_y)) {
            t_max_x += t_delta_x;
            x += sx;
        } else if (dx == 0 || t_max_y < t_max_x) {
            t_max_y += t_delta_y;
            y += sy;
        } else {
            if (!open(ctx, x + sx, y) || !open(ctx, x, y + sy)) {
                return false;
            }
            t_max_x += t_delta_x;
            t_max_y += t_delta_y;
            x += sx;
            y += sy;
        }
        if (!open(ctx, x, y) || !fn(x, y)) {
            return false;
        }
    }
    return false;
}

bool clamp_line(int x0, int y0, int x1, int y1, int cap, CellOpenFn open, const void* ctx,
                GridPoint* out) {
    const int cap_sq = cap > 0 ? cap * cap : 0;
    GridPoint best{};
    bool any = false;
    for_each_entered(x0, y0, x1, y1, open, ctx, [&](int x, int y) {
        if (dist_sq(x0, y0, x, y) > cap_sq) {
            return false;
        }
        best = GridPoint{x, y};
        any = true;
        return true;
    });
    if (!any || !line_walkable(x0, y0, best.x, best.y, open, ctx)) {
        return false;
    }
    *out = best;
    return true;
}

std::vector<GridPoint> compress(const std::vector<GridPoint>& fine, CellOpenFn open,
                                const void* ctx) {
    std::vector<GridPoint> out;
    if (fine.empty() || open == nullptr) {
        return out;
    }
    const int cap_sq = kExploreClickCap * kExploreClickCap;
    out.push_back(fine.front());
    int i = 0;
    const int n = static_cast<int>(fine.size());
    while (i + 1 < n) {
        int best = -1;
        for (int k = i + 1; k < n; ++k) {
            const auto& point = fine[static_cast<std::size_t>(k)];
            if (dist_sq(fine[static_cast<std::size_t>(i)].x, fine[static_cast<std::size_t>(i)].y,
                        point.x, point.y) > cap_sq) {
                break;
            }
            if (!line_walkable(fine[static_cast<std::size_t>(i)].x,
                               fine[static_cast<std::size_t>(i)].y, point.x, point.y, open,
                               ctx)) {
                break;
            }
            best = k;
        }
        if (best < 0) {
            break;
        }
        out.push_back(fine[static_cast<std::size_t>(best)]);
        i = best;
    }
    return out;
}

bool bit64(std::uint64_t mask, int lx, int ly) {
    if (lx < 0 || ly < 0 || lx >= kExploreCoarse || ly >= kExploreCoarse) {
        return false;
    }
    return (mask & (1ull << (ly * kExploreCoarse + lx))) != 0;
}

bool reaches64(std::uint64_t mask, int sx, int sy, int tx, int ty) {
    if (!bit64(mask, sx, sy) || !bit64(mask, tx, ty)) {
        return false;
    }
    if (sx == tx && sy == ty) {
        return true;
    }
    int seen[kExploreCoarse * kExploreCoarse] = {};
    int queue[kExploreCoarse * kExploreCoarse];
    int head = 0;
    int tail = 0;
    const int start_i = sy * kExploreCoarse + sx;
    const int goal_i = ty * kExploreCoarse + tx;
    seen[start_i] = 1;
    queue[tail++] = start_i;
    while (head < tail) {
        const int cur = queue[head++];
        if (cur == goal_i) {
            return true;
        }
        const int lx = cur % kExploreCoarse;
        const int ly = cur / kExploreCoarse;
        for (int d = 0; d < 4; ++d) {
            const int nx = lx + kDx[d];
            const int ny = ly + kDy[d];
            if (!bit64(mask, nx, ny)) {
                continue;
            }
            const int ni = ny * kExploreCoarse + nx;
            if (seen[ni] != 0) {
                continue;
            }
            seen[ni] = 1;
            queue[tail++] = ni;
        }
    }
    return false;
}

int popcount64(std::uint64_t mask) {
    int n = 0;
    while (mask != 0) {
        mask &= mask - 1;
        ++n;
    }
    return n;
}

// Open cell nearest the middle of the open area in this coarse cell.
GridPoint open_rep(int cx, int cy, std::uint64_t mask) {
    int sx = 0;
    int sy = 0;
    int count = 0;
    for (int ly = 0; ly < kExploreCoarse; ++ly) {
        for (int lx = 0; lx < kExploreCoarse; ++lx) {
            if (!bit64(mask, lx, ly)) {
                continue;
            }
            sx += lx;
            sy += ly;
            ++count;
        }
    }
    if (count <= 0) {
        return GridPoint{cell_center(cx), cell_center(cy)};
    }
    const int tx = sx / count;
    const int ty = sy / count;
    int bx = tx;
    int by = ty;
    int best = 0x7fffffff;
    for (int ly = 0; ly < kExploreCoarse; ++ly) {
        for (int lx = 0; lx < kExploreCoarse; ++lx) {
            if (!bit64(mask, lx, ly)) {
                continue;
            }
            const int d = dist_sq(lx, ly, tx, ty);
            if (d < best) {
                best = d;
                bx = lx;
                by = ly;
            }
        }
    }
    return GridPoint{cx * kExploreCoarse + bx, cy * kExploreCoarse + by};
}

// Cells of `mask` reachable from the local entry (sx, sy).
void flood64(std::uint64_t mask, int sx, int sy, int* seen) {
    std::fill(seen, seen + kExploreCoarse * kExploreCoarse, 0);
    if (!bit64(mask, sx, sy)) {
        return;
    }
    int queue[kExploreCoarse * kExploreCoarse];
    int head = 0;
    int tail = 0;
    const int start_i = sy * kExploreCoarse + sx;
    seen[start_i] = 1;
    queue[tail++] = start_i;
    while (head < tail) {
        const int cur = queue[head++];
        const int x = cur % kExploreCoarse;
        const int y = cur / kExploreCoarse;
        for (int d = 0; d < 4; ++d) {
            const int nx = x + kDx[d];
            const int ny = y + kDy[d];
            if (!bit64(mask, nx, ny)) {
                continue;
            }
            const int ni = ny * kExploreCoarse + nx;
            if (seen[ni] != 0) {
                continue;
            }
            seen[ni] = 1;
            queue[tail++] = ni;
        }
    }
}

// Crossing from `mask` into `next` in direction `dir` (0 E, 1 W, 2 S, 3 N)
// through cells `seen` marks reachable. The step is the middle of the widest
// opening, so the walk stays off the wall.
bool cross_open(std::uint64_t mask, std::uint64_t next, int dir, const int* seen, int* lx,
                int* ly, int* rx, int* ry) {
    const int step_x = kDx[dir];
    const int step_y = kDy[dir];
    int ax[kExploreCoarse];
    int ay[kExploreCoarse];
    int bx[kExploreCoarse];
    int by[kExploreCoarse];
    int ts[kExploreCoarse];
    int n = 0;
    for (int t = 0; t < kExploreCoarse; ++t) {
        int lax = 0;
        int lay = 0;
        int lbx = 0;
        int lby = 0;
        if (step_x == 1) {
            lax = kExploreCoarse - 1;
            lay = t;
            lbx = 0;
            lby = t;
        } else if (step_x == -1) {
            lax = 0;
            lay = t;
            lbx = kExploreCoarse - 1;
            lby = t;
        } else if (step_y == 1) {
            lax = t;
            lay = kExploreCoarse - 1;
            lbx = t;
            lby = 0;
        } else {
            lax = t;
            lay = 0;
            lbx = t;
            lby = kExploreCoarse - 1;
        }
        if (!bit64(mask, lax, lay) || !bit64(next, lbx, lby)) {
            continue;
        }
        if (seen[lay * kExploreCoarse + lax] == 0) {
            continue;
        }
        ax[n] = lax;
        ay[n] = lay;
        bx[n] = lbx;
        by[n] = lby;
        ts[n] = t;
        ++n;
    }
    if (n <= 0) {
        return false;
    }
    int best_start = 0;
    int best_len = 1;
    int run = 0;
    for (int i = 1; i <= n; ++i) {
        if (i == n || ts[i] != ts[i - 1] + 1) {
            const int len = i - run;
            if (len > best_len) {
                best_len = len;
                best_start = run;
            }
            run = i;
        }
    }
    const int pick = best_start + best_len / 2;
    *lx = ax[pick];
    *ly = ay[pick];
    *rx = bx[pick];
    *ry = by[pick];
    return true;
}

bool append_inside(std::vector<GridPoint>* out, int cx, int cy, std::uint64_t mask, GridPoint from,
                   GridPoint to) {
    const int ox = cx * kExploreCoarse;
    const int oy = cy * kExploreCoarse;
    const int sx = from.x - ox;
    const int sy = from.y - oy;
    const int tx = to.x - ox;
    const int ty = to.y - oy;
    const auto push_unique = [&](GridPoint point) {
        if (out->empty() || out->back().x != point.x || out->back().y != point.y) {
            out->push_back(point);
        }
    };
    if (!reaches64(mask, sx, sy, tx, ty)) {
        return false;
    }
    if (sx == tx && sy == ty) {
        push_unique(from);
        return true;
    }
    int parent[kExploreCoarse * kExploreCoarse];
    std::fill(std::begin(parent), std::end(parent), -1);
    int queue[kExploreCoarse * kExploreCoarse];
    int head = 0;
    int tail = 0;
    const int start_i = sy * kExploreCoarse + sx;
    const int goal_i = ty * kExploreCoarse + tx;
    parent[start_i] = start_i;
    queue[tail++] = start_i;
    while (head < tail) {
        const int cur = queue[head++];
        if (cur == goal_i) {
            break;
        }
        const int lx = cur % kExploreCoarse;
        const int ly = cur / kExploreCoarse;
        for (int d = 0; d < 4; ++d) {
            const int nx = lx + kDx[d];
            const int ny = ly + kDy[d];
            if (!bit64(mask, nx, ny)) {
                continue;
            }
            const int ni = ny * kExploreCoarse + nx;
            if (parent[ni] >= 0) {
                continue;
            }
            parent[ni] = cur;
            queue[tail++] = ni;
        }
    }
    if (parent[goal_i] < 0) {
        return false;
    }
    GridPoint rev[kExploreCoarse * kExploreCoarse];
    int nrev = 0;
    for (int i = goal_i; i != start_i; i = parent[i]) {
        rev[nrev++] = GridPoint{ox + (i % kExploreCoarse), oy + (i / kExploreCoarse)};
        if (nrev >= kExploreCoarse * kExploreCoarse) {
            return false;
        }
    }
    push_unique(from);
    for (int i = nrev; i-- > 0;) {
        push_unique(rev[i]);
    }
    return true;
}

}  // namespace

bool line_walkable(int x0, int y0, int x1, int y1, CellOpenFn open, const void* ctx) {
    if (open == nullptr) {
        return false;
    }
    if (x0 == x1 && y0 == y1) {
        return true;
    }
    if (!open(ctx, x1, y1)) {
        return false;
    }
    return for_each_entered(x0, y0, x1, y1, open, ctx, [](int, int) { return true; });
}

bool choose_click(const std::vector<GridPoint>& path, GridPoint from, int cap, CellOpenFn open,
                  const void* ctx, GridPoint* click, int* index, int* cursor) {
    if (index != nullptr) {
        *index = -1;
    }
    if (path.empty() || click == nullptr || open == nullptr) {
        return false;
    }
    if (cap < 1) {
        cap = 1;
    }
    const int cap_sq = cap * cap;
    const int arrive_sq = kExploreArrive * kExploreArrive;
    const int n = static_cast<int>(path.size());
    int at = cursor != nullptr ? *cursor : 0;
    if (at < 0) {
        at = 0;
    }
    if (at >= n) {
        at = n - 1;
    }
    const auto clear_of = [&](const GridPoint& point) {
        return line_walkable(from.x, from.y, point.x, point.y, open, ctx);
    };
    // Step past a vertex once the player has reached it. Don't step onto the
    // next vertex when the straight walk to it is blocked: that vertex is
    // around a corner, and the click has to stop on the near side. A later
    // retrace of the same corridor stays ahead of the cursor.
    while (at + 1 < n &&
           dist_sq(from.x, from.y, path[static_cast<std::size_t>(at)].x,
                   path[static_cast<std::size_t>(at)].y) <= arrive_sq) {
        const auto& next = path[static_cast<std::size_t>(at + 1)];
        const int next_d = dist_sq(from.x, from.y, next.x, next.y);
        if (next_d > arrive_sq && !clear_of(next)) {
            break;
        }
        ++at;
    }
    if (cursor != nullptr) {
        *cursor = at;
    }

    GridPoint aim{};
    int aim_i = -1;
    int prev_d = -1;
    for (int i = at; i < n; ++i) {
        const auto& point = path[static_cast<std::size_t>(i)];
        if (point.x == from.x && point.y == from.y) {
            continue;
        }
        if (!clear_of(point)) {
            break;
        }
        const int d = dist_sq(from.x, from.y, point.x, point.y);
        // A point that comes back onto ground the route already walked is the
        // return leg. A bend into new ground is still the way forward, even
        // when the straight-line distance dips.
        if (prev_d >= 0 && d < prev_d) {
            bool came_back = false;
            for (int j = 0; j < i; ++j) {
                const auto& earlier = path[static_cast<std::size_t>(j)];
                if (dist_sq(point.x, point.y, earlier.x, earlier.y) <= arrive_sq) {
                    came_back = true;
                    break;
                }
            }
            if (came_back) {
                break;
            }
        }
        if (d > cap_sq) {
            GridPoint clamped{};
            if (clamp_line(from.x, from.y, point.x, point.y, cap, open, ctx, &clamped)) {
                const int cd = dist_sq(from.x, from.y, clamped.x, clamped.y);
                if (prev_d < 0 || cd >= prev_d) {
                    aim = clamped;
                    aim_i = i;
                }
            }
            break;
        }
        aim = point;
        aim_i = i;
        prev_d = d;
    }
    if (aim_i < 0) {
        for (int i = at; i < n; ++i) {
            const auto& point = path[static_cast<std::size_t>(i)];
            if (point.x == from.x && point.y == from.y) {
                continue;
            }
            GridPoint clamped{};
            if (!clamp_line(from.x, from.y, point.x, point.y, cap, open, ctx, &clamped) ||
                (clamped.x == from.x && clamped.y == from.y)) {
                continue;
            }
            if (dist_sq(clamped.x, clamped.y, point.x, point.y) >=
                dist_sq(from.x, from.y, point.x, point.y)) {
                continue;
            }
            aim = clamped;
            aim_i = i;
            break;
        }
    }
    if (aim_i < 0 || (aim.x == from.x && aim.y == from.y) || !clear_of(aim)) {
        return false;
    }
    *click = aim;
    if (index != nullptr) {
        *index = aim_i;
    }
    return true;
}

void ExploreMap::set_coverage(int cells) {
    coverage_ = std::clamp(cells, kPoiDistanceMin, kPoiDistanceMax);
}

void ExploreMap::clear() {
    phase_ = Phase::Idle;
    width_c_ = 0;
    height_c_ = 0;
    goal_ = -1;
    leg_ = false;
    gen_ = 0;
    queue_head_ = 0;
    cur_cell_ = -1;
    last_goal_ = -1;
    cur_ = {};
    walkable_.clear();
    open_.clear();
    planned_.clear();
    came_.clear();
    generation_.clear();
    queue_.clear();
    fine_.clear();
    path_.clear();
}

void ExploreMap::set_map(int width, int height, CellOpenFn open, const void* ctx) {
    clear();
    if (open == nullptr || width <= 0 || height <= 0 || width > 32768 || height > 32768) {
        phase_ = Phase::NoRoute;
        return;
    }
    width_c_ = (width + kExploreCoarse - 1) / kExploreCoarse;
    height_c_ = (height + kExploreCoarse - 1) / kExploreCoarse;
    const long long n64 = 1LL * width_c_ * height_c_;
    if (n64 <= 0 || n64 > 8000000LL) {
        width_c_ = 0;
        height_c_ = 0;
        phase_ = Phase::NoRoute;
        return;
    }
    const int n = static_cast<int>(n64);
    walkable_.assign(static_cast<std::size_t>(n), 0);
    open_.assign(static_cast<std::size_t>(n), 0);
    for (int cy = 0; cy < height_c_; ++cy) {
        const int y0 = cy * kExploreCoarse;
        const int y1 = (std::min)(y0 + kExploreCoarse, height);
        for (int cx = 0; cx < width_c_; ++cx) {
            const int x0 = cx * kExploreCoarse;
            const int x1 = (std::min)(x0 + kExploreCoarse, width);
            std::uint64_t mask = 0;
            for (int y = y0; y < y1; ++y) {
                for (int x = x0; x < x1; ++x) {
                    if (!open(ctx, x, y)) {
                        continue;
                    }
                    mask |= 1ull << ((y - y0) * kExploreCoarse + (x - x0));
                }
            }
            if (mask == 0) {
                continue;
            }
            const int i = cy * width_c_ + cx;
            open_[static_cast<std::size_t>(i)] = mask;
            walkable_[static_cast<std::size_t>(i)] = 1;
        }
    }
    phase_ = Phase::Idle;
}

void ExploreMap::begin(const std::uint8_t* covered, int start_x, int start_y, CellOpenFn open,
                       const void* ctx) {
    path_.clear();
    goal_ = -1;
    leg_ = false;
    gen_ = 0;
    queue_head_ = 0;
    cur_cell_ = -1;
    last_goal_ = -1;
    cur_ = {};
    planned_.clear();
    came_.clear();
    generation_.clear();
    queue_.clear();
    fine_.clear();
    if (width_c_ <= 0 || height_c_ <= 0 || open == nullptr) {
        phase_ = Phase::NoRoute;
        return;
    }
    const int n = cell_count();

    GridPoint start{};
    int start_cell = -1;
    bool snapped = false;
    for (int r = 0; r <= kSnap && !snapped; ++r) {
        for (int dy = -r; dy <= r && !snapped; ++dy) {
            for (int dx = -r; dx <= r; ++dx) {
                if ((std::max)(std::abs(dx), std::abs(dy)) != r) {
                    continue;
                }
                const int x = start_x + dx;
                const int y = start_y + dy;
                if (!open(ctx, x, y)) {
                    continue;
                }
                if (!(x == start_x && y == start_y) &&
                    !line_walkable(start_x, start_y, x, y, open, ctx)) {
                    continue;
                }
                const int cx = x / kExploreCoarse;
                const int cy = y / kExploreCoarse;
                if (cx < 0 || cy < 0 || cx >= width_c_ || cy >= height_c_) {
                    continue;
                }
                start = GridPoint{x, y};
                start_cell = cy * width_c_ + cx;
                snapped = true;
                break;
            }
        }
    }
    if (!snapped) {
        phase_ = Phase::NoRoute;
        return;
    }

    planned_.assign(static_cast<std::size_t>(n), 0);
    if (covered != nullptr) {
        std::copy(covered, covered + n, planned_.begin());
    }
    came_.assign(static_cast<std::size_t>(n), {});
    generation_.assign(static_cast<std::size_t>(n), 0);
    fine_.push_back(start);
    cur_ = start;
    cur_cell_ = start_cell;
    phase_ = Phase::Search;
}

bool ExploreMap::extend_leg(int target, CellOpenFn open, const void* ctx) {
    const int n = cell_count();
    std::vector<int> chain;
    bool linked = false;
    for (int guard = 0, cell = target; guard < n; ++guard) {
        chain.push_back(cell);
        if (cell == cur_cell_) {
            linked = true;
            break;
        }
        const int prev = came_[static_cast<std::size_t>(cell)].parent;
        if (prev < 0 || generation_[static_cast<std::size_t>(cell)] != gen_) {
            break;
        }
        cell = prev;
    }
    std::reverse(chain.begin(), chain.end());
    if (!linked || chain.size() < 2 || chain.front() != cur_cell_) {
        phase_ = Phase::NoRoute;
        return false;
    }

    const std::size_t before = fine_.size();
    const GridPoint leg_from = cur_;
    std::vector<GridPoint> walked;
    walked.push_back(leg_from);
    GridPoint walk = cur_;
    bool built = true;
    for (std::size_t s = 0; s + 1 < chain.size(); ++s) {
        const int leaving = chain[s];
        const int entering = chain[s + 1];
        const Came& step = came_[static_cast<std::size_t>(entering)];
        const int lcx = leaving % width_c_;
        const int lcy = leaving / width_c_;
        const int ecx = entering % width_c_;
        const int ecy = entering / width_c_;
        const GridPoint gate{lcx * kExploreCoarse + step.from_lx,
                             lcy * kExploreCoarse + step.from_ly};
        const GridPoint into{ecx * kExploreCoarse + step.entry_lx,
                             ecy * kExploreCoarse + step.entry_ly};
        if (!append_inside(&walked, lcx, lcy, open_[static_cast<std::size_t>(leaving)], walk,
                           gate)) {
            built = false;
            break;
        }
        if (walked.empty() || walked.back().x != into.x || walked.back().y != into.y) {
            walked.push_back(into);
        }
        walk = into;
    }
    if (!built) {
        phase_ = Phase::NoRoute;
        return false;
    }

    // Prefer a straight walk. If the nearest uncovered cell is the wall
    // side of an opening, step into the open side when that still covers it.
    const auto rep_of = [&](int cell) {
        const int cx = cell % width_c_;
        const int cy = cell / width_c_;
        return open_rep(cx, cy, open_[static_cast<std::size_t>(cell)]);
    };
    const GridPoint target_at = rep_of(target);
    GridPoint dest = target_at;
    int dest_cell = target;
    const int target_pop = popcount64(open_[static_cast<std::size_t>(target)]);
    bool direct = line_walkable(leg_from.x, leg_from.y, dest.x, dest.y, open, ctx);
    int best_pop = target_pop;
    const int cover_sq = coverage_ * coverage_;
    const int tcx = target % width_c_;
    const int tcy = target / width_c_;
    for (int dir = 0; dir < 4; ++dir) {
        const int nx = tcx + kDx[dir];
        const int ny = tcy + kDy[dir];
        if (nx < 0 || ny < 0 || nx >= width_c_ || ny >= height_c_) {
            continue;
        }
        const int ni = ny * width_c_ + nx;
        const int pop = popcount64(open_[static_cast<std::size_t>(ni)]);
        if (pop < target_pop + 16 || pop <= best_pop) {
            continue;
        }
        const GridPoint alt = rep_of(ni);
        if (dist_sq(alt.x, alt.y, target_at.x, target_at.y) > cover_sq) {
            continue;
        }
        if (!line_walkable(leg_from.x, leg_from.y, alt.x, alt.y, open, ctx)) {
            continue;
        }
        dest = alt;
        dest_cell = ni;
        best_pop = pop;
        direct = true;
    }
    const auto stamp = [&](int x, int y) { mark_covered(x, y, planned_.data()); };
    if (direct) {
        fine_.resize(before);
        if (fine_.empty() || fine_.back().x != leg_from.x || fine_.back().y != leg_from.y) {
            fine_.push_back(leg_from);
        }
        fine_.push_back(dest);
        stamp(leg_from.x, leg_from.y);
        stamp(dest.x, dest.y);
        const int dx = dest.x - leg_from.x;
        const int dy = dest.y - leg_from.y;
        const int span = (std::max)(std::abs(dx), std::abs(dy));
        const int step = (std::max)(8, coverage_ / 2);
        for (int s = step; s < span; s += step) {
            stamp(leg_from.x + dx * s / span, leg_from.y + dy * s / span);
        }
        cur_ = dest;
        cur_cell_ = dest_cell;
    } else {
        for (std::size_t i = 1; i < walked.size(); ++i) {
            fine_.push_back(walked[i]);
            stamp(walked[i].x, walked[i].y);
        }
        cur_ = fine_.back();
        cur_cell_ = target;
    }
    planned_[static_cast<std::size_t>(target)] = 1;
    if (dest_cell != target) {
        planned_[static_cast<std::size_t>(dest_cell)] = 1;
    }
    last_goal_ = target;
    return true;
}

void ExploreMap::finish_route(CellOpenFn open, const void* ctx) {
    if (fine_.size() < 2 || last_goal_ < 0) {
        phase_ = Phase::Clear;
        path_.clear();
        return;
    }
    const GridPoint tail = fine_.back();
    path_ = compress(fine_, open, ctx);
    if (path_.size() < 2 || path_.back().x != tail.x || path_.back().y != tail.y) {
        path_ = fine_;
    }
    goal_ = last_goal_;
    phase_ = Phase::Ready;
}

void ExploreMap::step(int budget, CellOpenFn open, const void* ctx) {
    if (phase_ != Phase::Search || open == nullptr) {
        return;
    }
    if (budget < 1) {
        budget = 1;
    }
    int expanded = 0;
    while (expanded < budget && phase_ == Phase::Search) {
        if (!leg_) {
            if (++gen_ == 0) {
                std::fill(generation_.begin(), generation_.end(), 0);
                gen_ = 1;
            }
            const int root_x = cur_cell_ % width_c_;
            const int root_y = cur_cell_ / width_c_;
            Came& root = came_[static_cast<std::size_t>(cur_cell_)];
            root.parent = cur_cell_;
            root.entry_lx = static_cast<std::uint8_t>(cur_.x - root_x * kExploreCoarse);
            root.entry_ly = static_cast<std::uint8_t>(cur_.y - root_y * kExploreCoarse);
            generation_[static_cast<std::size_t>(cur_cell_)] = gen_;
            queue_.clear();
            queue_.push_back(cur_cell_);
            queue_head_ = 0;
            leg_ = true;
        }

        int target = -1;
        while (queue_head_ < queue_.size() && expanded < budget) {
            const int cell = queue_[queue_head_++];
            ++expanded;
            if (cell != cur_cell_ && planned_[static_cast<std::size_t>(cell)] == 0) {
                target = cell;
                break;
            }
            const Came& at = came_[static_cast<std::size_t>(cell)];
            const int cx = cell % width_c_;
            const int cy = cell / width_c_;
            int seen[kExploreCoarse * kExploreCoarse];
            flood64(open_[static_cast<std::size_t>(cell)], at.entry_lx, at.entry_ly, seen);
            for (int dir = 0; dir < 4; ++dir) {
                const int nx = cx + kDx[dir];
                const int ny = cy + kDy[dir];
                if (nx < 0 || ny < 0 || nx >= width_c_ || ny >= height_c_) {
                    continue;
                }
                const int ni = ny * width_c_ + nx;
                if (generation_[static_cast<std::size_t>(ni)] == gen_) {
                    continue;
                }
                int lx = 0;
                int ly = 0;
                int rx = 0;
                int ry = 0;
                if (!cross_open(open_[static_cast<std::size_t>(cell)],
                                open_[static_cast<std::size_t>(ni)], dir, seen, &lx, &ly, &rx,
                                &ry)) {
                    continue;
                }
                Came& into = came_[static_cast<std::size_t>(ni)];
                into.parent = cell;
                into.entry_lx = static_cast<std::uint8_t>(rx);
                into.entry_ly = static_cast<std::uint8_t>(ry);
                into.from_lx = static_cast<std::uint8_t>(lx);
                into.from_ly = static_cast<std::uint8_t>(ly);
                generation_[static_cast<std::size_t>(ni)] = gen_;
                queue_.push_back(ni);
            }
        }
        if (target < 0) {
            if (queue_head_ < queue_.size()) {
                return;
            }
            leg_ = false;
            finish_route(open, ctx);
            return;
        }
        if (!extend_leg(target, open, ctx)) {
            return;
        }
        leg_ = false;
    }
}


void ExploreMap::mark_covered(int px, int py, std::uint8_t* covered) const {
    if (covered == nullptr || width_c_ <= 0) {
        return;
    }
    for_disk(width_c_, height_c_, px, py, coverage_, [&](int i) {
        if (walkable_[static_cast<std::size_t>(i)] != 0) {
            covered[i] = 1;
        }
    });
}

}  // namespace poe::sim
