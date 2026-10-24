#include "sim/explore_plan.hpp"

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <iterator>
#include <string>
#include <vector>

// Plans and walks the exploration of a layout exported by
// `tools/poe_mem.py export-layout`, and writes the route as JSON for
// `tools/render_route.py`. The walk is Explorer's: one straightened leg per
// stop that still has something to see, coverage stamped along it.
//
//   explore-plan-cli <stem> [--radius N] [--travel] [--blink-cd S]
//                    [--start X Y] [--out file.json]

using namespace poe::sim;

namespace {

struct Layout {
    int width = 0;
    int height = 0;
    int bytes_per_row = 0;
    int min_walk = 1;
    GridPoint start{};
    std::vector<std::uint8_t> packed;

    [[nodiscard]] bool walkable(int x, int y) const {
        if (x < 0 || y < 0 || x >= width || y >= height) {
            return false;
        }
        const auto b = packed[static_cast<std::size_t>(y) * bytes_per_row + x / 2];
        return ((x & 1) != 0 ? b >> 4 : b & 0x0F) >= min_walk;
    }
};

bool layout_open(const void* ctx, int x, int y) {
    return static_cast<const Layout*>(ctx)->walkable(x, y);
}

// The number after "key": in a flat JSON object; poe_mem.py writes it.
bool json_int(const std::string& text, const char* key, int* out, int index = 0) {
    const auto at = text.find(std::string("\"") + key + "\":");
    if (at == std::string::npos) {
        return false;
    }
    const char* p = text.c_str() + at + std::strlen(key) + 3;
    for (int i = 0; i <= index; ++i) {
        while (*p == ' ' || *p == '[' || *p == ',') {
            ++p;
        }
        char* end = nullptr;
        *out = static_cast<int>(std::strtol(p, &end, 10));
        p = end;
    }
    return true;
}

bool load(const std::string& stem, Layout* l) {
    std::ifstream meta(stem + ".json");
    std::ifstream walk(stem + ".walk", std::ios::binary);
    if (!meta || !walk) {
        return false;
    }
    const std::string text((std::istreambuf_iterator<char>(meta)), {});
    l->packed.assign(std::istreambuf_iterator<char>(walk), {});
    return json_int(text, "width", &l->width) &&
           json_int(text, "height", &l->height) &&
           json_int(text, "bytes_per_row", &l->bytes_per_row) &&
           json_int(text, "min_walk", &l->min_walk) &&
           json_int(text, "start", &l->start.x, 0) &&
           json_int(text, "start", &l->start.y, 1) &&
           l->packed.size() >=
               static_cast<std::size_t>(l->bytes_per_row) * l->height;
}

double dist(GridPoint a, GridPoint b) {
    return std::hypot(static_cast<double>(a.x) - b.x,
                      static_cast<double>(a.y) - b.y);
}

// Seconds to move along `path` under `model`: each straight stretch (between
// direction changes) at the model's pace over its length.
double leg_seconds(const std::vector<GridPoint>& path, const MoveModel& model) {
    double seconds = 0.0;
    double run = 0.0;
    for (std::size_t i = 1; i < path.size(); ++i) {
        run += dist(path[i - 1], path[i]);
        bool corner = i + 1 == path.size();
        if (!corner) {
            const double ax = path[i].x - path[i - 1].x;
            const double ay = path[i].y - path[i - 1].y;
            const double bx = path[i + 1].x - path[i].x;
            const double by = path[i + 1].y - path[i].y;
            const double norm = std::hypot(ax, ay) * std::hypot(bx, by);
            corner = norm > 0.0 && std::abs(ax * by - ay * bx) / norm > 0.2;
        }
        if (corner) {
            seconds += model.time(static_cast<float>(run));
            run = 0.0;
        }
    }
    return seconds;
}

struct Leg {
    int stop = 0;  // number in the tour, from 1
    std::vector<GridPoint> path;
    double cells = 0.0;
    double seconds = 0.0;
};

}  // namespace

