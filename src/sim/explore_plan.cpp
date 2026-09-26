#include "sim/explore_plan.hpp"

#include <algorithm>
#include <cstdlib>
#include <utility>
#include <vector>

namespace poe::sim {
namespace {

constexpr int kInf = 0x3fffffff;
constexpr int kClearCap = 32;
constexpr int kSnap = 16;

static_assert(kExploreStamp % kExploreCoarse == 0, "stamp aligns to coarse cells");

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

int progress_along(const std::vector<GridPoint>& path, int cursor, GridPoint from) {
    if (path.empty()) {
        return 0;
    }
    int i = cursor;
    if (i < 0) {
        i = 0;
    }
    if (i >= static_cast<int>(path.size())) {
        i = static_cast<int>(path.size()) - 1;
    }
    int d = dist_sq(from.x, from.y, path[static_cast<std::size_t>(i)].x,
                    path[static_cast<std::size_t>(i)].y);
    while (i + 1 < static_cast<int>(path.size())) {
        const auto& next = path[static_cast<std::size_t>(i + 1)];
        const int dn = dist_sq(from.x, from.y, next.x, next.y);
        if (dn > d) {
            break;
        }
        d = dn;
        ++i;
    }
    return i;
}

int dist_sq_to_segment(GridPoint a, GridPoint b, GridPoint p) {
    const long long abx = static_cast<long long>(b.x) - a.x;
    const long long aby = static_cast<long long>(b.y) - a.y;
    const long long apx = static_cast<long long>(p.x) - a.x;
    const long long apy = static_cast<long long>(p.y) - a.y;
    const long long ab2 = abx * abx + aby * aby;
    if (ab2 <= 0) {
        return dist_sq(a.x, a.y, p.x, p.y);
    }
    const long long dot = apx * abx + apy * aby;
    if (dot <= 0) {
        return dist_sq(a.x, a.y, p.x, p.y);
    }
    if (dot >= ab2) {
        return dist_sq(b.x, b.y, p.x, p.y);
    }
    const long long cross = apx * aby - apy * abx;
    const long long num = cross < 0 ? -cross : cross;
    const long long sq = num * num;
    return static_cast<int>((sq + ab2 - 1) / ab2);
}

// Path vertices between the two ends must sit on that chord. A bend fails
// this, so the click cannot skip across a corner.
bool stretch_straight(const std::vector<GridPoint>& path, int a, int b) {
    if (b <= a + 1) {
        return true;
    }
    constexpr int kSlack = 4 * 4;
    const auto& p0 = path[static_cast<std::size_t>(a)];
    const auto& p1 = path[static_cast<std::size_t>(b)];
    for (int k = a + 1; k < b; ++k) {
        if (dist_sq_to_segment(p0, p1, path[static_cast<std::size_t>(k)]) > kSlack) {
            return false;
        }
    }
    return true;
}

bool click_at(const std::vector<GridPoint>& path, int progress, GridPoint from,
              int cap, int clearance, CellOpenFn open, const void* ctx,
              GridPoint* click) {
    const int n = static_cast<int>(path.size());
    if (progress < 0 || progress >= n) {
        return false;
    }
    const auto& start = path[static_cast<std::size_t>(progress)];
    if (!line_walkable(from.x, from.y, start.x, start.y, clearance, open, ctx)) {
        return false;
    }
    const int cap_sq = cap > 0 ? cap * cap : 0;
    int chosen = progress;
    int prev = dist_sq(from.x, from.y, start.x, start.y);
    bool rose = false;
    for (int i = progress + 1; i < n; ++i) {
        const auto& point = path[static_cast<std::size_t>(i)];
        const int d = dist_sq(from.x, from.y, point.x, point.y);
        if (d > cap_sq) {
            break;
        }
        if (rose && d < prev) {
            break;
        }
        if (!line_walkable(from.x, from.y, point.x, point.y, clearance, open,
                           ctx)) {
            break;
        }
        if (!stretch_straight(path, progress, i)) {
            break;
        }
        if (d > prev) {
            rose = true;
        }
        prev = d;
        chosen = i;
    }
    *click = path[static_cast<std::size_t>(chosen)];
    return true;
}

}  // namespace

bool line_walkable(int x0, int y0, int x1, int y1, int clearance, CellOpenFn open,
                   const void* ctx) {
    if (open == nullptr || clearance < 0) {
        return false;
    }
    const auto area = [&](int x, int y) {
        for (int dy = -clearance; dy <= clearance; ++dy) {
            for (int dx = -clearance; dx <= clearance; ++dx) {
                if (!open(ctx, x + dx, y + dy)) {
                    return false;
                }
            }
        }
        return true;
    };
    if (!area(x0, y0) || !area(x1, y1)) {
        return false;
    }
    const int dx = x1 - x0;
    const int dy = y1 - y0;
    const int nx = std::abs(dx);
    const int ny = std::abs(dy);
    const int sx = dx > 0 ? 1 : (dx < 0 ? -1 : 0);
    const int sy = dy > 0 ? 1 : (dy < 0 ? -1 : 0);
    int x = x0;
    int y = y0;
    int ix = 0;
    int iy = 0;
    while (ix < nx || iy < ny) {
        const long long decide =
            (1LL + 2LL * ix) * ny - (1LL + 2LL * iy) * nx;
        if (decide == 0) {
            if (!area(x + sx, y) || !area(x, y + sy)) {
                return false;
            }
            x += sx;
            y += sy;
            ++ix;
            ++iy;
        } else if (decide < 0) {
            x += sx;
            ++ix;
        } else {
            y += sy;
            ++iy;
        }
        if (!area(x, y)) {
            return false;
        }
    }
    return true;
}

bool choose_click(const std::vector<GridPoint>& path, int cursor, GridPoint from,
                  int cap, CellOpenFn open, const void* ctx, GridPoint* click,
                  int* progress) {
    if (progress != nullptr) {
        *progress = cursor;
    }
    if (path.empty() || click == nullptr || open == nullptr) {
        return false;
    }
    const int at = progress_along(path, cursor, from);
    if (progress != nullptr) {
        *progress = at;
    }
    if (cap < 1) {
        cap = 1;
    }
    const int arrive_sq = kExploreArrive * kExploreArrive;
    bool any = false;
    GridPoint best = path[static_cast<std::size_t>(at)];
    for (int clearance : {2, 1, 0}) {
        GridPoint candidate;
        if (!click_at(path, at, from, cap, clearance, open, ctx, &candidate)) {
            continue;
        }
        best = candidate;
        any = true;
        if (dist_sq(from.x, from.y, candidate.x, candidate.y) > arrive_sq) {
            break;
        }
    }
    if (!any) {
        return false;
    }
    *click = best;
    return true;
}

void TourSearch::set_coverage(int cells) {
    coverage_ = std::clamp(cells, kPoiDistanceMin, kPoiDistanceMax);
}

void TourSearch::clear() {
    phase_ = Phase::Idle;
    width_c_ = 0;
    height_c_ = 0;
    walkable_.clear();
    clearance_.clear();
    fine_.clear();
    blocked_.clear();
    viewpoints_.clear();
    vp_at_.clear();
    city_cell_.clear();
    city_of_.clear();
    children_.clear();
    sub_.clear();
    g_.clear();
    parent_.clear();
    tree_src_.clear();
    city_in_.clear();
    connected_ = 0;
    open_ = {};
    path_.clear();
}

void TourSearch::build_clearance() {
    const int n = cell_count();
    clearance_.assign(static_cast<std::size_t>(n), 0);
    std::vector<int> q;
    q.reserve(static_cast<std::size_t>(n));
    for (int cy = 0; cy < height_c_; ++cy) {
        for (int cx = 0; cx < width_c_; ++cx) {
            const int i = cy * width_c_ + cx;
            if (walkable_[static_cast<std::size_t>(i)] == 0) {
                continue;
            }
            bool edge = false;
            for (int dy = -1; dy <= 1 && !edge; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    if (dx == 0 && dy == 0) {
                        continue;
                    }
                    const int nx = cx + dx;
                    const int ny = cy + dy;
                    if (nx < 0 || ny < 0 || nx >= width_c_ || ny >= height_c_ ||
                        walkable_[static_cast<std::size_t>(ny * width_c_ + nx)] ==
                            0) {
                        edge = true;
                        break;
                    }
                }
            }
            if (edge) {
                clearance_[static_cast<std::size_t>(i)] = 1;
                q.push_back(i);
            } else {
                clearance_[static_cast<std::size_t>(i)] =
                    static_cast<std::uint8_t>(kClearCap);
            }
        }
    }
    std::size_t qh = 0;
    while (qh < q.size()) {
        const int u = q[qh++];
        const int d = clearance_[static_cast<std::size_t>(u)];
        if (d + 1 >= kClearCap) {
            continue;
        }
        const int cx = u % width_c_;
        const int cy = u / width_c_;
        for (int dy = -1; dy <= 1; ++dy) {
            for (int dx = -1; dx <= 1; ++dx) {
                if (dx == 0 && dy == 0) {
                    continue;
                }
                const int nx = cx + dx;
                const int ny = cy + dy;
                if (nx < 0 || ny < 0 || nx >= width_c_ || ny >= height_c_) {
                    continue;
                }
                const int v = ny * width_c_ + nx;
                if (clearance_[static_cast<std::size_t>(v)] <= d + 1) {
                    continue;
                }
                clearance_[static_cast<std::size_t>(v)] = static_cast<std::uint8_t>(d + 1);
                q.push_back(v);
            }
        }
    }
}

