#include "sim/explore.hpp"
#include "sim/explore_plan.hpp"
#include "test.hpp"

#include <algorithm>
#include <chrono>
#include <memory>
#include <thread>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <string>
#include <vector>

using namespace poe;
using namespace poe::sim;

namespace {

// Location-cell walk grid. Everything starts blocked.
struct Map {
    int w = 0;
    int h = 0;
    std::vector<std::uint8_t> open;

    Map(int width, int height)
        : w(width), h(height), open(static_cast<std::size_t>(width) * height) {}

    void fill(int x0, int y0, int x1, int y1, bool on) {
        for (int y = y0; y < y1; ++y) {
            for (int x = x0; x < x1; ++x) {
                open[static_cast<std::size_t>(y) * w + x] = on ? 1 : 0;
            }
        }
    }
    [[nodiscard]] bool at(int x, int y) const {
        return x >= 0 && y >= 0 && x < w && y < h &&
               open[static_cast<std::size_t>(y) * w + x] != 0;
    }
};

bool map_open(const void* ctx, int x, int y) {
    return static_cast<const Map*>(ctx)->at(x, y);
}

NavGrid nav_of(const Map& map) {
    return NavGrid::build(map.w, map.h, &map_open, &map);
}

// Every point is a node's, and each next node is linked to the one before,
// so the walk stays on floor.
bool path_valid(const NavGrid& nav, const std::vector<GridPoint>& path) {
    int links[NavGrid::kMaxLinks];
    for (std::size_t i = 0; i < path.size(); ++i) {
        const int node = nav.node_at(path[i]);
        if (node < 0 || nav.node_point(node) != path[i]) {
            return false;
        }
        if (i > 0) {
            const int k = nav.links(nav.node_at(path[i - 1]), links);
            if (std::find(links, links + k, node) == links + k) {
                return false;
            }
        }
    }
    return true;
}

struct Walk {
    bool ok = true;
    double length = 0.0;  // location cells
    int stops = 0;
};

// Walk the tour like the runtime does: a leg per stop, stamping coverage on
// every path point, skipping stops whose targets are already covered.
Walk walk_tour(const NavGrid& nav, Coverage& coverage, const Tour& tour,
               GridPoint start, int radius) {
    Walk walk;
    GridPoint at = start;
    coverage.stamp(at, radius);
    for (const auto& stop : tour.stops) {
        bool live = false;
        for (const int t : stop.targets) {
            live = live || !coverage.covered(t);
        }
        if (!live) {
            continue;
        }
        const auto path = find_path(nav, at, stop.at);
        if (path.empty() || !path_valid(nav, path)) {
            walk.ok = false;
            return walk;
        }
        for (std::size_t i = 1; i < path.size(); ++i) {
            walk.length += std::hypot(path[i].x - path[i - 1].x,
                                      path[i].y - path[i - 1].y);
            coverage.stamp(path[i], radius);
        }
        at = path.back();
        ++walk.stops;
    }
    return walk;
}

int uncovered_reachable(const Coverage& coverage, const Tour& tour) {
    int left = 0;
    for (int c = 0; c < coverage.size(); ++c) {
        if (tour.reachable[static_cast<std::size_t>(c)] != 0 &&
            !coverage.covered(c)) {
            ++left;
        }
    }
    return left;
}

// Plans, walks, and checks that everything reachable ends up covered.
Walk explore(const char* name, const Map& map, GridPoint start, int radius,
             Coverage* coverage_out = nullptr) {
    const auto b0 = std::chrono::steady_clock::now();
    const NavGrid nav = nav_of(map);
    const auto build_ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now() - b0)
                              .count();
    Coverage coverage;
    coverage.reset(map.w, map.h);
    if (coverage_out != nullptr && coverage_out->size() == coverage.size()) {
        coverage = *coverage_out;
    }
    const auto t0 = std::chrono::steady_clock::now();
    const auto tour = plan_tour(nav, coverage, start, radius, MoveModel{}, {});
    const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(
                        std::chrono::steady_clock::now() - t0)
                        .count();
    check(tour.has_value(), std::string(name) + ": planned");
    if (!tour) {
        return {false, 0.0, 0};
    }
    const Walk walk = walk_tour(nav, coverage, *tour, start, radius);
    check(walk.ok, std::string(name) + ": every leg walkable");
    const int left = uncovered_reachable(coverage, *tour);
    check(left == 0, std::string(name) + ": fully covered (" +
                         std::to_string(left) + " left)");
    std::printf(
        "%-14s %4zu stops  %3d walked  %8.0f cells  nav %4lldms  "
        "plan %4lldms\n",
        name, tour->stops.size(), walk.stops, walk.length,
        static_cast<long long>(build_ms), static_cast<long long>(ms));
    if (coverage_out != nullptr) {
        *coverage_out = coverage;
    }
    return walk;
}

