#include "sim/explore_plan.hpp"

#include <algorithm>
#include <climits>
#include <cstdlib>
#include <functional>
#include <queue>
#include <utility>

namespace poe::sim {
namespace {

// A* step costs. A step onto a cell `kClearCap - clearance` short of full
// clearance pays kWallCost per missing step.
constexpr int kStraight = 10;
constexpr int kDiagonal = 14;
constexpr int kWallCost = 6;
// Nav cells an endpoint may snap to reach open floor.
constexpr int kSnap = 8;
// Larger than any real walking distance, small enough to add without overflow.
constexpr int kFar = 1 << 28;

constexpr int kDirs[8][2] = {{1, 0},  {-1, 0}, {0, 1},  {0, -1},
                             {1, 1},  {1, -1}, {-1, 1}, {-1, -1}};

bool cancelled(const Cancel* cancel) {
    return cancel != nullptr && cancel->load(std::memory_order_relaxed);
}

long long dist_sq(GridPoint a, GridPoint b) {
    const long long dx = static_cast<long long>(a.x) - b.x;
    const long long dy = static_cast<long long>(a.y) - b.y;
    return dx * dx + dy * dy;
}

int octile(GridPoint a, GridPoint b) {
    const int dx = std::abs(a.x - b.x);
    const int dy = std::abs(a.y - b.y);
    return kStraight * std::max(dx, dy) +
           (kDiagonal - kStraight) * std::min(dx, dy);
}

using HeapNode = std::pair<int, int>;  // cost, index
using MinHeap =
    std::priority_queue<HeapNode, std::vector<HeapNode>, std::greater<>>;

}  // namespace

NavGrid NavGrid::build(int fine_w, int fine_h, FineOpenFn open,
                       const void* ctx, const Cancel* cancel) {
    NavGrid nav;
    const int w = fine_w / kNavBlock;
    const int h = fine_h / kNavBlock;
    if (w <= 0 || h <= 0) {
        return nav;
    }
    std::vector<std::uint8_t> cells(static_cast<std::size_t>(w) * h, 0);
    for (int y = 0; y < h; ++y) {
        if (cancelled(cancel)) {
            return nav;
        }
        for (int x = 0; x < w; ++x) {
            bool all = true;
            for (int fy = 0; fy < kNavBlock && all; ++fy) {
                for (int fx = 0; fx < kNavBlock && all; ++fx) {
                    all = open(ctx, x * kNavBlock + fx, y * kNavBlock + fy);
                }
            }
            cells[static_cast<std::size_t>(y) * w + x] = all ? kClearCap : 0;
        }
    }

    // Clearance, one ring per pass: an open cell next to a cell of value v-1
    // (or the edge, for v = 1) gets v.
    std::vector<int> ring;
    for (int v = 1; v < kClearCap; ++v) {
        if (cancelled(cancel)) {
            return nav;
        }
        ring.clear();
        for (int y = 0; y < h; ++y) {
            for (int x = 0; x < w; ++x) {
                const auto i = static_cast<std::size_t>(y) * w + x;
                if (cells[i] != kClearCap) {
                    continue;
                }
                for (const auto& d : kDirs) {
                    const int nx = x + d[0];
                    const int ny = y + d[1];
                    const bool edge = nx < 0 || ny < 0 || nx >= w || ny >= h;
                    if (edge ? v == 1
                             : cells[static_cast<std::size_t>(ny) * w + nx] ==
                                   v - 1) {
                        ring.push_back(static_cast<int>(i));
                        break;
                    }
                }
            }
        }
        for (const int i : ring) {
            cells[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(v);
        }
    }

    nav.w_ = w;
    nav.h_ = h;
    nav.cells_ = std::move(cells);
    return nav;
}

bool NavGrid::can_step(GridPoint from, int dx, int dy) const {
    if (!open({from.x + dx, from.y + dy})) {
        return false;
    }
    if (dx != 0 && dy != 0) {
        return open({from.x + dx, from.y}) && open({from.x, from.y + dy});
    }
    return true;
}

bool NavGrid::line_open(GridPoint from, GridPoint to) const {
    const int nx = std::abs(to.x - from.x);
    const int ny = std::abs(to.y - from.y);
    const int sx = to.x > from.x ? 1 : -1;
    const int sy = to.y > from.y ? 1 : -1;
    GridPoint p = from;
    for (int ix = 0, iy = 0; ix < nx || iy < ny;) {
        const long long decision =
            (1LL + 2LL * ix) * ny - (1LL + 2LL * iy) * nx;
        if (decision == 0) {
            if (!open({p.x + sx, p.y}) || !open({p.x, p.y + sy})) {
                return false;
            }
            p.x += sx;
            p.y += sy;
            ++ix;
            ++iy;
        } else if (decision < 0) {
            p.x += sx;
            ++ix;
        } else {
            p.y += sy;
            ++iy;
        }
        if (!open(p)) {
            return false;
        }
    }
    return true;
}

std::optional<GridPoint> NavGrid::nearest_open(GridPoint p, int max_r) const {
    if (open(p)) {
        return p;
    }
    for (int r = 1; r <= max_r; ++r) {
        std::optional<GridPoint> best;
        long long best_d = LLONG_MAX;
        for (int dy = -r; dy <= r; ++dy) {
            for (int dx = -r; dx <= r; ++dx) {
                if (std::max(std::abs(dx), std::abs(dy)) != r) {
                    continue;
                }
                const GridPoint q{p.x + dx, p.y + dy};
                const long long d = dist_sq(p, q);
                if (open(q) && d < best_d) {
                    best = q;
                    best_d = d;
                }
            }
        }
        if (best) {
            return best;
        }
    }
    return std::nullopt;
}

std::vector<GridPoint> find_path(const NavGrid& nav, GridPoint from,
                                 GridPoint to, const Cancel* cancel) {
    const auto start = nav.nearest_open(from, kSnap);
    const auto goal = nav.nearest_open(to, kSnap);
    if (!start || !goal) {
        return {};
    }
    const auto n = static_cast<std::size_t>(nav.width()) * nav.height();
    std::vector<int> cost(n, INT_MAX);
    std::vector<int> parent(n, -1);
    const int s = nav.index(*start);
    const int g = nav.index(*goal);
    cost[static_cast<std::size_t>(s)] = 0;
    MinHeap heap;
    heap.push({octile(*start, *goal), s});
    int pops = 0;
    while (!heap.empty()) {
        const auto [f, i] = heap.top();
        heap.pop();
        if (i == g) {
            break;
        }
        const GridPoint p = nav.point(i);
        const int here = cost[static_cast<std::size_t>(i)];
        if (f - octile(p, *goal) > here) {
            continue;  // stale entry
        }
        if ((++pops & 0xFFF) == 0 && cancelled(cancel)) {
            return {};
        }
        for (const auto& d : kDirs) {
            if (!nav.can_step(p, d[0], d[1])) {
                continue;
            }
            const GridPoint q{p.x + d[0], p.y + d[1]};
            const int j = nav.index(q);
            const int step =
                (d[0] != 0 && d[1] != 0 ? kDiagonal : kStraight) +
                (NavGrid::kClearCap - nav.clearance(q)) * kWallCost;
            if (here + step < cost[static_cast<std::size_t>(j)]) {
                cost[static_cast<std::size_t>(j)] = here + step;
                parent[static_cast<std::size_t>(j)] = i;
                heap.push({here + step + octile(q, *goal), j});
            }
        }
    }
    if (cost[static_cast<std::size_t>(g)] == INT_MAX) {
        return {};
    }
    std::vector<GridPoint> path;
    for (int i = g; i != -1; i = parent[static_cast<std::size_t>(i)]) {
        path.push_back(nav.point(i));
    }
    std::reverse(path.begin(), path.end());
    return path;
}

void Coverage::reset(int fine_w, int fine_h) {
    w_ = (fine_w + kCoverBlock - 1) / kCoverBlock;
    h_ = (fine_h + kCoverBlock - 1) / kCoverBlock;
    cells_.assign(static_cast<std::size_t>(w_) * h_, 0);
}

void Coverage::stamp(GridPoint fine, int radius) {
    if (w_ == 0 || radius <= 0) {
        return;
    }
    const int cx0 = std::max(0, (fine.x - radius) / kCoverBlock);
    const int cy0 = std::max(0, (fine.y - radius) / kCoverBlock);
    const int cx1 = std::min(w_ - 1, (fine.x + radius) / kCoverBlock);
    const int cy1 = std::min(h_ - 1, (fine.y + radius) / kCoverBlock);
    const long long r_sq = static_cast<long long>(radius) * radius;
    for (int cy = cy0; cy <= cy1; ++cy) {
        for (int cx = cx0; cx <= cx1; ++cx) {
            if (dist_sq(centre(cx, cy), fine) <= r_sq) {
                cells_[static_cast<std::size_t>(cy) * w_ + cx] = 1;
            }
        }
    }
}

std::vector<int> order_open_path(const std::vector<int>& dist, int n,
                                 const Cancel* cancel) {
    const auto d = [&](int a, int b) {
        return dist[static_cast<std::size_t>(a) * n + b];
    };
    std::vector<int> t;
    t.reserve(static_cast<std::size_t>(n));
    std::vector<std::uint8_t> used(static_cast<std::size_t>(n), 0);
    t.push_back(0);
    used[0] = 1;
    for (int step = 1; step < n; ++step) {
        const int last = t.back();
        int best = -1;
        for (int j = 0; j < n; ++j) {
            if (!used[static_cast<std::size_t>(j)] &&
                (best < 0 || d(last, j) < d(last, best))) {
                best = j;
            }
        }
        t.push_back(best);
        used[static_cast<std::size_t>(best)] = 1;
    }

    // t[0] stays the start. The walk ends wherever it ends.
    bool improved = true;
    for (int pass = 0; improved && pass < 64; ++pass) {
        if (cancelled(cancel)) {
            break;
        }
        improved = false;
        // 2-opt: reverse t[i..j].
        for (int i = 1; i + 1 < n; ++i) {
            for (int j = i + 1; j < n; ++j) {
                const bool tail = j + 1 < n;
                const int before = d(t[i - 1], t[i]) +
                                   (tail ? d(t[j], t[j + 1]) : 0);
                const int after = d(t[i - 1], t[j]) +
                                  (tail ? d(t[i], t[j + 1]) : 0);
                if (after < before) {
                    std::reverse(t.begin() + i, t.begin() + j + 1);
                    improved = true;
                }
            }
        }
        // Or-opt: move a run of 1..3 stops, either way round, elsewhere.
        for (int len = 1; len <= 3; ++len) {
            for (int i = 1; i + len <= n; ++i) {
                const int s0 = t[i];
                const int s1 = t[i + len - 1];
                const int prev = t[i - 1];
                const bool has_next = i + len < n;
                const int saved =
                    d(prev, s0) +
                    (has_next ? d(s1, t[i + len]) - d(prev, t[i + len]) : 0);
                int best_gain = 0;
                int best_j = -1;
                bool best_rev = false;
                for (int j = 0; j < n; ++j) {
                    if (j >= i - 1 && j <= i + len - 1) {
                        continue;
                    }
                    const bool has_v = j + 1 < n;
                    const int u = t[j];
                    const int v = has_v ? t[j + 1] : -1;
                    const int base = has_v ? d(u, v) : 0;
                    const int fwd = d(u, s0) + (has_v ? d(s1, v) : 0) - base;
                    const int rev = d(u, s1) + (has_v ? d(s0, v) : 0) - base;
                    if (saved - fwd > best_gain) {
                        best_gain = saved - fwd;
                        best_j = j;
                        best_rev = false;
                    }
                    if (saved - rev > best_gain) {
                        best_gain = saved - rev;
                        best_j = j;
                        best_rev = true;
                    }
                }
                if (best_j < 0) {
                    continue;
                }
                std::vector<int> run(t.begin() + i, t.begin() + i + len);
                if (best_rev) {
                    std::reverse(run.begin(), run.end());
                }
                t.erase(t.begin() + i, t.begin() + i + len);
                const int at = best_j < i ? best_j + 1 : best_j + 1 - len;
                t.insert(t.begin() + at, run.begin(), run.end());
                improved = true;
            }
        }
    }
    return t;
}

std::optional<Tour> plan_tour(const NavGrid& nav, const Coverage& coverage,
                              GridPoint start_nav, int radius,
                              const Cancel* cancel) {
    const auto start = nav.nearest_open(start_nav, kSnap);
    if (!start || coverage.size() == 0) {
        return std::nullopt;
    }

    // Floor reachable from the start, in BFS order.
    const auto n = static_cast<std::size_t>(nav.width()) * nav.height();
    std::vector<std::uint8_t> reach(n, 0);
    std::vector<int> floor;
    floor.push_back(nav.index(*start));
    reach[static_cast<std::size_t>(floor[0])] = 1;
    for (std::size_t head = 0; head < floor.size(); ++head) {
        if ((head & 0xFFFF) == 0 && cancelled(cancel)) {
            return std::nullopt;
        }
        const GridPoint p = nav.point(floor[head]);
        for (const auto& d : kDirs) {
            if (!nav.can_step(p, d[0], d[1])) {
                continue;
            }
            const int j = nav.index({p.x + d[0], p.y + d[1]});
            if (reach[static_cast<std::size_t>(j)] == 0) {
                reach[static_cast<std::size_t>(j)] = 1;
                floor.push_back(j);
            }
        }
    }

    // Each cover cell stands for its reachable nav cell nearest the centre.
    const int cw = coverage.width();
    const int cn = coverage.size();
    std::vector<int> rep(static_cast<std::size_t>(cn), -1);
    std::vector<long long> rep_d(static_cast<std::size_t>(cn), LLONG_MAX);
    const auto cover_of = [&](int nav_index) {
        return coverage.cell_of(fine_from_nav(nav.point(nav_index)));
    };
    for (const int i : floor) {
        const int c = cover_of(i);
        const GridPoint centre = Coverage::centre(c % cw, c / cw);
        const long long d = dist_sq(fine_from_nav(nav.point(i)), centre);
        if (d < rep_d[static_cast<std::size_t>(c)]) {
            rep_d[static_cast<std::size_t>(c)] = d;
            rep[static_cast<std::size_t>(c)] = i;
        }
    }

    Tour tour;
    tour.reachable.assign(static_cast<std::size_t>(cn), 0);
    std::vector<std::uint8_t> need(static_cast<std::size_t>(cn), 0);
    for (int c = 0; c < cn; ++c) {
        const bool reachable = rep[static_cast<std::size_t>(c)] >= 0;
        tour.reachable[static_cast<std::size_t>(c)] = reachable ? 1 : 0;
        need[static_cast<std::size_t>(c)] =
            reachable && !coverage.covered(c) ? 1 : 0;
    }

    // Greedy set cover over the representative cells. A stop is planned to
    // see a little less than the radius, since arriving is approximate.
    const int plan_r = std::max(radius - 2 * kNavBlock, kCoverBlock / 2);
    const long long plan_sq = static_cast<long long>(plan_r) * plan_r;
    const int span = plan_r / kCoverBlock + 1;
    const int ch = coverage.height();
    const auto sees = [&](int c, auto&& fn) {
        const GridPoint v =
            fine_from_nav(nav.point(rep[static_cast<std::size_t>(c)]));
        const int cx = c % cw;
        const int cy = c / cw;
        for (int ty = std::max(0, cy - span); ty <= std::min(ch - 1, cy + span);
             ++ty) {
            for (int tx = std::max(0, cx - span);
                 tx <= std::min(cw - 1, cx + span); ++tx) {
                const int t = ty * cw + tx;
                if (need[static_cast<std::size_t>(t)] != 0 &&
                    dist_sq(v, Coverage::centre(tx, ty)) <= plan_sq) {
                    fn(t);
                }
            }
        }
    };
    const auto gain = [&](int c) {
        int g = 0;
        sees(c, [&](int) { ++g; });
        return g;
    };
    std::priority_queue<std::pair<int, int>> best;  // gain, cover cell
    for (int c = 0; c < cn; ++c) {
        if (rep[static_cast<std::size_t>(c)] >= 0) {
            if (const int g = gain(c); g > 0) {
                best.push({g, c});
            }
        }
    }
    std::vector<TourStop> stops;
    while (!best.empty()) {
        if (cancelled(cancel)) {
            return std::nullopt;
        }
        const auto [was, c] = best.top();
        best.pop();
        const int now = gain(c);
        if (now == 0) {
            continue;
        }
        if (now < was) {
            best.push({now, c});  // gains only shrink; re-rank
            continue;
        }
        TourStop stop;
        stop.nav = nav.point(rep[static_cast<std::size_t>(c)]);
        sees(c, [&](int t) { stop.targets.push_back(t); });
        for (const int t : stop.targets) {
            need[static_cast<std::size_t>(t)] = 0;
        }
        stops.push_back(std::move(stop));
    }
    if (stops.empty()) {
        return tour;
    }

    // Walking distances between stops, over the cover cells: two cells link
    // when a nav step crosses between them.
    std::vector<std::uint8_t> links(static_cast<std::size_t>(cn), 0);
    const auto link_bit = [](int dx, int dy) {
        constexpr int kBit[3][3] = {{0, 1, 2}, {3, -1, 4}, {5, 6, 7}};
        return 1 << kBit[dy + 1][dx + 1];
    };
    constexpr int kForward[4][2] = {{1, 0}, {0, 1}, {1, 1}, {1, -1}};
    for (const int i : floor) {
        const GridPoint p = nav.point(i);
        const int cp = cover_of(i);
        for (const auto& d : kForward) {
            if (!nav.can_step(p, d[0], d[1])) {
                continue;
            }
            const int cq = cover_of(nav.index({p.x + d[0], p.y + d[1]}));
            if (cq == cp) {
                continue;
            }
            const int dx = cq % cw - cp % cw;
            const int dy = cq / cw - cp / cw;
            links[static_cast<std::size_t>(cp)] |= link_bit(dx, dy);
            links[static_cast<std::size_t>(cq)] |= link_bit(-dx, -dy);
        }
    }

    const int k = static_cast<int>(stops.size()) + 1;
    std::vector<int> node_cell(static_cast<std::size_t>(k));
    node_cell[0] = cover_of(nav.index(*start));
    for (int s = 1; s < k; ++s) {
        node_cell[static_cast<std::size_t>(s)] =
            cover_of(nav.index(stops[static_cast<std::size_t>(s - 1)].nav));
    }
    std::vector<int> dmat(static_cast<std::size_t>(k) * k, kFar);
    std::vector<int> dist(static_cast<std::size_t>(cn));
    for (int a = 0; a < k; ++a) {
        if (cancelled(cancel)) {
            return std::nullopt;
        }
        std::fill(dist.begin(), dist.end(), kFar);
        MinHeap heap;
        const int src = node_cell[static_cast<std::size_t>(a)];
        dist[static_cast<std::size_t>(src)] = 0;
        heap.push({0, src});
        while (!heap.empty()) {
            const auto [dc, c] = heap.top();
            heap.pop();
            if (dc > dist[static_cast<std::size_t>(c)]) {
                continue;
            }
            const std::uint8_t mask = links[static_cast<std::size_t>(c)];
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    if ((dx == 0 && dy == 0) || (mask & link_bit(dx, dy)) == 0) {
                        continue;
                    }
                    const int q = c + dy * cw + dx;
                    const int nd =
                        dc + (dx != 0 && dy != 0 ? kDiagonal : kStraight);
                    if (nd < dist[static_cast<std::size_t>(q)]) {
                        dist[static_cast<std::size_t>(q)] = nd;
                        heap.push({nd, q});
                    }
                }
            }
        }
        for (int b = 0; b < k; ++b) {
            dmat[static_cast<std::size_t>(a) * k + b] =
                dist[static_cast<std::size_t>(node_cell[static_cast<std::size_t>(b)])];
        }
    }

    const auto order = order_open_path(dmat, k, cancel);
    if (cancelled(cancel)) {
        return std::nullopt;
    }
    tour.stops.reserve(stops.size());
    for (std::size_t i = 1; i < order.size(); ++i) {
        tour.stops.push_back(
            std::move(stops[static_cast<std::size_t>(order[i] - 1)]));
    }
    return tour;
}

}  // namespace poe::sim