void TourSearch::set_map(int width, int height, CellOpenFn open, const void* ctx) {
    clear();
    if (open == nullptr || width <= 0 || height <= 0 || width > 8192 ||
        height > 8192) {
        phase_ = Phase::NoRoute;
        return;
    }
    width_c_ = (width + kExploreCoarse - 1) / kExploreCoarse;
    height_c_ = (height + kExploreCoarse - 1) / kExploreCoarse;
    const long long n64 = 1LL * width_c_ * height_c_;
    if (n64 <= 0 || n64 > 2000000LL) {
        width_c_ = 0;
        height_c_ = 0;
        phase_ = Phase::NoRoute;
        return;
    }
    const int n = static_cast<int>(n64);
    walkable_.assign(static_cast<std::size_t>(n), 0);
    fine_.assign(static_cast<std::size_t>(n), GridPoint{});
    for (int cy = 0; cy < height_c_; ++cy) {
        const int y0 = cy * kExploreCoarse;
        const int y1 = (std::min)(y0 + kExploreCoarse, height);
        for (int cx = 0; cx < width_c_; ++cx) {
            const int x0 = cx * kExploreCoarse;
            const int x1 = (std::min)(x0 + kExploreCoarse, width);
            const int mid_x = x0 + kExploreCoarse / 2;
            const int mid_y = y0 + kExploreCoarse / 2;
            int best_d = kInf;
            GridPoint best{x0, y0};
            bool any = false;
            for (int y = y0; y < y1; ++y) {
                for (int x = x0; x < x1; ++x) {
                    if (!open(ctx, x, y)) {
                        continue;
                    }
                    const int d = std::abs(x - mid_x) + std::abs(y - mid_y);
                    if (!any || d < best_d) {
                        any = true;
                        best_d = d;
                        best = GridPoint{x, y};
                    }
                }
            }
            if (!any) {
                continue;
            }
            const int i = cy * width_c_ + cx;
            walkable_[static_cast<std::size_t>(i)] = 1;
            fine_[static_cast<std::size_t>(i)] = best;
        }
    }
    build_clearance();
    phase_ = Phase::Idle;
}