void test_line_and_path() {
    Map map(400, 200);
    map.fill(0, 0, 400, 200, true);
    map.fill(196, 0, 204, 200, false);  // wall
    map.fill(196, 160, 204, 180, true);  // door near the bottom
    const NavGrid nav = nav_of(map);
    check(!nav.line_open({40, 40}, {360, 40}), "line: wall blocks");
    check(nav.line_open({40, 40}, {160, 120}), "line: open floor");
    const auto path = find_path(nav, {40, 40}, {360, 40});
    check(!path.empty() && path_valid(nav, path), "path: through the door");
    bool via_door = false;
    for (const auto& p : path) {
        via_door =
            via_door || (p.x >= 196 && p.x < 204 && p.y >= 160 && p.y < 180);
    }
    check(via_door, "path: uses the door");
    // The walk keeps off walls when there is room.
    int hugging = 0;
    for (const auto& p : path) {
        hugging += nav.clearance(p) <= 1 ? 1 : 0;
    }
    check(hugging < static_cast<int>(path.size()) / 2, "path: keeps off walls");
}

// Corners of a straightened path: points where the direction changes.
int corners(const std::vector<GridPoint>& path) {
    int n = 0;
    for (std::size_t i = 1; i + 1 < path.size(); ++i) {
        const long long ax = path[i].x - path[i - 1].x;
        const long long ay = path[i].y - path[i - 1].y;
        const long long bx = path[i + 1].x - path[i].x;
        const long long by = path[i + 1].y - path[i].y;
        // Not collinear beyond the rounding of filled-in points.
        const double cross = static_cast<double>(ax * by - ay * bx);
        const double norm = std::sqrt(static_cast<double>(ax * ax + ay * ay)) *
                            std::sqrt(static_cast<double>(bx * bx + by * by));
        n += norm > 0.0 && std::abs(cross) / norm > 0.2 ? 1 : 0;
    }
    return n;
}

double length(const std::vector<GridPoint>& path) {
    double len = 0.0;
    for (std::size_t i = 1; i < path.size(); ++i) {
        const double dx = path[i].x - path[i - 1].x;
        const double dy = path[i].y - path[i - 1].y;
        len += std::sqrt(dx * dx + dy * dy);
    }
    return len;
}

void test_straighten() {
    // A slalom: walls from the top and the bottom in turn. The node path
    // steps block by block; straight stretches cut across the gaps.
    Map map(480, 240);
    map.fill(0, 0, 480, 240, true);
    for (int x = 60; x < 440; x += 60) {
        if (x / 60 % 2 != 0) {
            map.fill(x, 0, x + 12, 150, false);
        } else {
            map.fill(x, 90, x + 12, 240, false);
        }
    }
    const NavGrid nav = nav_of(map);
    const auto path = find_path(nav, {20, 120}, {460, 120});
    check(!path.empty(), "straighten: path");

    MoveModel walk;
    MoveModel charge;
    charge.travel = {true, kTravelSpeed, kTravelReach, kTravelMinUse,
                     kTravelCast, kTravelRecovery};
    const auto walked = straighten(nav, path, walk);
    const auto charged = straighten(nav, path, charge);
    bool open = true;
    for (const auto* p : {&walked, &charged}) {
        for (std::size_t i = 1; i < p->size(); ++i) {
            open = open && nav.line_open((*p)[i - 1], (*p)[i]);
        }
    }
    check(open, "straighten: every stretch open");
    check(walked.front() == path.front() && walked.back() == path.back() &&
              charged.front() == path.front() && charged.back() == path.back(),
          "straighten: same ends");
    check(corners(walked) < corners(path), "straighten: fewer corners than the node path");
    check(corners(charged) <= corners(walked),
          "straighten: a travel skill takes no more corners");
    check(length(walked) <= length(path) + 1.0, "straighten: no longer than the node path");
    std::printf("straighten: node path %d corners %.0f cells, walk %d %.0f, charge %d %.0f\n",
                corners(path), length(path), corners(walked), length(walked),
                corners(charged), length(charged));
}

