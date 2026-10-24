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

bool plan_open(const void* ctx, int x, int y);

bool plan_all(poe::sim::ExploreMap& search, const std::uint8_t* covered, int x, int y,
              const PlanMap& map) {
    search.begin(covered, x, y, plan_open, &map);
    for (int i = 0; i < 200000 && search.searching(); ++i) {
        search.step(48, plan_open, &map);
    }
    return !search.searching();
}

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

// Closed cells the center-line touches, ignoring the cell the segment starts in.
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
            if (x == x0 && y == y0) {
                continue;
            }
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
    if (!poe::sim::line_walkable(0, 1, 3, 1, plan_open, &map)) {
        fail("line", "open segment rejected");
    }
    if (poe::sim::line_walkable(0, 1, 7, 1, plan_open, &map)) {
        fail("line", "segment crossed a wall");
    }
    PlanMap corner = make_map(2, 2);
    corner.open[0] = 1;
    corner.open[3] = 1;
    if (poe::sim::line_walkable(0, 0, 1, 1, plan_open, &corner)) {
        fail("line", "diagonal cut a closed corner");
    }
    if (!poe::sim::line_walkable(5, 1, 6, 1, plan_open, &map)) {
        fail("line", "orthogonal step rejected");
    }

    PlanMap noise = make_map(48, 48);
    fill_rect(&noise, 0, 0, 48, 48);
    for (int i = 0; i < 48 * 48; i += 7) {
        noise.open[static_cast<std::size_t>(i)] = 0;
    }
    int mismatches = 0;
    for (int y0 = 0; y0 < 48; y0 += 5) {
        for (int x0 = 0; x0 < 48; x0 += 5) {
            for (int y1 = 0; y1 < 48; y1 += 7) {
                for (int x1 = 0; x1 < 48; x1 += 7) {
                    const bool walk =
                        poe::sim::line_walkable(x0, y0, x1, y1, plan_open, &noise);
                    const bool hit = center_line_hits_wall(noise, x0, y0, x1, y1);
                    if (walk == hit) {
                        ++mismatches;
                    }
                }
            }
        }
    }
    if (mismatches != 0) {
        fail("line", std::to_string(mismatches) + " segments disagreed with the grid");
    }
}

void test_corner_click() {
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
    int index = -1;
    if (!poe::sim::choose_click(path, poe::sim::GridPoint{24, 48}, 96, plan_open, &map,
                                &click, &index)) {
        fail("corner", "no click");
        return;
    }
    if (center_line_hits_wall(map, 24, 48, click.x, click.y)) {
        fail("corner", "click crosses a wall (" + std::to_string(click.x) + "," +
                           std::to_string(click.y) + ")");
    }
    if (click.y > 56) {
        fail("corner", "click left the straight corridor (" + std::to_string(click.x) +
                           "," + std::to_string(click.y) + ")");
    }
}

void test_disk() {
    PlanMap map = make_map(128, 128);
    fill_rect(&map, 0, 0, 128, 128);
    poe::sim::ExploreMap search;
    search.set_coverage(32);
    search.set_map(map.width, map.height, plan_open, &map);
    std::vector<std::uint8_t> covered(static_cast<std::size_t>(search.cell_count()), 0);
    search.mark_covered(64, 64, covered.data());
    const int cx = 64 / poe::sim::kExploreCoarse;
    const int cy = 64 / poe::sim::kExploreCoarse;
    const int here = cy * search.width_c() + cx;
    if (covered[static_cast<std::size_t>(here)] == 0) {
        fail("disk", "standing on a cell did not cover it");
    }
    const int far = 0;
    if (covered[static_cast<std::size_t>(far)] != 0) {
        fail("disk", "disk covered the opposite corner");
    }
}

// True when some point of the walked route is within `radius` of (x, y).
bool route_reaches(int x, int y, int radius, const std::vector<poe::sim::GridPoint>& path) {
    if (path.empty() || radius < 0) {
        return false;
    }
    const int limit = radius * radius;
    const auto near = [&](int px, int py) { return dist_sq(x, y, px, py) <= limit; };
    if (near(path.front().x, path.front().y)) {
        return true;
    }
    for (std::size_t i = 1; i < path.size(); ++i) {
        const int x0 = path[i - 1].x;
        const int y0 = path[i - 1].y;
        const int x1 = path[i].x;
        const int y1 = path[i].y;
        int steps = (std::max)(std::abs(x1 - x0), std::abs(y1 - y0));
        if (steps < 1) {
            steps = 1;
        }
        for (int s = 0; s <= steps; s += 4) {
            if (near(x0 + (x1 - x0) * s / steps, y0 + (y1 - y0) * s / steps)) {
                return true;
            }
        }
        if (near(x1, y1)) {
            return true;
        }
    }
    return false;
}

