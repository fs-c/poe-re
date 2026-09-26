#include "sim/explore_plan.hpp"

#include <algorithm>
#include <cstdio>
#include <string>
#include <vector>

namespace {

struct PlanMap {
    int width = 0;
    int height = 0;
    std::vector<std::uint8_t> open;
};

int g_fails = 0;

bool plan_open(const void* ctx, int x, int y) {
    const auto* map = static_cast<const PlanMap*>(ctx);
    if (x < 0 || y < 0 || x >= map->width || y >= map->height) {
        return false;
    }
    return map->open[static_cast<std::size_t>(y * map->width + x)] != 0;
}

PlanMap make_map(int width, int height) {
    PlanMap map;
    map.width = width;
    map.height = height;
    map.open.assign(static_cast<std::size_t>(width * height), 0);
    return map;
}

void fill_rect(PlanMap* map, int x0, int y0, int x1, int y1) {
    if (x0 < 0) {
        x0 = 0;
    }
    if (y0 < 0) {
        y0 = 0;
    }
    if (x1 > map->width) {
        x1 = map->width;
    }
    if (y1 > map->height) {
        y1 = map->height;
    }
    for (int y = y0; y < y1; ++y) {
        for (int x = x0; x < x1; ++x) {
            map->open[static_cast<std::size_t>(y * map->width + x)] = 1;
        }
    }
}

void fail(const char* name, const std::string& detail) {
    std::fprintf(stderr, "FAIL %s: %s\n", name, detail.c_str());
    ++g_fails;
}

bool finish(poe::sim::TourSearch* search) {
    for (int i = 0; i < 2000; ++i) {
        if (search->ready() || search->nothing_left() || search->no_route()) {
            return search->ready();
        }
        search->step(100000);
    }
    return false;
}

int dist_sq(int ax, int ay, int bx, int by) {
    const long long dx = static_cast<long long>(ax) - bx;
    const long long dy = static_cast<long long>(ay) - by;
    return static_cast<int>(dx * dx + dy * dy);
}

bool seg_hits_cell(double ax, double ay, double bx, double by, int cx, int cy) {
    const double minx = static_cast<double>(cx);
    const double miny = static_cast<double>(cy);
    const double maxx = minx + 1.0;
    const double maxy = miny + 1.0;
    double t0 = 0.0;
    double t1 = 1.0;
    const double dx = bx - ax;
    const double dy = by - ay;
    const auto clip = [&](double p, double q) {
        if (p == 0.0) {
            return q >= 0.0;
        }
        const double t = q / p;
        if (p < 0.0) {
            if (t > t1) {
                return false;
            }
            if (t > t0) {
                t0 = t;
            }
        } else {
            if (t < t0) {
                return false;
            }
            if (t < t1) {
                t1 = t;
            }
        }
        return true;
    };
    if (!clip(-dx, ax - minx) || !clip(dx, maxx - ax) || !clip(-dy, ay - miny) ||
        !clip(dy, maxy - ay)) {
        return false;
    }
    return t0 <= t1;
}

bool center_line_hits_wall(const PlanMap& map, int x0, int y0, int x1, int y1) {
    const double ax = x0 + 0.5;
    const double ay = y0 + 0.5;
    const double bx = x1 + 0.5;
    const double by = y1 + 0.5;
    const int minx = (std::min)(x0, x1) - 1;
    const int maxx = (std::max)(x0, x1) + 1;
    const int miny = (std::min)(y0, y1) - 1;
    const int maxy = (std::max)(y0, y1) + 1;
    for (int y = miny; y <= maxy; ++y) {
        for (int x = minx; x <= maxx; ++x) {
            if (plan_open(&map, x, y)) {
                continue;
            }
            if (seg_hits_cell(ax, ay, bx, by, x, y)) {
                return true;
            }
        }
    }
    return false;
}

void test_line() {
    PlanMap map = make_map(8, 3);
    fill_rect(&map, 0, 1, 8, 2);
    map.open[static_cast<std::size_t>(1 * 8 + 4)] = 0;
    if (!poe::sim::line_walkable(0, 1, 3, 1, 0, plan_open, &map)) {
        fail("line", "open segment rejected");
    }
    if (poe::sim::line_walkable(0, 1, 7, 1, 0, plan_open, &map)) {
        fail("line", "segment crossed a wall");
    }
    PlanMap corner = make_map(2, 2);
    corner.open[0] = 1;
    corner.open[3] = 1;
    if (poe::sim::line_walkable(0, 0, 1, 1, 0, plan_open, &corner)) {
        fail("line", "diagonal cut a closed corner");
    }
}

void test_progress() {
    PlanMap map = make_map(160, 160);
    fill_rect(&map, 0, 0, 160, 160);
    std::vector<poe::sim::GridPoint> path;
    path.push_back({10, 10});
    path.push_back({10, 60});
    path.push_back({10, 110});
    path.push_back({10, 60});
    path.push_back({10, 10});
    path.push_back({90, 10});
    poe::sim::GridPoint click;
    int progress = -1;
    if (!poe::sim::choose_click(path, 0, poe::sim::GridPoint{10, 10}, 96, plan_open,
                                &map, &click, &progress)) {
        fail("progress", "no click");
        return;
    }
    if (progress != 0 || click.x != 10 || click.y != 60) {
        fail("progress", "click jumped onto the return leg (" +
                             std::to_string(click.x) + "," + std::to_string(click.y) +
                             ") progress " + std::to_string(progress));
    }
}

void test_corner() {
    PlanMap map = make_map(160, 180);
    fill_rect(&map, 16, 40, 120, 56);
    fill_rect(&map, 104, 40, 120, 160);
    std::vector<poe::sim::GridPoint> path;
    for (int x = 24; x <= 112; x += 8) {
        path.push_back({x, 48});
    }
    for (int y = 64; y <= 148; y += 8) {
        path.push_back({112, y});
    }
    poe::sim::GridPoint click;
    int progress = 0;
    if (!poe::sim::choose_click(path, 0, poe::sim::GridPoint{24, 48}, 96, plan_open,
                                &map, &click, &progress)) {
        fail("corner", "no click");
        return;
    }
    if (click.y > 56 || click.x < 48) {
        fail("corner", "click left the straight corridor (" + std::to_string(click.x) +
                           "," + std::to_string(click.y) + ")");
    }
    if (poe::sim::line_walkable(24, 48, 112, 80, 0, plan_open, &map)) {
        fail("corner", "line around the bend was accepted");
    }
}

void test_disk() {
    PlanMap map = make_map(128, 128);
    fill_rect(&map, 0, 0, 128, 128);
    poe::sim::TourSearch search;
    search.set_coverage(96);
    search.set_map(map.width, map.height, plan_open, &map);
    search.begin(nullptr, nullptr, 64, 64);
    if (search.viewpoints().empty()) {
        fail("disk", "no viewpoints");
        return;
    }
    std::vector<std::uint8_t> covered(static_cast<std::size_t>(search.cell_count()), 0);
    const auto vp = search.viewpoints().front();
    search.mark_covered(vp.at.x, vp.at.y, covered.data());
    if (!search.disk_covered(vp, covered.data(), nullptr)) {
        fail("disk", "standing on a viewpoint did not cover its disk");
    }
}

void test_fork() {
    PlanMap map = make_map(256, 448);
    fill_rect(&map, 48, 8, 64, 432);
    fill_rect(&map, 64, 160, 220, 176);
    poe::sim::TourSearch search;
    search.set_coverage(96);
    search.set_map(map.width, map.height, plan_open, &map);
    search.begin(nullptr, nullptr, 56, 24);
    if (!finish(&search)) {
        fail("fork", search.nothing_left() ? "nothing to cover"
                                           : "tour did not finish");
        return;
    }
    const auto& path = search.path();
    if (path.size() < 4) {
        fail("fork", "path too short");
        return;
    }
    int branch_i = -1;
    int far_i = -1;
    int max_x = 0;
    int max_y = 0;
    for (int i = 0; i < static_cast<int>(path.size()); ++i) {
        const auto& p = path[static_cast<std::size_t>(i)];
        if (i > 0) {
            const auto& prev = path[static_cast<std::size_t>(i - 1)];
            if (dist_sq(prev.x, prev.y, p.x, p.y) > 40 * 40) {
                fail("fork", "path jumps from (" + std::to_string(prev.x) + "," +
                                 std::to_string(prev.y) + ") to (" + std::to_string(p.x) +
                                 "," + std::to_string(p.y) + ")");
                return;
            }
        }
        if (p.x >= 120 && branch_i < 0) {
            branch_i = i;
        }
        if (p.y >= 320 && far_i < 0) {
            far_i = i;
        }
        if (p.x > max_x) {
            max_x = p.x;
        }
        if (p.y > max_y) {
            max_y = p.y;
        }
    }
    const auto& back = path.back();
    if (branch_i < 0 || far_i < 0 || branch_i >= far_i || back.y < 360 || back.x > 80) {
        fail("fork", "branch " + std::to_string(branch_i) + " far " +
                         std::to_string(far_i) + " end (" + std::to_string(back.x) + "," +
                         std::to_string(back.y) + ") max (" + std::to_string(max_x) + "," +
                         std::to_string(max_y) + ") len " + std::to_string(path.size()));
        return;
    }
    bool returned = false;
    for (int i = branch_i; i < far_i; ++i) {
        const auto& p = path[static_cast<std::size_t>(i)];
        if (p.x < 70 && p.y > 120 && p.y < 200) {
            returned = true;
            break;
        }
    }
    if (!returned) {
        fail("fork", "did not return to the junction before the long branch");
    }
}

void test_elbow() {
    PlanMap map = make_map(180, 200);
    fill_rect(&map, 20, 70, 130, 86);
    fill_rect(&map, 114, 70, 130, 180);
    std::vector<poe::sim::GridPoint> path;
    for (int x = 28; x <= 122; x += 8) {
        path.push_back({x, 78});
    }
    for (int y = 86; y <= 170; y += 8) {
        path.push_back({122, y});
    }
    poe::sim::GridPoint click;
    int progress = 0;
    if (!poe::sim::choose_click(path, 0, poe::sim::GridPoint{28, 78}, 96, plan_open,
                                &map, &click, &progress)) {
        fail("elbow", "no click");
        return;
    }
    if (click.y > 86 || center_line_hits_wall(map, 28, 78, click.x, click.y)) {
        fail("elbow", "click cuts the corner (" + std::to_string(click.x) + "," +
                          std::to_string(click.y) + ")");
    }
}

void test_elbow_open_cut() {
    // Wide corner: the diagonal from the incoming arm to a point up the
    // outgoing arm stays on open cells, which is still a straight walk into
    // the inner wall.
    PlanMap map = make_map(160, 160);
    fill_rect(&map, 0, 40, 120, 80);
    fill_rect(&map, 40, 40, 80, 150);
    std::vector<poe::sim::GridPoint> path;
    for (int x = 36; x <= 60; x += 8) {
        path.push_back({x, 72});
    }
    for (int y = 80; y <= 112; y += 8) {
        path.push_back({60, y});
    }
    poe::sim::GridPoint click;
    int progress = 0;
    if (!poe::sim::choose_click(path, 0, poe::sim::GridPoint{36, 72}, 96, plan_open,
                                &map, &click, &progress)) {
        fail("elbow-cut", "no click");
        return;
    }
    if (click.y > 76) {
        fail("elbow-cut", "click crosses the right angle (" + std::to_string(click.x) +
                              "," + std::to_string(click.y) + ")");
        return;
    }
    progress = 0;
    if (!poe::sim::choose_click(path, 3, poe::sim::GridPoint{60, 72}, 96, plan_open,
                                &map, &click, &progress)) {
        fail("elbow-cut", "no click from the corner");
        return;
    }
    if (click.y <= 72 || center_line_hits_wall(map, 60, 72, click.x, click.y)) {
        fail("elbow-cut", "corner does not turn (" + std::to_string(click.x) + "," +
                              std::to_string(click.y) + ")");
    }
}

void test_pocket() {
    PlanMap map = make_map(320, 240);
    fill_rect(&map, 40, 16, 56, 200);
    fill_rect(&map, 56, 96, 180, 112);
    fill_rect(&map, 180, 40, 300, 180);
    poe::sim::TourSearch search;
    search.set_coverage(96);
    search.set_map(map.width, map.height, plan_open, &map);
    std::vector<std::uint8_t> covered(static_cast<std::size_t>(search.cell_count()), 0);
    const int width_c = search.width_c();
    for (int cy = 0; cy < search.height_c(); ++cy) {
        for (int cx = 0; cx < width_c; ++cx) {
            const int mx = cx * poe::sim::kExploreCoarse + poe::sim::kExploreCoarse / 2;
            const int my = cy * poe::sim::kExploreCoarse + poe::sim::kExploreCoarse / 2;
            const bool in_room = mx >= 180 && mx < 300 && my >= 40 && my < 180;
            if (!in_room) {
                covered[static_cast<std::size_t>(cy * width_c + cx)] = 1;
            }
        }
    }
    search.begin(covered.data(), nullptr, 240, 110);
    if (!finish(&search)) {
        fail("pocket", search.nothing_left() ? "room produced no tour"
                                             : "tour did not finish");
        return;
    }
    for (const auto& p : search.path()) {
        if (p.x < 160 || p.x >= 310 || p.y < 30 || p.y >= 190) {
            fail("pocket", "path left the room (" + std::to_string(p.x) + "," +
                               std::to_string(p.y) + ")");
            return;
        }
    }
}

}  // namespace

int main() {
    test_line();
    test_elbow();
    test_elbow_open_cut();
    test_progress();
    test_corner();
    test_disk();
    test_fork();
    test_pocket();
    if (g_fails != 0) {
        std::fprintf(stderr, "%d failed\n", g_fails);
        return 1;
    }
    std::printf("explore plan ok\n");
    return 0;
}