void test_order() {
    // Stops on a line, given out of order: the open path should visit them
    // left to right from the start at 0.
    const int pos[] = {0, 50, 10, 40, 20, 30};
    const int n = 6;
    std::vector<int> d(n * n);
    for (int a = 0; a < n; ++a) {
        for (int b = 0; b < n; ++b) {
            d[a * n + b] = std::abs(pos[a] - pos[b]);
        }
    }
    const auto order = order_open_path(d, n);
    int length = 0;
    for (int i = 1; i < n; ++i) {
        length += d[order[i - 1] * n + order[i]];
    }
    check(order[0] == 0 && length == 50, "order: line is walked once");
}

Map open_room() {
    Map map(1200, 900);
    map.fill(20, 20, 1180, 880, true);
    return map;
}

// Long parallel corridors joined at alternating ends.
Map serpentine() {
    Map map(1400, 1000);
    for (int i = 0; i < 8; ++i) {
        const int y = 40 + i * 120;
        map.fill(40, y, 1360, y + 40, true);
        const int x = i % 2 == 0 ? 1320 : 40;
        if (i < 7) {
            map.fill(x, y, x + 40, y + 160, true);
        }
    }
    return map;
}

// Rooms off a hub, with an unreachable island.
Map rooms() {
    Map map(1600, 1600);
    map.fill(700, 100, 900, 1500, true);   // spine
    for (int i = 0; i < 5; ++i) {
        const int y = 150 + i * 280;
        map.fill(200, y, 650, y + 200, true);   // west room
        map.fill(650, y + 80, 700, y + 120, true);  // its door
        map.fill(950, y, 1450, y + 220, true);  // east room
        map.fill(900, y + 90, 950, y + 130, true);
    }
    map.fill(20, 1520, 120, 1580, true);  // island
    return map;
}

void test_island() {
    const Map map = rooms();
    const NavGrid nav = nav_of(map);
    Coverage coverage;
    coverage.reset(map.w, map.h);
    const auto tour = plan_tour(nav, coverage, {800, 800}, 175, MoveModel{}, {});
    check(tour.has_value(), "island: planned");
    if (tour) {
        const int island = coverage.cell_of({70, 1550});
        check(tour->reachable[static_cast<std::size_t>(island)] == 0,
              "island: not a target");
    }
}

void test_resume() {
    // Cover the west half by hand, then plan: no stop should be needed for
    // ground that is already covered, and the rest still gets covered.
    const Map map = open_room();
    Coverage coverage;
    coverage.reset(map.w, map.h);
    for (int y = 40; y < 880; y += 40) {
        for (int x = 40; x < 600; x += 40) {
            coverage.stamp({x, y}, 175);
        }
    }
    const NavGrid nav = nav_of(map);
    const auto tour = plan_tour(nav, coverage, {300, 450}, 175, MoveModel{}, {});
    check(tour.has_value(), "resume: planned");
    if (!tour) {
        return;
    }
    bool fresh = true;
    for (const auto& stop : tour->stops) {
        for (const int t : stop.targets) {
            fresh = fresh && !coverage.covered(t);
        }
    }
    check(fresh, "resume: stops only target uncovered ground");
    explore("resume", map, {300, 450}, 175, &coverage);
}

// Floor joined only by a passage one location cell wide, which lines up
// with no block: the far room is reachable, and gets walked.
void narrow(const char* name, const Map& map, GridPoint start, GridPoint far) {
    const NavGrid nav = nav_of(map);
    Coverage coverage;
    coverage.reset(map.w, map.h);
    const auto tour = plan_tour(nav, coverage, start, 64, MoveModel{}, {});
    const auto at = static_cast<std::size_t>(coverage.cell_of(far));
    check(tour.has_value() && tour->reachable[at] != 0,
          std::string(name) + ": far room reachable");
    explore(name, map, start, 64);
}

void test_narrow() {
    Map straight(600, 300);
    straight.fill(20, 20, 200, 280, true);
    straight.fill(400, 20, 580, 280, true);
    straight.fill(200, 141, 400, 142, true);
    narrow("narrow", straight, {100, 150}, {490, 150});

    // A 4-connected staircase, one cell wide.
    Map stairs(600, 600);
    stairs.fill(20, 20, 200, 200, true);
    stairs.fill(400, 400, 580, 580, true);
    for (int i = 0; i <= 200; ++i) {
        stairs.fill(199 + i, 199 + i, 201 + i, 200 + i, true);
    }
    narrow("diagonal", stairs, {100, 100}, {490, 490});
}