void TourSearch::build_viewpoints(const std::uint8_t* covered) {
    const int n = cell_count();
    const int stamp = kExploreStamp / kExploreCoarse;
    vp_at_.assign(static_cast<std::size_t>(n), -1);
    viewpoints_.clear();
    const auto covered_cell = [&](int i) {
        return covered != nullptr && covered[i] != 0;
    };
    const auto blocked_cell = [&](int i) {
        return blocked_[static_cast<std::size_t>(i)] != 0;
    };
    const auto add_vp = [&](int cell) {
        if (cell < 0 || cell >= n || vp_at_[static_cast<std::size_t>(cell)] >= 0) {
            return;
        }
        PlanViewpoint vp;
        vp.cell = cell;
        vp.at = fine_[static_cast<std::size_t>(cell)];
        vp_at_[static_cast<std::size_t>(cell)] = static_cast<int>(viewpoints_.size());
        viewpoints_.push_back(vp);
    };

    std::vector<std::uint8_t> sat(static_cast<std::size_t>(n), 0);
    const auto cover_disk = [&](const PlanViewpoint& vp) {
        for_disk(width_c_, height_c_, vp.at.x, vp.at.y, coverage_,
                 [&](int i) { sat[static_cast<std::size_t>(i)] = 1; });
    };
    for (int cy0 = 0; cy0 < height_c_; cy0 += stamp) {
        for (int cx0 = 0; cx0 < width_c_; cx0 += stamp) {
            const int cy1 = (std::min)(cy0 + stamp, height_c_);
            const int cx1 = (std::min)(cx0 + stamp, width_c_);
            int sum_x = 0;
            int sum_y = 0;
            int count = 0;
            for (int cy = cy0; cy < cy1; ++cy) {
                for (int cx = cx0; cx < cx1; ++cx) {
                    const int i = cy * width_c_ + cx;
                    if (walkable_[static_cast<std::size_t>(i)] == 0 ||
                        covered_cell(i) || blocked_cell(i) ||
                        sat[static_cast<std::size_t>(i)] != 0) {
                        continue;
                    }
                    sum_x += cx;
                    sum_y += cy;
                    ++count;
                }
            }
            if (count == 0) {
                continue;
            }
            const int gx = sum_x / count;
            const int gy = sum_y / count;
            int best = -1;
            int best_clear = -1;
            int best_d = kInf;
            for (int cy = cy0; cy < cy1; ++cy) {
                for (int cx = cx0; cx < cx1; ++cx) {
                    const int i = cy * width_c_ + cx;
                    if (walkable_[static_cast<std::size_t>(i)] == 0 ||
                        covered_cell(i) || blocked_cell(i) ||
                        sat[static_cast<std::size_t>(i)] != 0) {
                        continue;
                    }
                    const int clr = clearance_[static_cast<std::size_t>(i)];
                    const int d = (cx - gx) * (cx - gx) + (cy - gy) * (cy - gy);
                    if (clr > best_clear || (clr == best_clear && d < best_d)) {
                        best_clear = clr;
                        best_d = d;
                        best = i;
                    }
                }
            }
            if (best < 0) {
                continue;
            }
            const auto before = viewpoints_.size();
            add_vp(best);
            if (viewpoints_.size() != before) {
                cover_disk(viewpoints_.back());
            }
        }
    }

    for (int i = 0; i < n; ++i) {
        if (walkable_[static_cast<std::size_t>(i)] == 0 || covered_cell(i) ||
            blocked_cell(i) || sat[static_cast<std::size_t>(i)] != 0) {
            continue;
        }
        const auto before = viewpoints_.size();
        add_vp(i);
        if (viewpoints_.size() != before) {
            cover_disk(viewpoints_.back());
        }
    }
}