bool segments_clear(const PlanMap& map, const std::vector<poe::sim::GridPoint>& path) {
    for (std::size_t i = 1; i < path.size(); ++i) {
        const auto& a = path[i - 1];
        const auto& b = path[i];
        if (!poe::sim::line_walkable(a.x, a.y, b.x, b.y, plan_open, &map) ||
            center_line_hits_wall(map, a.x, a.y, b.x, b.y)) {
            return false;
        }
    }
    return true;
}

void test_corridor() {
    PlanMap map = make_map(240, 48);
    fill_rect(&map, 8, 16, 232, 32);
    poe::sim::ExploreMap search;
    search.set_coverage(48);
    search.set_map(map.width, map.height, plan_open, &map);
    std::vector<std::uint8_t> covered(static_cast<std::size_t>(search.cell_count()), 0);
    search.mark_covered(20, 24, covered.data());
    plan_all(search, covered.data(), 20, 24, map);
    if (!search.ready()) {
        fail("corridor", search.nothing_left() ? "nothing to cover" : "no route");
        return;
    }
    const auto& path = search.path();
    if (path.size() < 2 || !route_reaches(220, 24, 48, path)) {
        fail("corridor", "route does not cover the far end of the hall, len " +
                             std::to_string(path.size()) + " end " +
                             std::to_string(path.empty() ? -1 : path.back().x));
        return;
    }
    if (!segments_clear(map, path)) {
        fail("corridor", "path segment crosses a wall");
        return;
    }
    poe::sim::GridPoint click;
    int index = -1;
    if (!poe::sim::choose_click(path, poe::sim::GridPoint{20, 24}, 96, plan_open, &map,
                                &click, &index)) {
        fail("corridor", "no click");
        return;
    }
    if (center_line_hits_wall(map, 20, 24, click.x, click.y) || click.x <= 20) {
        fail("corridor", "click is not a forward walk (" + std::to_string(click.x) + "," +
                             std::to_string(click.y) + ")");
    }
}

void test_around_wall() {
    PlanMap map = make_map(96, 80);
    fill_rect(&map, 0, 0, 96, 80);
    fill_rect(&map, 40, 0, 48, 64);
    for (int y = 0; y < 64; ++y) {
        for (int x = 40; x < 48; ++x) {
            map.open[static_cast<std::size_t>(y * map.width + x)] = 0;
        }
    }
    poe::sim::ExploreMap search;
    search.set_coverage(40);
    search.set_map(map.width, map.height, plan_open, &map);
    std::vector<std::uint8_t> covered(static_cast<std::size_t>(search.cell_count()), 0);
    search.mark_covered(16, 24, covered.data());
    plan_all(search, covered.data(), 16, 24, map);
    if (!search.ready()) {
        fail("wall", search.nothing_left() ? "nothing to cover" : "no route");
        return;
    }
    if (!segments_clear(map, search.path())) {
        fail("wall", "path crosses the wall");
        return;
    }
    poe::sim::GridPoint click;
    int index = -1;
    if (!poe::sim::choose_click(search.path(), poe::sim::GridPoint{16, 24}, 96, plan_open,
                                &map, &click, &index)) {
        fail("wall", "no click");
        return;
    }
    if (center_line_hits_wall(map, 16, 24, click.x, click.y) || click.x >= 40) {
        fail("wall", "click goes through the wall (" + std::to_string(click.x) + "," +
                         std::to_string(click.y) + ")");
    }
    bool crossed = false;
    for (const auto& point : search.path()) {
        if (point.x >= 40 && point.x < 48 && point.y < 64) {
            crossed = true;
        }
    }
    if (crossed) {
        fail("wall", "path enters the wall block");
        return;
    }
    if (!route_reaches(88, 24, 40, search.path())) {
        fail("wall", "route does not cover the far side of the wall");
    }
}