void test_thin_wall() {
    // A wall one cell wide through the middle of blocks keeps the halves
    // apart.
    Map map(600, 300);
    map.fill(20, 20, 580, 280, true);
    map.fill(301, 0, 302, 300, false);
    const NavGrid nav = nav_of(map);
    check(find_path(nav, {100, 150}, {500, 150}).empty(),
          "thin wall: no path through");
    Coverage coverage;
    coverage.reset(map.w, map.h);
    const auto tour = plan_tour(nav, coverage, {100, 150}, 175, MoveModel{}, {});
    const auto far = static_cast<std::size_t>(coverage.cell_of({500, 150}));
    check(tour.has_value() && tour->reachable[far] == 0,
          "thin wall: far half not a target");
}

void test_objectives() {
    // An objective that can be walked to gets a stop by it, one behind a wall
    // none.
    Map map(600, 300);
    map.fill(20, 20, 580, 280, true);
    map.fill(301, 0, 302, 300, false);
    const NavGrid nav = nav_of(map);
    Coverage coverage;
    coverage.reset(map.w, map.h);
    const auto tour = plan_tour(nav, coverage, {100, 150}, 175, MoveModel{},
                                {{7, {250, 200}, 100.0f}, {8, {500, 150}, 100.0f}});
    int seven = 0;
    int eight = 0;
    bool by_it = true;
    if (tour) {
        for (const auto& stop : tour->stops) {
            seven += stop.objective.id == 7;
            eight += stop.objective.id == 8;
            if (stop.objective.id == 7) {
                by_it = dist(stop.at, {250, 200}) <= 8.0f && stop.targets.empty();
            }
        }
    }
    check(tour.has_value() && seven == 1 && by_it, "objectives: a stop by it");
    check(eight == 0, "objectives: none behind a wall");

    // With everything seen, a stop only for what is worth the walking it
    // adds: one just by the way for a little, a far one for a lot only.
    {
        Map open(600, 300);
        open.fill(20, 20, 580, 280, true);
        const NavGrid floor = nav_of(open);
        Coverage seen;
        seen.reset(open.w, open.h);
        for (int c = 0; c < seen.size(); ++c) {
            seen.mark(c);
        }
        const auto ids = [&](const std::vector<Objective>& objectives) {
            std::vector<std::int32_t> out;
            if (const auto t =
                    plan_tour(floor, seen, {100, 150}, 175, MoveModel{}, objectives)) {
                for (const auto& stop : t->stops) {
                    out.push_back(stop.objective.id);
                }
            }
            return out;
        };
        const auto near_far = ids({{1, {300, 150}, 30.0f},
                                   {2, {310, 160}, 1.0f},
                                   {3, {550, 250}, 1.0f}});
        check(near_far == std::vector<std::int32_t>{1, 2},
              "objectives: one by the way for a little, not a far one");
        check(ids({{3, {550, 250}, 1.0f}}).empty(), "objectives: a far one alone, not for a little");
        check(ids({{3, {550, 250}, 30.0f}}) == std::vector<std::int32_t>{3},
              "objectives: a far one for a lot");

        // A trip: nothing open is seen to, the objective on the way gets a
        // stop before the end, one past it none for a little, and the end is
        // last.
        Coverage open_cells;
        open_cells.reset(open.w, open.h);
        const auto trip = plan_tour(floor, open_cells, {100, 150}, 175, MoveModel{},
                                    {{1, {500, 150}, 1.0f}, {2, {300, 150}, 30.0f}},
                                    GridPoint{450, 150});
        check(trip && trip->stops.size() == 2 && trip->stops[0].objective.id == 2 &&
                  trip->stops[1].objective.id == 0 && trip->stops[1].targets.empty() &&
                  dist(trip->stops[1].at, {450, 150}) <= 8.0f,
              "trip: by the objective on the way, ending at the end");
        check(cheapest_insertion(trip->stops, 0, {100, 150}, {500, 150}, false).index == 1,
              "trip: an objective is inserted before the end");
    }
    {
        Map map2(600, 300);
        map2.fill(20, 20, 580, 280, true);
        map2.fill(301, 0, 302, 300, false);
        const NavGrid walled = nav_of(map2);
        Coverage none;
        none.reset(map2.w, map2.h);
        const auto trip = plan_tour(walled, none, {100, 150}, 175, MoveModel{}, {},
                                    GridPoint{500, 150});
        check(trip && trip->stops.empty(), "trip: no stops when there is no way there");
    }

    // Put in where it adds the least walking, from the current stop on.
    std::vector<TourStop> stops(3);
    stops[0].at = {0, 0};
    stops[1].at = {100, 0};
    stops[2].at = {200, 0};
    const auto between = cheapest_insertion(stops, 0, {-50, 0}, {150, 10});
    check(between.index == 2 && std::abs(between.cells - 2.0f * std::sqrt(2600.0f) + 100.0f) < 0.01f,
          "insertion: between the stops it lies between, and what it adds");
    check(cheapest_insertion(stops, 0, {-50, 0}, {300, 0}).index == 3,
          "insertion: at the end past the last");
    check(cheapest_insertion(stops, 2, {-50, 0}, {10, 0}).index == 2,
          "insertion: never before the current stop");
}