void TourSearch::begin(const std::uint8_t* covered, const std::uint8_t* blocked,
                       int start_x, int start_y) {
    path_.clear();
    viewpoints_.clear();
    children_.clear();
    open_ = {};
    connected_ = 0;
    if (width_c_ <= 0 || height_c_ <= 0) {
        phase_ = Phase::NoRoute;
        return;
    }
    const int n = cell_count();
    blocked_.assign(static_cast<std::size_t>(n), 0);
    if (blocked != nullptr) {
        blocked_.assign(blocked, blocked + n);
    }
    build_viewpoints(covered);

    const int scx = coarse_floor(start_x);
    const int scy = coarse_floor(start_y);
    int start = -1;
    int start_d = kInf;
    for (int dy = -kSnap; dy <= kSnap; ++dy) {
        for (int dx = -kSnap; dx <= kSnap; ++dx) {
            const int cx = scx + dx;
            const int cy = scy + dy;
            if (cx < 0 || cy < 0 || cx >= width_c_ || cy >= height_c_) {
                continue;
            }
            const int i = cy * width_c_ + cx;
            if (walkable_[static_cast<std::size_t>(i)] == 0 ||
                blocked_[static_cast<std::size_t>(i)] != 0) {
                continue;
            }
            const int d = dx * dx + dy * dy;
            if (d < start_d) {
                start_d = d;
                start = i;
            }
        }
    }
    if (start < 0) {
        phase_ = Phase::NoRoute;
        return;
    }
    if (viewpoints_.empty()) {
        phase_ = Phase::Clear;
        return;
    }

    city_cell_.clear();
    city_of_.assign(static_cast<std::size_t>(n), -1);
    city_cell_.push_back(start);
    city_of_[static_cast<std::size_t>(start)] = 0;
    for (int i = 0; i < static_cast<int>(viewpoints_.size()); ++i) {
        const int cell = viewpoints_[static_cast<std::size_t>(i)].cell;
        if (city_of_[static_cast<std::size_t>(cell)] >= 0) {
            continue;
        }
        city_of_[static_cast<std::size_t>(cell)] = static_cast<int>(city_cell_.size());
        city_cell_.push_back(cell);
    }
    const int cities = static_cast<int>(city_cell_.size());
    children_.assign(static_cast<std::size_t>(cities), {});
    city_in_.assign(static_cast<std::size_t>(cities), 0);
    city_in_[0] = 1;
    connected_ = 1;
    g_.assign(static_cast<std::size_t>(n), kInf);
    parent_.assign(static_cast<std::size_t>(n), -1);
    tree_src_.assign(static_cast<std::size_t>(n), -1);
    g_[static_cast<std::size_t>(start)] = 0;
    tree_src_[static_cast<std::size_t>(start)] = 0;
    open_.push(Item{0, start});
    if (connected_ == cities) {
        build_tour();
        return;
    }
    phase_ = Phase::Search;
}