void test_pocket() {
    PlanMap map = make_map(160, 80);
    fill_rect(&map, 8, 28, 152, 52);
    poe::sim::ExploreMap search;
    search.set_coverage(32);
    search.set_map(map.width, map.height, plan_open, &map);
    std::vector<std::uint8_t> covered(static_cast<std::size_t>(search.cell_count()), 0);
    const int width_c = search.width_c();
    for (int cy = 0; cy < search.height_c(); ++cy) {
        for (int cx = 0; cx < width_c; ++cx) {
            const int mx = cx * poe::sim::kExploreCoarse + poe::sim::kExploreCoarse / 2;
            if (mx < 100) {
                covered[static_cast<std::size_t>(cy * width_c + cx)] = 1;
            }
        }
    }
    plan_all(search, covered.data(), 120, 40, map);
    if (!search.ready()) {
        fail("pocket", search.nothing_left() ? "room produced no route" : "no route");
        return;
    }
    if (!segments_clear(map, search.path())) {
        fail("pocket", "path crosses a wall");
        return;
    }
    for (const auto& point : search.path()) {
        if (point.x < 90 || point.y < 28 || point.y >= 52) {
            fail("pocket", "path left the open hall (" + std::to_string(point.x) + "," +
                               std::to_string(point.y) + ")");
            return;
        }
    }
}

void test_walk() {
    PlanMap map = make_map(180, 180);
    fill_rect(&map, 16, 48, 150, 64);
    fill_rect(&map, 134, 48, 150, 168);
    poe::sim::ExploreMap search;
    search.set_coverage(36);
    search.set_map(map.width, map.height, plan_open, &map);
    std::vector<std::uint8_t> covered(static_cast<std::size_t>(search.cell_count()), 0);
    int x = 28;
    int y = 56;
    int prev_x = x;
    int prev_y = y;
    int stuck = 0;
    bool reached = false;
    for (int step = 0; step < 40; ++step) {
        search.mark_covered(x, y, covered.data());
        plan_all(search, covered.data(), x, y, map);
        if (search.nothing_left()) {
            reached = y >= 120;
            break;
        }
        if (!search.ready() || !segments_clear(map, search.path())) {
            fail("walk", "route crossed a wall at (" + std::to_string(x) + "," +
                             std::to_string(y) + ")");
            return;
        }
        poe::sim::GridPoint click;
        int index = -1;
        if (!poe::sim::choose_click(search.path(), poe::sim::GridPoint{x, y}, 96, plan_open,
                                    &map, &click, &index) ||
            center_line_hits_wall(map, x, y, click.x, click.y)) {
            fail("walk", "click crosses a wall (" + std::to_string(x) + "," +
                             std::to_string(y) + ") -> (" + std::to_string(click.x) + "," +
                             std::to_string(click.y) + ")");
            return;
        }
        const int dx = click.x - x;
        const int dy = click.y - y;
        const int dist = (std::max)(std::abs(dx), std::abs(dy));
        if (dist <= 12) {
            x = click.x;
            y = click.y;
        } else {
            x += dx * 12 / dist;
            y += dy * 12 / dist;
        }
        if (x == prev_x && y == prev_y) {
            if (++stuck > 2) {
                fail("walk", "stuck at (" + std::to_string(x) + "," + std::to_string(y) + ")");
                return;
            }
        } else {
            stuck = 0;
        }
        prev_x = x;
        prev_y = y;
        if (y >= 120) {
            reached = true;
            break;
        }
    }
    if (!reached) {
        fail("walk", "did not reach the end of the corridor (" + std::to_string(x) + "," +
                         std::to_string(y) + ")");
    }
}

void test_edge_floor() {
    // The open cell nearest the middle of a block is a disconnected speck.
    // The player is on a separate corridor along the edge of that block.
    PlanMap map = make_map(64, 16);
    for (int x = 0; x < 64; ++x) {
        map.open[static_cast<std::size_t>(1 * map.width + x)] = 1;
    }
    map.open[static_cast<std::size_t>(4 * map.width + 4)] = 1;
    poe::sim::ExploreMap search;
    search.set_coverage(24);
    search.set_map(map.width, map.height, plan_open, &map);
    std::vector<std::uint8_t> covered(static_cast<std::size_t>(search.cell_count()), 0);
    search.mark_covered(2, 1, covered.data());
    plan_all(search, covered.data(), 2, 1, map);
    if (!search.ready()) {
        fail("edge", search.nothing_left() ? "corridor treated as already covered"
                                           : "no route off the edge floor");
        return;
    }
    if (!segments_clear(map, search.path()) || search.path().back().x < 24) {
        fail("edge", "did not follow the corridor");
        return;
    }
    poe::sim::GridPoint click;
    if (!poe::sim::choose_click(search.path(), poe::sim::GridPoint{2, 1}, 96, plan_open, &map,
                                &click, nullptr) ||
        center_line_hits_wall(map, 2, 1, click.x, click.y) || click.x <= 2) {
        fail("edge", "no walkable click");
    }
}