// The Explorer with a tour: an objective turning up is a stop when the walking
// it adds is worth it, and that stop is the route's step until it is done.
void test_explorer_objectives() {
    auto walk = std::make_shared<WalkMap>();
    walk->width = 600;
    walk->height = 300;
    walk->bytes_per_row = 300;
    walk->packed.assign(300 * 300, 0);
    for (int y = 20; y < 280; ++y) {
        for (int x = 20; x < 580; ++x) {
            auto& b = walk->packed[static_cast<std::size_t>(y * 300 + x / 2)];
            b = static_cast<std::uint8_t>(b | ((x & 1) != 0 ? 0x10 : 0x01));
        }
    }
    ActivitySnapshot act;
    act.valid = true;
    act.walk = walk;
    act.pos = {100, 150};
    Explorer e;
    e.start();
    auto now = std::chrono::steady_clock::now();
    const auto update = [&](std::vector<Objective> objectives) {
        for (int i = 0; i < 1000 && e.snapshot().tour == 0; ++i) {
            e.update(175, act, MoveModel{}, objectives, now);
            std::this_thread::sleep_for(std::chrono::milliseconds(5));
        }
        e.update(175, act, MoveModel{}, objectives, now);
    };
    update({});
    check(e.snapshot().tour == 1 && !e.objective_step(), "explorer: a tour, no objective");
    const auto objective_stops = [&] {
        int n = 0;
        for (const auto& stop : e.snapshot().stops) {
            n += stop.objective;
        }
        return n;
    };
    const Objective here{1, {104, 152}, 30.0f};
    const Objective worthless{2, {300, 150}, 0.0f};
    update({here, worthless});
    check(objective_stops() == 1, "explorer: the one worth its stop is put in, the other not");
    check(e.objective_step() == here, "explorer: the stop by it is the route's step");
    // Arrived, not done: still its step; done, passed.
    for (int i = 0; i < 1000 && e.snapshot().path.empty(); ++i) {
        e.update(175, act, MoveModel{}, {here, worthless}, now);
        std::this_thread::sleep_for(std::chrono::milliseconds(5));
    }
    DistanceField around;
    around.build(e.nav(), act.pos, 300.0f);
    const auto aim = e.follow(act.pos, 80, false, around, now);
    check(!e.snapshot().path.empty() && !aim && e.objective_step() == here,
          "explorer: arriving is not doing it");
    update({worthless});
    check(!e.objective_step(), "explorer: done, the route goes on");
}