void TourSearch::connect_city(int city, int from_city, int cost,
                              std::vector<int> cells) {
    if (city <= 0 || city >= static_cast<int>(city_in_.size()) ||
        city_in_[static_cast<std::size_t>(city)] != 0) {
        return;
    }
    city_in_[static_cast<std::size_t>(city)] = 1;
    ++connected_;
    if (from_city < 0 || from_city >= static_cast<int>(children_.size())) {
        return;
    }
    Edge edge;
    edge.to = city;
    edge.cost = cost > 0 ? cost : 1;
    edge.cells = std::move(cells);
    children_[static_cast<std::size_t>(from_city)].push_back(std::move(edge));
}

void TourSearch::relax(int idx) {
    static constexpr int kDx[8] = {1, -1, 0, 0, 1, 1, -1, -1};
    static constexpr int kDy[8] = {0, 0, 1, -1, 1, -1, 1, -1};
    const int cx = idx % width_c_;
    const int cy = idx / width_c_;
    const int base = g_[static_cast<std::size_t>(idx)];
    const int src = tree_src_[static_cast<std::size_t>(idx)];
    for (int d = 0; d < 8; ++d) {
        const int nx = cx + kDx[d];
        const int ny = cy + kDy[d];
        if (nx < 0 || ny < 0 || nx >= width_c_ || ny >= height_c_) {
            continue;
        }
        const int nidx = ny * width_c_ + nx;
        if (walkable_[static_cast<std::size_t>(nidx)] == 0 ||
            blocked_[static_cast<std::size_t>(nidx)] != 0) {
            continue;
        }
        if (d >= 4) {
            const int sx = cy * width_c_ + nx;
            const int sy = ny * width_c_ + cx;
            if (walkable_[static_cast<std::size_t>(sx)] == 0 ||
                blocked_[static_cast<std::size_t>(sx)] != 0 ||
                walkable_[static_cast<std::size_t>(sy)] == 0 ||
                blocked_[static_cast<std::size_t>(sy)] != 0) {
                continue;
            }
        }
        int step = d >= 4 ? 14 : 10;
        const int clr = clearance_[static_cast<std::size_t>(nidx)];
        if (clr <= 1) {
            step += 24;
        } else if (clr == 2) {
            step += 8;
        }
        const int ng = base + step;
        if (ng >= g_[static_cast<std::size_t>(nidx)]) {
            continue;
        }
        g_[static_cast<std::size_t>(nidx)] = ng;
        parent_[static_cast<std::size_t>(nidx)] = idx;
        tree_src_[static_cast<std::size_t>(nidx)] = src;
        open_.push(Item{ng, nidx});
    }
}