void test_clear() {
    PlanMap map = make_map(48, 48);
    fill_rect(&map, 0, 0, 48, 48);
    poe::sim::ExploreMap search;
    search.set_coverage(96);
    search.set_map(map.width, map.height, plan_open, &map);
    std::vector<std::uint8_t> covered(static_cast<std::size_t>(search.cell_count()), 0);
    search.mark_covered(24, 24, covered.data());
    plan_all(search, covered.data(), 24, 24, map);
    if (!search.nothing_left()) {
        fail("clear", "a fully covered room still produced a route");
    }
}

void test_interior() {
    PlanMap map = make_map(200, 80);
    fill_rect(&map, 0, 4, 200, 72);
    poe::sim::ExploreMap search;
    search.set_coverage(36);
    search.set_map(map.width, map.height, plan_open, &map);
    std::vector<std::uint8_t> covered(static_cast<std::size_t>(search.cell_count()), 0);
    search.mark_covered(12, 6, covered.data());
    plan_all(search, covered.data(), 12, 6, map);
    if (!search.ready()) {
        fail("interior", search.nothing_left() ? "nothing to cover" : "no route");
        return;
    }
    if (!segments_clear(map, search.path())) {
        fail("interior", "path crosses a wall");
        return;
    }
    int checked = 0;
    int on_wall = 0;
    for (const auto& point : search.path()) {
        if (point.x < 48) {
            continue;
        }
        ++checked;
        if (point.y < 10) {
            ++on_wall;
        }
    }
    if (checked == 0 || on_wall * 2 > checked) {
        fail("interior", "route stays on the wall (" + std::to_string(on_wall) + "/" +
                             std::to_string(checked) + ")");
    }
}

void test_cut() {
    PlanMap map = make_map(120, 80);
    fill_rect(&map, 0, 0, 120, 80);
    const std::vector<poe::sim::GridPoint> path = {
        {4, 20}, {78, 20}, {46, 52},
    };
    poe::sim::GridPoint click;
    if (!poe::sim::choose_click(path, poe::sim::GridPoint{4, 20}, 96, plan_open, &map, &click,
                                nullptr) ||
        click.y < 40) {
        fail("cut", "click stepped out to the corner (" + std::to_string(click.x) + "," +
                        std::to_string(click.y) + ")");
    }
}

void test_retrace() {
    PlanMap map = make_map(120, 24);
    fill_rect(&map, 0, 0, 120, 24);
    const std::vector<poe::sim::GridPoint> path = {
        {4, 12}, {40, 12}, {80, 12}, {40, 12}, {4, 12},
    };
    poe::sim::GridPoint click;
    int cursor = 0;
    if (!poe::sim::choose_click(path, poe::sim::GridPoint{4, 12}, 96, plan_open, &map, &click,
                                nullptr, &cursor) ||
        click.x < 60) {
        fail("retrace", "first click did not hold the way out (" + std::to_string(click.x) +
                            ")");
        return;
    }
    if (!poe::sim::choose_click(path, poe::sim::GridPoint{50, 12}, 96, plan_open, &map, &click,
                                nullptr, &cursor) ||
        click.x < 60) {
        fail("retrace", "click flipped back (" + std::to_string(click.x) + "," +
                            std::to_string(click.y) + ")");
    }
}

}  // namespace

int main() {
    test_line();
    test_corner_click();
    test_disk();
    test_corridor();
    test_around_wall();
    test_pocket();
    test_walk();
    test_edge_floor();
    test_clear();
    test_interior();
    test_cut();
    test_retrace();
    if (g_fails != 0) {
        std::fprintf(stderr, "%d failed\n", g_fails);
        return 1;
    }
    std::printf("explore plan ok\n");
    return 0;
}