// On noise, nodes are connected exactly when their floor is by location-cell
// steps (a diagonal needing both side cells open).
void test_exact(int percent_open) {
    Map map(203, 157);  // not whole blocks
    unsigned seed = 12345u + percent_open;
    for (auto& c : map.open) {
        seed = seed * 1103515245u + 12345u;
        c = (seed >> 16) % 100 < static_cast<unsigned>(percent_open) ? 1 : 0;
    }
    const NavGrid nav = nav_of(map);

    // Components, by location cells and by nodes.
    std::vector<int> cell_comp(map.open.size(), -1);
    int cell_comps = 0;
    for (int i = 0; i < map.w * map.h; ++i) {
        if (map.open[static_cast<std::size_t>(i)] == 0 ||
            cell_comp[static_cast<std::size_t>(i)] >= 0) {
            continue;
        }
        std::vector<int> todo{i};
        cell_comp[static_cast<std::size_t>(i)] = cell_comps;
        while (!todo.empty()) {
            const int c = todo.back();
            todo.pop_back();
            const int x = c % map.w;
            const int y = c / map.w;
            for (int dy = -1; dy <= 1; ++dy) {
                for (int dx = -1; dx <= 1; ++dx) {
                    const bool step =
                        map.at(x + dx, y + dy) &&
                        (dx == 0 || dy == 0 ||
                         (map.at(x + dx, y) && map.at(x, y + dy)));
                    const int q = (y + dy) * map.w + x + dx;
                    if (step && cell_comp[static_cast<std::size_t>(q)] < 0) {
                        cell_comp[static_cast<std::size_t>(q)] = cell_comps;
                        todo.push_back(q);
                    }
                }
            }
        }
        ++cell_comps;
    }
    std::vector<int> node_comp(static_cast<std::size_t>(nav.nodes()), -1);
    int node_comps = 0;
    int links[NavGrid::kMaxLinks];
    for (int i = 0; i < nav.nodes(); ++i) {
        if (node_comp[static_cast<std::size_t>(i)] >= 0) {
            continue;
        }
        std::vector<int> todo{i};
        node_comp[static_cast<std::size_t>(i)] = node_comps;
        while (!todo.empty()) {
            const int c = todo.back();
            todo.pop_back();
            const int k = nav.links(c, links);
            for (int e = 0; e < k; ++e) {
                if (node_comp[static_cast<std::size_t>(links[e])] < 0) {
                    node_comp[static_cast<std::size_t>(links[e])] = node_comps;
                    todo.push_back(links[e]);
                }
            }
        }
        ++node_comps;
    }

    // The same partition of the floor: a one-to-one match of components.
    std::vector<int> to_node(static_cast<std::size_t>(cell_comps), -1);
    std::vector<int> to_cell(static_cast<std::size_t>(node_comps), -1);
    bool same = cell_comps == node_comps;
    for (int i = 0; i < map.w * map.h; ++i) {
        const GridPoint p{i % map.w, i / map.w};
        const int node = nav.node_at(p);
        if ((node >= 0) != (map.open[static_cast<std::size_t>(i)] != 0)) {
            same = false;
            continue;
        }
        if (node < 0) {
            continue;
        }
        const int f = cell_comp[static_cast<std::size_t>(i)];
        const int n = node_comp[static_cast<std::size_t>(node)];
        auto& fn = to_node[static_cast<std::size_t>(f)];
        auto& nf = to_cell[static_cast<std::size_t>(n)];
        if (fn < 0 && nf < 0) {
            fn = n;
            nf = f;
        }
        same = same && fn == n && nf == f;
    }
    check(same, "exact " + std::to_string(percent_open) +
                    "%: nodes connect as the floor does (" +
                    std::to_string(cell_comps) + " vs " +
                    std::to_string(node_comps) + " pieces)");
}

void test_large() {
    // Larger than a real map (about 150 x 150 tiles); a wide radius keeps the stops to a real count.
    Map map(3450, 3450);
    for (int i = 0; i < 6; ++i) {
        const int y = 200 + i * 540;
        map.fill(200, y, 3250, y + 180, true);
        const int x = i % 2 == 0 ? 3050 : 200;
        if (i < 5) {
            map.fill(x, y, x + 200, y + 720, true);
        }
    }
    for (int i = 0; i < 10; ++i) {
        const int x = 400 + i * 310;
        map.fill(x, 200, x + 120, 3000, true);  // crossings
    }
    explore("large", map, {300, 300}, 300);
}

// A length cap stops the search near the ends: no path through a long
// detour, and a short one still found.
void test_max_len() {
    Map map(800, 400);
    map.fill(20, 20, 780, 380, true);
    map.fill(396, 0, 404, 360, false);  // wall, open only at the bottom
    const NavGrid nav = nav_of(map);
    check(!find_path(nav, {380, 40}, {420, 40}).empty(), "max_len: detour exists");
    check(find_path(nav, {380, 40}, {420, 40}, nullptr, 100.0f).empty(),
          "max_len: no detour within 100 cells");
    check(!find_path(nav, {100, 200}, {200, 200}, nullptr, 150.0f).empty(),
          "max_len: a short path is found");
}

}  // namespace

void test_explore_plan() {
    test_line_and_path();
    test_straighten();
    test_order();
    test_island();
    test_narrow();
    test_thin_wall();
    test_objectives();
    test_explorer_objectives();
    for (const int percent : {40, 55, 60, 70, 85}) {
        test_exact(percent);
    }
    test_max_len();
    explore("open room", open_room(), {600, 450}, 175);
    explore("serpentine", serpentine(), {60, 60}, 175);
    explore("rooms", rooms(), {800, 800}, 175);
    explore("small radius", rooms(), {800, 800}, 64);
    test_resume();
    test_large();
}