bool TourSearch::step(int budget) {
    if (phase_ != Phase::Search) {
        return ready() || nothing_left() || no_route();
    }
    const int n = cell_count();
    const int cities = static_cast<int>(city_cell_.size());
    int expanded = 0;
    while (!open_.empty() && expanded < budget && connected_ < cities) {
        const Item cur = open_.top();
        open_.pop();
        if (cur.idx < 0 || cur.idx >= n ||
            g_[static_cast<std::size_t>(cur.idx)] != cur.g) {
            continue;
        }
        ++expanded;
        const int city = city_of_[static_cast<std::size_t>(cur.idx)];
        if (city > 0 && city_in_[static_cast<std::size_t>(city)] == 0) {
            const int from = tree_src_[static_cast<std::size_t>(cur.idx)];
            const int arrived = cur.g;
            std::vector<int> chain;
            const int origin =
                from >= 0 && from < static_cast<int>(city_cell_.size())
                    ? city_cell_[static_cast<std::size_t>(from)]
                    : -1;
            for (int c = cur.idx, guard = 0; c != -1 && guard < n;
                 c = parent_[static_cast<std::size_t>(c)], ++guard) {
                chain.push_back(c);
                if (c == origin) {
                    break;
                }
            }
            std::reverse(chain.begin(), chain.end());
            connect_city(city, from, arrived, std::move(chain));
            g_[static_cast<std::size_t>(cur.idx)] = 0;
            parent_[static_cast<std::size_t>(cur.idx)] = -1;
            tree_src_[static_cast<std::size_t>(cur.idx)] = city;
            open_.push(Item{0, cur.idx});
            continue;
        }
        relax(cur.idx);
    }
    if (connected_ >= cities || open_.empty()) {
        build_tour();
    }
    return ready() || nothing_left() || no_route();
}

int TourSearch::measure(int city) {
    int total = 0;
    for (const auto& edge : children_[static_cast<std::size_t>(city)]) {
        total += edge.cost + measure(edge.to);
    }
    sub_[static_cast<std::size_t>(city)] = total;
    return total;
}

void TourSearch::note_cell(int cell) {
    if (cell < 0 || cell >= cell_count()) {
        return;
    }
    const GridPoint point = fine_[static_cast<std::size_t>(cell)];
    int index = 0;
    if (!path_.empty() && path_.back().x == point.x && path_.back().y == point.y) {
        index = static_cast<int>(path_.size()) - 1;
    } else {
        index = static_cast<int>(path_.size());
        path_.push_back(point);
    }
    const int vi = vp_at_[static_cast<std::size_t>(cell)];
    if (vi >= 0 && viewpoints_[static_cast<std::size_t>(vi)].path_index < 0) {
        viewpoints_[static_cast<std::size_t>(vi)].path_index = index;
    }
}

void TourSearch::append_cells(const std::vector<int>& cells, bool reverse) {
    if (!reverse) {
        for (const int cell : cells) {
            note_cell(cell);
        }
        return;
    }
    for (int i = static_cast<int>(cells.size()); i-- > 0;) {
        note_cell(cells[static_cast<std::size_t>(i)]);
    }
}

