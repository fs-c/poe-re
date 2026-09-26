#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

namespace poe::sim {

// One living hostile in location cells. `life` is the life pool plus energy
// shield pool. 0 means the pool could not be read.
struct RfMob {
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t life = 0;
};

// Cell to stand on. Covers `anchor_*` (the highest life we can stand in
// range of) and `covered` monsters inside `aura` cells, counting the anchor.
struct RfStand {
    bool found = false;
    std::int32_t x = 0;
    std::int32_t y = 0;
    std::int32_t anchor_x = 0;
    std::int32_t anchor_y = 0;
    int covered = 0;
    std::int32_t life = 0;
};

// Blocked cells are replaced by an open cell within this many location cells.
inline constexpr int kRfSnapCells = 6;

// `open` null treats every cell as walkable.
// Picks a walkable cell that covers the highest life pool, then as many
// other monsters as the radius allows. Equal coverage stays on that monster.
inline RfStand pick_rf_stand(bool (*open)(const void* ctx, int x, int y),
                             const void* ctx,
                             int px,
                             int py,
                             const RfMob* mobs,
                             int count,
                             int aura_cells) {
    RfStand none;
    if (mobs == nullptr || count <= 0 || aura_cells < 1) {
        return none;
    }

    const auto dist_sq = [](int ax, int ay, int bx, int by) {
        const long long dx = static_cast<long long>(ax) - bx;
        const long long dy = static_cast<long long>(ay) - by;
        const long long s = dx * dx + dy * dy;
        if (s > 0x7fffffffLL) {
            return 0x7fffffff;
        }
        return static_cast<int>(s);
    };
    const auto is_open = [&](int x, int y) {
        return open == nullptr || open(ctx, x, y);
    };
    const auto life_rank = [](std::int32_t life) {
        return life > 0 ? life : std::int32_t{-1};
    };

    std::vector<RfMob> sorted(mobs, mobs + count);
    std::sort(sorted.begin(), sorted.end(), [&](const RfMob& a, const RfMob& b) {
        const std::int32_t ra = life_rank(a.life);
        const std::int32_t rb = life_rank(b.life);
        if (ra != rb) {
            return ra > rb;
        }
        return dist_sq(a.x, a.y, px, py) < dist_sq(b.x, b.y, px, py);
    });

    const int aura_sq = aura_cells * aura_cells;
    const int reach = aura_cells * 2;
    const int reach_sq = reach * reach;
    const int tries = count < 8 ? count : 8;

    for (int anchor_i = 0; anchor_i < tries; ++anchor_i) {
        std::vector<RfMob> group;
        group.push_back(sorted[static_cast<std::size_t>(anchor_i)]);
        const int ax = group[0].x;
        const int ay = group[0].y;
        for (int i = 0; i < count; ++i) {
            if (i == anchor_i) {
                continue;
            }
            const RfMob& mob = sorted[static_cast<std::size_t>(i)];
            if (dist_sq(mob.x, mob.y, ax, ay) <= reach_sq) {
                group.push_back(mob);
            }
        }
        if (group.size() > 65) {
            std::partial_sort(
                group.begin() + 1, group.begin() + 65, group.end(),
                [&](const RfMob& a, const RfMob& b) {
                    return dist_sq(a.x, a.y, ax, ay) <
                           dist_sq(b.x, b.y, ax, ay);
                });
            group.resize(65);
        }

        struct Score {
            int covered = -1;
            int anchor_sq = 0x7fffffff;
            long long life_sum = -1;
            int player_sq = 0x7fffffff;
            int x = 0;
            int y = 0;

            [[nodiscard]] bool better_than(const Score& o) const {
                if (covered != o.covered) {
                    return covered > o.covered;
                }
                if (anchor_sq != o.anchor_sq) {
                    return anchor_sq < o.anchor_sq;
                }
                if (life_sum != o.life_sum) {
                    return life_sum > o.life_sum;
                }
                return player_sq < o.player_sq;
            }
        };
        Score best;

        const auto nearest_open = [&](int x, int y, int* ox, int* oy) {
            if (is_open(x, y)) {
                *ox = x;
                *oy = y;
                return true;
            }
            bool found = false;
            int best_d = 0x7fffffff;
            const int snap = kRfSnapCells;
            const int snap_sq = snap * snap;
            for (int dy = -snap; dy <= snap; ++dy) {
                for (int dx = -snap; dx <= snap; ++dx) {
                    if (dist_sq(dx, dy, 0, 0) > snap_sq) {
                        continue;
                    }
                    const int cx = x + dx;
                    const int cy = y + dy;
                    if (!is_open(cx, cy)) {
                        continue;
                    }
                    const int d = dist_sq(dx, dy, 0, 0);
                    if (!found || d < best_d) {
                        found = true;
                        best_d = d;
                        *ox = cx;
                        *oy = cy;
                    }
                }
            }
            return found;
        };

        const auto consider = [&](int x, int y) {
            if (dist_sq(x, y, ax, ay) > aura_sq) {
                if (x < ax) {
                    ++x;
                } else if (x > ax) {
                    --x;
                }
                if (y < ay) {
                    ++y;
                } else if (y > ay) {
                    --y;
                }
            }
            int ox = 0;
            int oy = 0;
            if (!nearest_open(x, y, &ox, &oy)) {
                return;
            }
            const int anchor_sq = dist_sq(ox, oy, ax, ay);
            if (anchor_sq > aura_sq) {
                return;
            }
            int covered = 0;
            long long life_sum = 0;
            for (const RfMob& mob : group) {
                if (dist_sq(ox, oy, mob.x, mob.y) > aura_sq) {
                    continue;
                }
                ++covered;
                if (mob.life > 0) {
                    life_sum += mob.life;
                }
            }
            Score score;
            score.covered = covered;
            score.anchor_sq = anchor_sq;
            score.life_sum = life_sum;
            score.player_sq = dist_sq(ox, oy, px, py);
            score.x = ox;
            score.y = oy;
            if (score.better_than(best)) {
                best = score;
            }
        };

        consider(ax, ay);
        consider(px, py);
        for (std::size_t i = 1; i < group.size(); ++i) {
            const RfMob& mob = group[i];
            consider(mob.x, mob.y);
            // Closest point to the anchor that still burns this monster.
            // A boundary center can cover more of the pack and wins on count.
            const double dx = static_cast<double>(mob.x - ax);
            const double dy = static_cast<double>(mob.y - ay);
            const double d2 = dx * dx + dy * dy;
            const double d = std::sqrt(d2);
            const double radius = static_cast<double>(aura_cells);
            if (d < 1.0 || d > radius * 2.0) {
                continue;
            }
            const double need = d - radius;
            if (need > 0.0) {
                const double t = need / d;
                consider(static_cast<int>(std::lround(ax + dx * t)),
                         static_cast<int>(std::lround(ay + dy * t)));
            }
            const double half = d * 0.5;
            const double h2 = radius * radius - half * half;
            if (h2 < 0.0) {
                continue;
            }
            const double h = std::sqrt(h2);
            const double mx = (static_cast<double>(ax) + mob.x) * 0.5;
            const double my = (static_cast<double>(ay) + mob.y) * 0.5;
            const double ux = -dy / d;
            const double uy = dx / d;
            consider(static_cast<int>(std::lround(mx + ux * h)),
                     static_cast<int>(std::lround(my + uy * h)));
            consider(static_cast<int>(std::lround(mx - ux * h)),
                     static_cast<int>(std::lround(my - uy * h)));
        }

        if (best.covered < 1) {
            continue;
        }
        RfStand stand;
        stand.found = true;
        stand.x = best.x;
        stand.y = best.y;
        stand.anchor_x = ax;
        stand.anchor_y = ay;
        stand.covered = best.covered;
        stand.life = group[0].life;
        return stand;
    }
    return none;
}

}  // namespace poe::sim