int main(int argc, char** argv) {
    std::string stem;
    std::string out;
    int radius = kExploreRadius;
    MoveModel model;
    std::optional<GridPoint> start;
    for (int i = 1; i < argc; ++i) {
        const std::string a = argv[i];
        if (a == "--radius" && i + 1 < argc) {
            radius = std::atoi(argv[++i]);
        } else if (a == "--travel") {
            model.travel = {true, kTravelSpeed, kTravelReach, kTravelMinUse,
                            kTravelCast, kTravelRecovery};
        } else if (a == "--blink-cd" && i + 1 < argc) {
            model.blink = {true, 0.0f, kBlinkReach, kBlinkMinUse, kBlinkCast,
                           0.0f, static_cast<float>(std::atof(argv[++i]))};
        } else if (a == "--start" && i + 2 < argc) {
            start = GridPoint{std::atoi(argv[i + 1]), std::atoi(argv[i + 2])};
            i += 2;
        } else if (a == "--out" && i + 1 < argc) {
            out = argv[++i];
        } else if (stem.empty() && a[0] != '-') {
            stem = a;
        } else {
            std::fprintf(stderr, "bad argument: %s\n", a.c_str());
            return 2;
        }
    }
    Layout layout;
    if (stem.empty() || !load(stem, &layout)) {
        std::fprintf(stderr, "usage: explore-plan-cli <stem> [--radius N] "
                             "[--travel] [--blink-cd S] [--start X Y] "
                             "[--out file.json]\n");
        return 2;
    }
    if (out.empty()) {
        out = stem + ".route.json";
    }
    const GridPoint origin = start.value_or(layout.start);

    using Clock = std::chrono::steady_clock;
    const auto t0 = Clock::now();
    const NavGrid nav =
        NavGrid::build(layout.width, layout.height, &layout_open, &layout);
    const auto t1 = Clock::now();
    Coverage coverage;
    coverage.reset(layout.width, layout.height);
    const auto tour = plan_tour(nav, coverage, origin, radius, model);
    const auto t2 = Clock::now();
    if (!tour) {
        std::fprintf(stderr, "no open floor near %d,%d\n", origin.x, origin.y);
        return 1;
    }

    std::vector<Leg> legs;
    GridPoint at = origin;
    coverage.stamp(at, radius);
    int skipped = 0;
    int unreachable = 0;
    for (std::size_t i = 0; i < tour->stops.size(); ++i) {
        const TourStop& stop = tour->stops[i];
        bool live = false;
        for (const int t : stop.targets) {
            live = live || !coverage.covered(t);
        }
        if (!live) {
            ++skipped;
            continue;
        }
        Leg leg;
        leg.stop = static_cast<int>(i) + 1;
        leg.path = straighten(nav, find_path(nav, at, stop.at), model);
        if (leg.path.empty()) {
            ++unreachable;
            continue;
        }
        // Like Explorer, the leg ends as soon as the stop has nothing left to
        // see.
        for (std::size_t k = 1; k < leg.path.size(); ++k) {
            leg.cells += dist(leg.path[k - 1], leg.path[k]);
            coverage.stamp(leg.path[k], radius);
            const bool seen = std::all_of(
                stop.targets.begin(), stop.targets.end(),
                [&](int t) { return coverage.covered(t); });
            if (seen) {
                leg.path.resize(k + 1);
                break;
            }
        }
        leg.seconds = leg_seconds(leg.path, model);
        at = leg.path.back();
        legs.push_back(std::move(leg));
    }
    const auto t3 = Clock::now();

    double cells = 0.0;
    double seconds = 0.0;
    int reachable = 0;
    int left = 0;
    for (const auto& leg : legs) {
        cells += leg.cells;
        seconds += leg.seconds;
    }
    for (int c = 0; c < coverage.size(); ++c) {
        if (tour->reachable[static_cast<std::size_t>(c)] != 0) {
            ++reachable;
            left += coverage.covered(c) ? 0 : 1;
        }
    }
    const auto ms = [](auto a, auto b) {
        return static_cast<long long>(
            std::chrono::duration_cast<std::chrono::milliseconds>(b - a).count());
    };
    std::printf(
        "%zu stops (%zu walked, %d seen on the way, %d unreachable)  "
        "%.0f cells  %.1f s  uncovered %d/%d  nav %lldms plan %lldms legs %lldms\n",
        tour->stops.size(), legs.size(), skipped, unreachable, cells, seconds,
        left, reachable, ms(t0, t1), ms(t1, t2), ms(t2, t3));

    std::FILE* f = std::fopen(out.c_str(), "w");
    if (f == nullptr) {
        std::fprintf(stderr, "cannot write %s\n", out.c_str());
        return 1;
    }
    std::fprintf(f,
                 "{\"width\":%d,\"height\":%d,\"start\":[%d,%d],\"radius\":%d,"
                 "\"cover_block\":%d,\"cover_w\":%d,\"cover_h\":%d,"
                 "\"cells\":%.0f,\"seconds\":%.2f,\"uncovered\":%d,\n",
                 layout.width, layout.height, origin.x, origin.y, radius,
                 kCoverBlock, coverage.width(), coverage.height(), cells,
                 seconds, left);
    std::fprintf(f, "\"reachable\":\"");
    for (const auto r : tour->reachable) {
        std::fputc(r != 0 ? '1' : '0', f);
    }
    std::fprintf(f, "\",\n\"stops\":[");
    for (std::size_t i = 0; i < tour->stops.size(); ++i) {
        std::fprintf(f, "%s[%d,%d,[", i > 0 ? "," : "", tour->stops[i].at.x,
                     tour->stops[i].at.y);
        for (std::size_t k = 0; k < tour->stops[i].targets.size(); ++k) {
            std::fprintf(f, "%s%d", k > 0 ? "," : "", tour->stops[i].targets[k]);
        }
        std::fprintf(f, "]]");
    }
    std::fprintf(f, "],\n\"legs\":[");
    for (std::size_t i = 0; i < legs.size(); ++i) {
        std::fprintf(f, "%s{\"stop\":%d,\"cells\":%.0f,\"seconds\":%.2f,\"path\":[",
                     i > 0 ? ",\n" : "\n", legs[i].stop, legs[i].cells,
                     legs[i].seconds);
        for (std::size_t k = 0; k < legs[i].path.size(); ++k) {
            std::fprintf(f, "%s[%d,%d]", k > 0 ? "," : "", legs[i].path[k].x,
                         legs[i].path[k].y);
        }
        std::fprintf(f, "]}");
    }
    std::fprintf(f, "]}\n");
    std::fclose(f);
    return 0;
}