void TourSearch::walk(int city, bool must_return) {
    const auto& kids = children_[static_cast<std::size_t>(city)];
    std::vector<int> order(kids.size());
    for (int i = 0; i < static_cast<int>(order.size()); ++i) {
        order[static_cast<std::size_t>(i)] = i;
    }
    std::sort(order.begin(), order.end(), [&](int a, int b) {
        const auto& ea = kids[static_cast<std::size_t>(a)];
        const auto& eb = kids[static_cast<std::size_t>(b)];
        const int ca = ea.cost + sub_[static_cast<std::size_t>(ea.to)];
        const int cb = eb.cost + sub_[static_cast<std::size_t>(eb.to)];
        if (ca != cb) {
            return ca < cb;
        }
        return ea.to < eb.to;
    });
    for (int k = 0; k < static_cast<int>(order.size()); ++k) {
        const auto& edge = kids[static_cast<std::size_t>(order[static_cast<std::size_t>(k)])];
        const bool last = k + 1 == static_cast<int>(order.size());
        const bool back = must_return || !last;
        append_cells(edge.cells, false);
        walk(edge.to, back);
        if (back) {
            append_cells(edge.cells, true);
        }
    }
}

void TourSearch::build_tour() {
    path_.clear();
    for (auto& vp : viewpoints_) {
        vp.path_index = -1;
    }
    const int cities = static_cast<int>(city_cell_.size());
    if (cities <= 0) {
        phase_ = viewpoints_.empty() ? Phase::Clear : Phase::NoRoute;
        return;
    }
    if (static_cast<int>(children_.size()) < cities) {
        children_.resize(static_cast<std::size_t>(cities));
    }
    sub_.assign(static_cast<std::size_t>(cities), 0);
    measure(0);
    note_cell(city_cell_[0]);
    walk(0, false);
    phase_ = viewpoints_.empty() ? Phase::Clear : Phase::Ready;
    open_ = {};
}

void TourSearch::mark_covered(int px, int py, std::uint8_t* covered) const {
    if (covered == nullptr || width_c_ <= 0) {
        return;
    }
    for_disk(width_c_, height_c_, px, py, coverage_, [&](int i) {
        if (walkable_[static_cast<std::size_t>(i)] != 0) {
            covered[i] = 1;
        }
    });
}

bool TourSearch::disk_covered(const PlanViewpoint& vp, const std::uint8_t* covered,
                              const std::uint8_t* blocked) const {
    if (covered == nullptr || width_c_ <= 0) {
        return false;
    }
    bool ok = true;
    for_disk(width_c_, height_c_, vp.at.x, vp.at.y, coverage_, [&](int i) {
        if (!ok || walkable_[static_cast<std::size_t>(i)] == 0) {
            return;
        }
        if (blocked != nullptr && blocked[i] != 0) {
            return;
        }
        if (covered[i] == 0) {
            ok = false;
        }
    });
    return ok;
}

bool TourSearch::missed_behind(int cursor, int px, int py,
                               const std::uint8_t* covered,
                               const std::uint8_t* blocked) const {
    for (const auto& vp : viewpoints_) {
        if (vp.path_index < 0 || vp.path_index + 8 > cursor) {
            continue;
        }
        if (dist_sq(px, py, vp.at.x, vp.at.y) <= coverage_ * coverage_) {
            continue;
        }
        if (!disk_covered(vp, covered, blocked)) {
            return true;
        }
    }
    return false;
}

bool TourSearch::reachable_done(const std::uint8_t* covered,
                                const std::uint8_t* blocked) const {
    for (const auto& vp : viewpoints_) {
        if (blocked != nullptr && vp.cell >= 0 &&
            vp.cell < cell_count() && blocked[vp.cell] != 0) {
            continue;
        }
        if (vp.path_index < 0 || !disk_covered(vp, covered, blocked)) {
            return false;
        }
    }
    return true;
}

}  // namespace poe::sim
