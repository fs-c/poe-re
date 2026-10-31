#include "sim/explore_plan.hpp"

#include <algorithm>
#include <atomic>
#include <climits>
#include <cmath>
#include <cstdlib>
#include <functional>
#include <queue>
#include <thread>
#include <utility>

namespace poe::sim {
namespace {

// A* step costs, in tenths of a location cell. A step onto a block
// `kClearCap - clearance` short of full clearance pays kWallCost per missing
// ring.
constexpr int kStraight = 10;
constexpr int kDiagonal = 14;
constexpr int kWallCost = 6 * kNavBlock;
// Location cells an endpoint may snap to reach open floor; an objective's
// stop, to stand by it.
constexpr int kSnap = 32;
constexpr int kObjectiveSnap = 8;
// Location cells a DistanceField looks up a point by: a monster, an item or a
// chest stands on floor or right by it.
constexpr int kFieldSnap = 8;
// Larger than any real walking distance, small enough to add without overflow.
constexpr int kFar = 1 << 28;
// straighten: path points a stretch may span, seconds per corner, and seconds
// per ring of clearance a stretch is short of somewhere along it.
constexpr std::size_t kStretchWindow = 96;
constexpr float kCornerTime = 0.03f;
constexpr float kWallTime = 0.06f;

// Cells in a block. Each takes a 4-bit label; a block holds at most 8 pieces
// (a checkerboard).
constexpr int kCells = kNavBlock * kNavBlock;
static_assert(kCells * 4 == 64);
constexpr unsigned kAllFloor = (1u << kCells) - 1;

// Bucket-queue slots; a link between nodes of neighbouring blocks costs less
// (at most 2 * kNavBlock - 1 cells either way, so 98 at 4 cells).
constexpr std::size_t kBuckets = 128;
static_assert(kStraight * (2 * kNavBlock - 1) +
                  (kDiagonal - kStraight) * (2 * kNavBlock - 1) <
              static_cast<int>(kBuckets));

// Orthogonal first.
constexpr int kDirs[8][2] = {{1, 0},  {-1, 0}, {0, 1},  {0, -1},
                             {1, 1},  {1, -1}, {-1, 1}, {-1, -1}};

bool cancelled(const Cancel* cancel) {
    return cancel != nullptr && cancel->load(std::memory_order_relaxed);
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

// Dijkstra from node `src` by octile length (no wall cost), with a bucket
// queue: a link costs less than kBuckets, so the live distances span fewer
// than that many values. `dist` comes in kFar everywhere and leaves with every
// node reached; `parent` (if set) with the node each was reached from.
// `settled(node)` hears each node as its distance is final and returns false
// to end the search; so does reaching `max_cost`. `buckets` (kBuckets of
// them, empty) is scratch space. Returns the nodes it reached.
template <typename Settled>
std::vector<int> flood(const NavGrid& nav, int src, int max_cost, std::vector<int>& dist,
                       std::vector<int>* parent, std::vector<std::vector<int>>& buckets,
                       Settled&& settled) {
    std::vector<int> reached{src};
    std::size_t queued = 1;
    dist[static_cast<std::size_t>(src)] = 0;
    if (parent != nullptr) {
        (*parent)[static_cast<std::size_t>(src)] = -1;
    }
    buckets[0].push_back(src);
    int links[NavGrid::kMaxLinks];
    bool go = true;
    for (int dc = 0; go && queued > 0 && dc <= max_cost; ++dc) {
        auto& bucket = buckets[static_cast<std::size_t>(dc) % kBuckets];
        for (std::size_t h = 0; go && h < bucket.size(); ++h) {
            const int i = bucket[h];
            --queued;
            if (dc > dist[static_cast<std::size_t>(i)]) {
                continue;
            }
            go = settled(i);
            const GridPoint p = nav.node_point(i);
            const int m = nav.links(i, links);
            for (int e = 0; e < m; ++e) {
                const int j = links[e];
                const int nd = dc + octile(p, nav.node_point(j));
                if (nd < dist[static_cast<std::size_t>(j)]) {
                    if (dist[static_cast<std::size_t>(j)] == kFar) {
                        reached.push_back(j);
                    }
                    dist[static_cast<std::size_t>(j)] = nd;
                    if (parent != nullptr) {
                        (*parent)[static_cast<std::size_t>(j)] = i;
                    }
                    buckets[static_cast<std::size_t>(nd) % kBuckets].push_back(j);
                    ++queued;
                }
            }
        }
        bucket.clear();
    }
    for (auto& bucket : buckets) {
        bucket.clear();
    }
    return reached;
}

}  // namespace

NavGrid NavGrid::build(int fine_w, int fine_h, FineOpenFn open,
                       const void* ctx, const Cancel* cancel) {
    if (fine_w <= 0 || fine_h <= 0) {
        return {};
    }
    NavGrid nav;
    const int bw = (fine_w + kNavBlock - 1) / kNavBlock;
    const int bh = (fine_h + kNavBlock - 1) / kNavBlock;
    const auto blocks = static_cast<std::size_t>(bw) * bh;
    nav.labels_.assign(blocks, 0);
    nav.first_.assign(blocks, 0);
    nav.clear_.assign(blocks, 0);
    for (int by = 0; by < bh; ++by) {
        if (cancelled(cancel)) {
            return {};
        }
        for (int bx = 0; bx < bw; ++bx) {
            const auto b = static_cast<std::size_t>(by) * bw + bx;
            unsigned floor = 0;
            for (int c = 0; c < kCells; ++c) {
                const int x = bx * kNavBlock + c % kNavBlock;
                const int y = by * kNavBlock + c / kNavBlock;
                if (x < fine_w && y < fine_h && open(ctx, x, y)) {
                    floor |= 1u << c;
                }
            }
            nav.first_[b] = static_cast<std::uint32_t>(nav.spot_.size());
            nav.clear_[b] = floor == kAllFloor ? kClearCap : 0;

            // Label the 4-connected pieces. A diagonal step needs both side
            // cells open, so it never joins what orthogonal steps do not.
            std::uint64_t labels = 0;
            const auto labelled = [&](int c) {
                return (labels >> (4 * c) & 0xF) != 0;
            };
            int label = 0;
            for (int seed = 0; seed < kCells; ++seed) {
                if ((floor >> seed & 1) == 0 || labelled(seed)) {
                    continue;
                }
                ++label;
                int stack[kCells];
                int top = 0;
                stack[top++] = seed;
                labels |= static_cast<std::uint64_t>(label) << (4 * seed);
                // The piece's cell nearest the block centre.
                int spot = seed;
                int spot_d = INT_MAX;
                while (top > 0) {
                    const int c = stack[--top];
                    const int fx = c % kNavBlock;
                    const int fy = c / kNavBlock;
                    const int ox = 2 * fx - (kNavBlock - 1);
                    const int oy = 2 * fy - (kNavBlock - 1);
                    if (ox * ox + oy * oy < spot_d) {
                        spot_d = ox * ox + oy * oy;
                        spot = c;
                    }
                    for (int d = 0; d < 4; ++d) {
                        const int nx = fx + kDirs[d][0];
                        const int ny = fy + kDirs[d][1];
                        const int q = ny * kNavBlock + nx;
                        if (nx < 0 || ny < 0 || nx >= kNavBlock ||
                            ny >= kNavBlock || (floor >> q & 1) == 0 ||
                            labelled(q)) {
                            continue;
                        }
                        labels |= static_cast<std::uint64_t>(label) << (4 * q);
                        stack[top++] = q;
                    }
                }
                nav.block_.push_back(static_cast<std::uint32_t>(b));
                nav.spot_.push_back(static_cast<std::uint8_t>(spot));
            }
            nav.labels_[b] = labels;
        }
    }

    // Clearance, one ring per pass: an all-floor block next to a block of
    // value v-1 (or the edge, for v = 1) gets v.
    std::vector<std::uint8_t>& clear = nav.clear_;
    std::vector<int> ring;
    for (int v = 1; v < kClearCap; ++v) {
        if (cancelled(cancel)) {
            return {};
        }
        ring.clear();
        for (int y = 0; y < bh; ++y) {
            for (int x = 0; x < bw; ++x) {
                const auto i = static_cast<std::size_t>(y) * bw + x;
                if (clear[i] != kClearCap) {
                    continue;
                }
                for (const auto& d : kDirs) {
                    const int nx = x + d[0];
                    const int ny = y + d[1];
                    const bool edge = nx < 0 || ny < 0 || nx >= bw || ny >= bh;
                    if (edge ? v == 1
                             : clear[static_cast<std::size_t>(ny) * bw + nx] ==
                                   v - 1) {
                        ring.push_back(static_cast<int>(i));
                        break;
                    }
                }
            }
        }
        for (const int i : ring) {
            clear[static_cast<std::size_t>(i)] = static_cast<std::uint8_t>(v);
        }
    }

    nav.w_ = fine_w;
    nav.h_ = fine_h;
    nav.bw_ = bw;
    nav.bh_ = bh;
    return nav;
}

int NavGrid::label(GridPoint p) const {
    if (p.x < 0 || p.y < 0 || p.x >= w_ || p.y >= h_) {
        return 0;
    }
    const auto b =
        static_cast<std::size_t>(p.y / kNavBlock) * bw_ + p.x / kNavBlock;
    const int c = (p.y % kNavBlock) * kNavBlock + p.x % kNavBlock;
    return static_cast<int>(labels_[b] >> (4 * c) & 0xF);
}

int NavGrid::node_at(GridPoint p) const {
    const int l = label(p);
    if (l == 0) {
        return -1;
    }
    const auto b =
        static_cast<std::size_t>(p.y / kNavBlock) * bw_ + p.x / kNavBlock;
    return static_cast<int>(first_[b]) + l - 1;
}

GridPoint NavGrid::block_of(int node) const {
    const int b = static_cast<int>(block_[static_cast<std::size_t>(node)]);
    return {b % bw_, b / bw_};
}

GridPoint NavGrid::node_point(int node) const {
    const GridPoint blk = block_of(node);
    const int s = spot_[static_cast<std::size_t>(node)];
    return {blk.x * kNavBlock + s % kNavBlock,
            blk.y * kNavBlock + s / kNavBlock};
}

int NavGrid::clearance(GridPoint p) const {
    if (p.x < 0 || p.y < 0 || p.x >= w_ || p.y >= h_) {
        return 0;
    }
    return clear_[static_cast<std::size_t>(p.y / kNavBlock) * bw_ +
                  p.x / kNavBlock];
}

int NavGrid::links(int node, int* out) const {
    // Steps out of the block from the node's edge cells: straight across a
    // side, diagonal only at a corner. A diagonal step across a side has an
    // open side cell, which makes the same link straight. Per side a node
    // meets at most 2 pieces of the next block, per corner 1.
    constexpr int kLast = kNavBlock - 1;
    const auto cell = [](std::uint64_t labels, int fx, int fy) {
        return static_cast<int>(labels >> (4 * (fy * kNavBlock + fx)) & 0xF);
    };
    const GridPoint blk = block_of(node);
    // The block dx, dy away, or -1 off the grid, and its labels.
    const auto block = [&](int dx, int dy) {
        const int x = blk.x + dx;
        const int y = blk.y + dy;
        return x < 0 || y < 0 || x >= bw_ || y >= bh_ ? -1 : y * bw_ + x;
    };
    const auto labels_of = [&](int b) {
        return b < 0 ? std::uint64_t{0} : labels_[static_cast<std::size_t>(b)];
    };
    const std::uint64_t mine = labels_[block_[static_cast<std::size_t>(node)]];
    const int spot = spot_[static_cast<std::size_t>(node)];
    const int own = cell(mine, spot % kNavBlock, spot / kNavBlock);
    int n = 0;
    const auto add = [&](int b, int l) {
        if (l == 0) {
            return;
        }
        const int other =
            static_cast<int>(first_[static_cast<std::size_t>(b)]) + l - 1;
        if (std::find(out, out + n, other) == out + n) {
            out[n++] = other;
        }
    };

    const int east = block(1, 0);
    const int west = block(-1, 0);
    const int south = block(0, 1);
    const int north = block(0, -1);
    const std::uint64_t le = labels_of(east);
    const std::uint64_t lw = labels_of(west);
    const std::uint64_t ls = labels_of(south);
    const std::uint64_t ln = labels_of(north);
    for (int i = 0; i < kNavBlock; ++i) {
        if (cell(mine, kLast, i) == own) {
            add(east, cell(le, 0, i));
        }
        if (cell(mine, 0, i) == own) {
            add(west, cell(lw, kLast, i));
        }
        if (cell(mine, i, kLast) == own) {
            add(south, cell(ls, i, 0));
        }
        if (cell(mine, i, 0) == own) {
            add(north, cell(ln, i, kLast));
        }
    }
    // From corner (ax, ay) to the facing corner (cx, cy) of the diagonal
    // block, past the side cells in the blocks beside it.
    const auto corner = [&](int dx, int dy, std::uint64_t side_x,
                            std::uint64_t side_y) {
        const int ax = dx > 0 ? kLast : 0;
        const int ay = dy > 0 ? kLast : 0;
        const int cx = kLast - ax;
        const int cy = kLast - ay;
        if (cell(mine, ax, ay) == own && cell(side_x, cx, ay) != 0 &&
            cell(side_y, ax, cy) != 0) {
            const int d = block(dx, dy);
            add(d, cell(labels_of(d), cx, cy));
        }
    };
    corner(1, 1, le, ls);
    corner(1, -1, le, ln);
    corner(-1, 1, lw, ls);
    corner(-1, -1, lw, ln);
    return n;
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
                                 GridPoint to, const Cancel* cancel,
                                 float max_len) {
    const auto start = nav.nearest_open(from, kSnap);
    const auto goal = nav.nearest_open(to, kSnap);
    if (!start || !goal) {
        return {};
    }
    const auto n = static_cast<std::size_t>(nav.nodes());
    std::vector<int> cost(n, INT_MAX);
    std::vector<int> parent(n, -1);
    const int s = nav.node_at(*start);
    const int g = nav.node_at(*goal);
    const GridPoint gp = nav.node_point(g);
    cost[static_cast<std::size_t>(s)] = 0;
    // Wall costs at most triple a step, so no path within `max_len` costs
    // more than this.
    const int max_cost =
        max_len > 0.0f ? static_cast<int>(3.0f * max_len * kStraight) : INT_MAX;
    MinHeap heap;
    heap.push({octile(nav.node_point(s), gp), s});
    int links[NavGrid::kMaxLinks];
    int pops = 0;
    while (!heap.empty()) {
        const auto [f, i] = heap.top();
        heap.pop();
        if (i == g || f > max_cost) {
            break;
        }
        const GridPoint p = nav.node_point(i);
        const int here = cost[static_cast<std::size_t>(i)];
        if (f - octile(p, gp) > here) {
            continue;  // stale entry
        }
        if ((++pops & 0xFFF) == 0 && cancelled(cancel)) {
            return {};
        }
        const int k = nav.links(i, links);
        for (int e = 0; e < k; ++e) {
            const int j = links[e];
            const GridPoint q = nav.node_point(j);
            const int step =
                octile(p, q) +
                (NavGrid::kClearCap - nav.clearance(q)) * kWallCost;
            if (here + step < cost[static_cast<std::size_t>(j)]) {
                cost[static_cast<std::size_t>(j)] = here + step;
                parent[static_cast<std::size_t>(j)] = i;
                heap.push({here + step + octile(q, gp), j});
            }
        }
    }
    if (cost[static_cast<std::size_t>(g)] == INT_MAX) {
        return {};
    }
    std::vector<GridPoint> path;
    for (int i = g; i != -1; i = parent[static_cast<std::size_t>(i)]) {
        path.push_back(nav.node_point(i));
    }
    std::reverse(path.begin(), path.end());
    return path;
}

std::vector<GridPoint> straighten(const NavGrid& nav,
                                  const std::vector<GridPoint>& path,
                                  const MoveModel& model,
                                  const Cancel* cancel) {
    const std::size_t n = path.size();
    if (n < 3) {
        return path;
    }
    // Least clearance at the blocks a stretch passes, sampled a block apart.
    const auto clearance = [&](GridPoint a, GridPoint b) {
        const double len = std::sqrt(static_cast<double>(dist_sq(a, b)));
        const int steps = std::max(1, static_cast<int>(len / kNavBlock));
        int least = NavGrid::kClearCap;
        for (int s = 0; s <= steps && least > 0; ++s) {
            const double t = static_cast<double>(s) / steps;
            const GridPoint p{static_cast<int>(std::lround(a.x + (b.x - a.x) * t)),
                              static_cast<int>(std::lround(a.y + (b.y - a.y) * t))};
            least = std::min(least, nav.clearance(p));
        }
        return least;
    };
    std::vector<float> best(n, 1e30f);
    std::vector<std::size_t> from(n, 0);
    best[0] = 0.0f;
    for (std::size_t j = 1; j < n; ++j) {
        if ((j & 0x3F) == 0 && cancelled(cancel)) {
            return {};
        }
        const std::size_t lo = j > kStretchWindow ? j - kStretchWindow : 0;
        for (std::size_t i = j; i-- > lo;) {
            if (best[i] >= best[j]) {
                continue;
            }
            // Neighbouring points are linked, so i = j - 1 is always open.
            if (i + 1 < j && !nav.line_open(path[i], path[j])) {
                continue;
            }
            const float len =
                static_cast<float>(std::sqrt(static_cast<double>(dist_sq(path[i], path[j]))));
            const float t = best[i] + model.time(len) + kCornerTime +
                            kWallTime * static_cast<float>(
                                NavGrid::kClearCap - clearance(path[i], path[j]));
            if (t < best[j]) {
                best[j] = t;
                from[j] = i;
            }
        }
    }
    std::vector<std::size_t> corners;
    for (std::size_t j = n - 1; j != 0; j = from[j]) {
        corners.push_back(j);
    }
    corners.push_back(0);
    std::reverse(corners.begin(), corners.end());

    std::vector<GridPoint> out;
    out.push_back(path[0]);
    for (std::size_t c = 1; c < corners.size(); ++c) {
        const GridPoint a = path[corners[c - 1]];
        const GridPoint b = path[corners[c]];
        const double len = std::sqrt(static_cast<double>(dist_sq(a, b)));
        const int steps = std::max(1, static_cast<int>(len / kStretchStep));
        for (int s = 1; s < steps; ++s) {
            const double t = static_cast<double>(s) / steps;
            out.push_back({static_cast<int>(std::lround(a.x + (b.x - a.x) * t)),
                           static_cast<int>(std::lround(a.y + (b.y - a.y) * t))});
        }
        out.push_back(b);
    }
    return out;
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

void Coverage::mark(int cell) {
    cells_[static_cast<std::size_t>(cell)] = 1;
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
                              GridPoint start, int radius,
                              const MoveModel& model,
                              const std::vector<Objective>& objectives,
                              std::optional<GridPoint> end, const Cancel* cancel) {
    const auto start_open = nav.nearest_open(start, kSnap);
    if (!start_open || coverage.size() == 0) {
        return std::nullopt;
    }
    const int start_node = nav.node_at(*start_open);

    // Nodes reachable from the start, in BFS order.
    std::vector<std::uint8_t> reach(static_cast<std::size_t>(nav.nodes()), 0);
    std::vector<int> floor;
    floor.push_back(start_node);
    reach[static_cast<std::size_t>(start_node)] = 1;
    int links[NavGrid::kMaxLinks];
    for (std::size_t head = 0; head < floor.size(); ++head) {
        if ((head & 0xFFFF) == 0 && cancelled(cancel)) {
            return std::nullopt;
        }
        const int k = nav.links(floor[head], links);
        for (int e = 0; e < k; ++e) {
            const int j = links[e];
            if (reach[static_cast<std::size_t>(j)] == 0) {
                reach[static_cast<std::size_t>(j)] = 1;
                floor.push_back(j);
            }
        }
    }

    // Each cover cell stands for its reachable node nearest the centre.
    const int cw = coverage.width();
    const int cn = coverage.size();
    std::vector<int> rep(static_cast<std::size_t>(cn), -1);
    std::vector<long long> rep_d(static_cast<std::size_t>(cn), LLONG_MAX);
    const auto cover_of = [&](int node) {
        return coverage.cell_of(nav.node_point(node));
    };
    for (const int i : floor) {
        const int c = cover_of(i);
        const GridPoint centre = Coverage::centre(c % cw, c / cw);
        const long long d = dist_sq(nav.node_point(i), centre);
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
            reachable && !coverage.covered(c) && !end ? 1 : 0;
    }
    std::optional<GridPoint> end_open;
    if (end) {
        end_open = nav.nearest_open(*end, kSnap);
        if (!end_open || reach[static_cast<std::size_t>(nav.node_at(*end_open))] == 0) {
            return tour;  // no way there
        }
    }

    // Greedy set cover over the representative cells. A stop is planned to
    // see a little less than the radius, since arriving is approximate.
    const int plan_r = std::max(radius - 2 * kNavBlock, kCoverBlock / 2);
    const long long plan_sq = static_cast<long long>(plan_r) * plan_r;
    const int span = plan_r / kCoverBlock + 1;
    const int ch = coverage.height();
    const auto sees = [&](int c, auto&& fn) {
        const GridPoint v = nav.node_point(rep[static_cast<std::size_t>(c)]);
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
        stop.at = nav.node_point(rep[static_cast<std::size_t>(c)]);
        sees(c, [&](int t) { stop.targets.push_back(t); });
        for (const int t : stop.targets) {
            need[static_cast<std::size_t>(t)] = 0;
        }
        stops.push_back(std::move(stop));
    }
    for (const auto& o : objectives) {
        const auto open = nav.nearest_open(o.at, kObjectiveSnap);
        if (open && reach[static_cast<std::size_t>(nav.node_at(*open))] != 0) {
            stops.push_back({*open, {}, o});
        }
    }
    if (end_open) {
        stops.push_back({*end_open, {}, {}});
    }
    if (stops.empty()) {
        return tour;
    }

    // Time between stops, in milliseconds. The graph distances are symmetric,
    // so stop a searches (a Dijkstra over the node graph, ended once every
    // later stop is settled) only for the stops after it. The searches are
    // independent and run in parallel.
    const int k = static_cast<int>(stops.size()) + 1;
    std::vector<int> stop_node(static_cast<std::size_t>(k));
    stop_node[0] = start_node;
    for (int s = 1; s < k; ++s) {
        stop_node[static_cast<std::size_t>(s)] =
            nav.node_at(stops[static_cast<std::size_t>(s - 1)].at);
    }
    std::vector<int> dmat(static_cast<std::size_t>(k) * k, kFar);
    const auto search = [&](int a, std::vector<int>& dist,
                            std::vector<std::vector<int>>& buckets,
                            std::vector<std::uint8_t>& wanted) {
        std::fill(dist.begin(), dist.end(), kFar);
        int unsettled = 0;
        for (int b = a + 1; b < k; ++b) {
            auto& w = wanted[static_cast<std::size_t>(
                stop_node[static_cast<std::size_t>(b)])];
            unsettled += w == 0;
            w = 1;
        }
        if (unsettled > 0) {
            flood(nav, stop_node[static_cast<std::size_t>(a)], kFar, dist, nullptr,
                  buckets, [&](int i) {
                      unsettled -= wanted[static_cast<std::size_t>(i)];
                      return unsettled > 0;
                  });
        }
        for (int b = a + 1; b < k; ++b) {
            const int node = stop_node[static_cast<std::size_t>(b)];
            wanted[static_cast<std::size_t>(node)] = 0;
            const int d = dist[static_cast<std::size_t>(node)];
            const int t = d >= kFar
                              ? kFar
                              : static_cast<int>(std::lround(
                                    1000.0f * model.time(static_cast<float>(d) /
                                                         kStraight)));
            dmat[static_cast<std::size_t>(a) * k + b] = t;
            dmat[static_cast<std::size_t>(b) * k + a] = t;
        }
    };
    for (int a = 0; a < k; ++a) {
        dmat[static_cast<std::size_t>(a) * k + a] = 0;
    }
    std::atomic<int> next{0};
    const auto work = [&] {
        std::vector<int> dist(static_cast<std::size_t>(nav.nodes()));
        std::vector<std::vector<int>> buckets(kBuckets);
        std::vector<std::uint8_t> wanted(static_cast<std::size_t>(nav.nodes()), 0);
        for (int a = next++; a < k - 1; a = next++) {
            if (cancelled(cancel)) {
                return;
            }
            search(a, dist, buckets, wanted);
        }
    };
    const int workers = std::clamp(
        static_cast<int>(std::thread::hardware_concurrency()), 1, 8);
    std::vector<std::thread> pool;
    for (int w = 1; w < workers; ++w) {
        pool.emplace_back(work);
    }
    work();
    for (auto& t : pool) {
        t.join();
    }
    if (cancelled(cancel)) {
        return std::nullopt;
    }
    if (end) {
        // The walk ends at the end stop (the last): going on from it costs as
        // much again as getting to it from anywhere, more than any walk.
        for (int a = 0; a < k - 1; ++a) {
            dmat[static_cast<std::size_t>(a) * k + (k - 1)] += kFar / 2;
            dmat[static_cast<std::size_t>(k - 1) * k + a] += kFar / 2;
        }
    }

    auto order = order_open_path(dmat, k, cancel);
    if (cancelled(cancel)) {
        return std::nullopt;
    }
    // Objectives not worth the time their stop adds, the worst first.
    for (;;) {
        std::size_t worst = 0;
        double worst_over = 0.0;
        for (std::size_t i = 1; i < order.size(); ++i) {
            const Objective& o = stops[static_cast<std::size_t>(order[i] - 1)].objective;
            if (o.id == 0) {
                continue;
            }
            const auto d = [&](int a, int b) {
                return static_cast<double>(dmat[static_cast<std::size_t>(a) * k + b]);
            };
            const double added_ms =
                d(order[i - 1], order[i]) +
                (i + 1 < order.size() ? d(order[i], order[i + 1]) - d(order[i - 1], order[i + 1])
                                      : 0.0);
            if (const double over = added_ms / 1000.0 - o.worth; over > worst_over) {
                worst_over = over;
                worst = i;
            }
        }
        if (worst == 0) {
            break;
        }
        order.erase(order.begin() + static_cast<std::ptrdiff_t>(worst));
    }
    tour.stops.reserve(stops.size());
    tour.legs.reserve(stops.size());
    GridPoint at = start;
    for (std::size_t i = 1; i < order.size(); ++i) {
        tour.stops.push_back(
            std::move(stops[static_cast<std::size_t>(order[i] - 1)]));
        tour.legs.push_back(straighten(
            nav, find_path(nav, at, tour.stops.back().at, cancel), model, cancel));
        if (cancelled(cancel)) {
            return std::nullopt;
        }
        at = tour.stops.back().at;
    }
    return tour;
}

void DistanceField::build(std::shared_ptr<const NavGrid> nav, GridPoint from,
                          float max_len) {
    const auto n = static_cast<std::size_t>(nav ? nav->nodes() : 0);
    if (nav != nav_ || dist_.size() != n) {
        dist_.assign(n, kFar);
        parent_.assign(n, -1);
        reached_.clear();
    }
    for (const int i : reached_) {
        dist_[static_cast<std::size_t>(i)] = kFar;
    }
    reached_.clear();
    nav_ = std::move(nav);
    origin_ = from;
    built_ = false;
    if (!nav_) {
        return;
    }
    const auto start = nav_->nearest_open(from, kSnap);
    if (!start) {
        return;
    }
    if (buckets_.size() != kBuckets) {
        buckets_.resize(kBuckets);
    }
    reached_ = flood(*nav_, nav_->node_at(*start),
                     static_cast<int>(max_len * kStraight), dist_, &parent_, buckets_,
                     [](int) { return true; });
    built_ = true;
}

int DistanceField::node(GridPoint p) const {
    if (!built_) {
        return -1;
    }
    const auto open = nav_->nearest_open(p, kFieldSnap);
    if (!open) {
        return -1;
    }
    const int i = nav_->node_at(*open);
    return dist_[static_cast<std::size_t>(i)] < kFar ? i : -1;
}

std::optional<float> DistanceField::to(GridPoint p) const {
    const int i = node(p);
    if (i < 0) {
        return std::nullopt;
    }
    // Node points are a block apart: on a straight line the distance itself,
    // else the way between the nodes plus the bits from and to them.
    if (nav_->line_open(origin_, p)) {
        return dist(origin_, p);
    }
    return static_cast<float>(dist_[static_cast<std::size_t>(i)]) / kStraight +
           dist(nav_->node_point(i), p) + dist(origin_, nav_->node_point(reached_.front()));
}

std::vector<GridPoint> DistanceField::path(GridPoint p) const {
    std::vector<GridPoint> out;
    for (int i = node(p); i >= 0; i = parent_[static_cast<std::size_t>(i)]) {
        out.push_back(nav_->node_point(i));
    }
    std::reverse(out.begin(), out.end());
    return out;
}

Insertion cheapest_insertion(const std::vector<TourStop>& stops, std::size_t from,
                             GridPoint pos, GridPoint at, bool past_last) {
    Insertion best;
    GridPoint prev = pos;
    const std::size_t last = past_last || stops.empty() ? stops.size() : stops.size() - 1;
    for (std::size_t i = from; i <= last; ++i) {
        const float cost = i < stops.size() ? dist(prev, at) + dist(at, stops[i].at) -
                                                  dist(prev, stops[i].at)
                                            : dist(prev, at);
        if (i == from || cost < best.cells) {
            best = {i, cost};
        }
        if (i < stops.size()) {
            prev = stops[i].at;
        }
    }
    return best;
}

}  // namespace poe::sim
