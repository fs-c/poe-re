#include "sim/rf_stand.hpp"

#include <cstdio>
#include <string>
#include <vector>

namespace {

int g_fails = 0;

struct Map {
    int x0 = 0;
    int y0 = 0;
    int w = 0;
    int h = 0;
    std::vector<std::uint8_t> open;
};

bool map_open(const void* ctx, int x, int y) {
    const auto* map = static_cast<const Map*>(ctx);
    const int lx = x - map->x0;
    const int ly = y - map->y0;
    if (lx < 0 || ly < 0 || lx >= map->w || ly >= map->h) {
        return false;
    }
    return map->open[static_cast<std::size_t>(ly * map->w + lx)] != 0;
}

Map filled(int x0, int y0, int x1, int y1, bool open) {
    Map map;
    map.x0 = x0;
    map.y0 = y0;
    map.w = x1 - x0;
    map.h = y1 - y0;
    map.open.assign(static_cast<std::size_t>(map.w * map.h), open ? 1 : 0);
    return map;
}

void set_open(Map* map, int x, int y, bool open) {
    const int lx = x - map->x0;
    const int ly = y - map->y0;
    map->open[static_cast<std::size_t>(ly * map->w + lx)] = open ? 1 : 0;
}

int dist_sq(int ax, int ay, int bx, int by) {
    const int dx = ax - bx;
    const int dy = ay - by;
    return dx * dx + dy * dy;
}

void fail(const char* name, const std::string& detail) {
    std::fprintf(stderr, "FAIL %s: %s\n", name, detail.c_str());
    ++g_fails;
}

void test_prefers_highest_life() {
    const Map map = filled(0, 0, 120, 40, true);
    const poe::sim::RfMob mobs[] = {
        {10, 10, 10},
        {90, 10, 500},
    };
    const poe::sim::RfStand stand = poe::sim::pick_rf_stand(
        map_open, &map, 10, 10, mobs, 2, 15);
    if (!stand.found || stand.life != 500 || stand.x != 90 || stand.y != 10) {
        fail("highest", "stood at " + std::to_string(stand.x) + "," +
                            std::to_string(stand.y) + " life " +
                            std::to_string(stand.life));
    }
}

void test_stays_on_highest_when_it_already_covers() {
    const Map map = filled(0, 0, 100, 100, true);
    const poe::sim::RfMob mobs[] = {
        {50, 50, 100},
        {60, 50, 5},
    };
    const poe::sim::RfStand stand =
        poe::sim::pick_rf_stand(map_open, &map, 0, 0, mobs, 2, 30);
    if (!stand.found || stand.x != 50 || stand.y != 50 || stand.covered < 2) {
        fail("on top", "stood at " + std::to_string(stand.x) + "," +
                           std::to_string(stand.y) + " covered " +
                           std::to_string(stand.covered));
    }
}

void test_shifts_to_cover_both() {
    const Map map = filled(0, 0, 120, 120, true);
    const poe::sim::RfMob mobs[] = {
        {40, 40, 1000},
        {80, 40, 10},
    };
    const poe::sim::RfStand stand =
        poe::sim::pick_rf_stand(map_open, &map, 40, 80, mobs, 2, 30);
    const int aura = 30 * 30;
    if (!stand.found || stand.life != 1000 || stand.covered < 2 ||
        dist_sq(stand.x, stand.y, 40, 40) > aura ||
        dist_sq(stand.x, stand.y, 80, 40) > aura) {
        fail("cover", "stood at " + std::to_string(stand.x) + "," +
                          std::to_string(stand.y) + " covered " +
                          std::to_string(stand.covered));
        return;
    }
    // Closer to the high pool than a boundary center (~30 away).
    if (dist_sq(stand.x, stand.y, 40, 40) > 16 * 16) {
        fail("cover", "left the high pool, dist sq " +
                          std::to_string(dist_sq(stand.x, stand.y, 40, 40)));
    }
}

void test_center_covers_the_pack() {
    const Map map = filled(-10, -40, 60, 50, true);
    const poe::sim::RfMob mobs[] = {
        {0, 0, 100},
        {40, 0, 1},
        {20, 30, 1},
    };
    const poe::sim::RfStand stand =
        poe::sim::pick_rf_stand(map_open, &map, 0, -20, mobs, 3, 25);
    const int aura = 25 * 25;
    if (!stand.found || stand.covered != 3 || stand.life != 100 ||
        dist_sq(stand.x, stand.y, 0, 0) > aura ||
        dist_sq(stand.x, stand.y, 40, 0) > aura ||
        dist_sq(stand.x, stand.y, 20, 30) > aura) {
        fail("pack", "stood at " + std::to_string(stand.x) + "," +
                         std::to_string(stand.y) + " covered " +
                         std::to_string(stand.covered));
    }
}

void test_skips_walled_off_anchor() {
    Map map = filled(0, 0, 40, 40, false);
    for (int x = 0; x < 40; ++x) {
        set_open(&map, x, 0, true);
    }
    const poe::sim::RfMob mobs[] = {
        {5, 30, 500},
        {5, 0, 10},
    };
    const poe::sim::RfStand stand =
        poe::sim::pick_rf_stand(map_open, &map, 5, 0, mobs, 2, 20);
    if (!stand.found || stand.life != 10 || stand.y != 0) {
        fail("wall", "stood at " + std::to_string(stand.x) + "," +
                         std::to_string(stand.y) + " life " +
                         std::to_string(stand.life));
    }
}

void test_snaps_off_blocked_cell() {
    Map map = filled(0, 0, 30, 30, true);
    set_open(&map, 10, 10, false);
    const poe::sim::RfMob mobs[] = {{10, 10, 100}};
    const poe::sim::RfStand stand =
        poe::sim::pick_rf_stand(map_open, &map, 0, 0, mobs, 1, 20);
    const int d = dist_sq(stand.x, stand.y, 10, 10);
    if (!stand.found || d == 0 || d > poe::sim::kRfSnapCells * poe::sim::kRfSnapCells ||
        !map_open(&map, stand.x, stand.y)) {
        fail("snap", "stood at " + std::to_string(stand.x) + "," +
                         std::to_string(stand.y));
    }
}

}  // namespace

int main() {
    test_prefers_highest_life();
    test_stays_on_highest_when_it_already_covers();
    test_shifts_to_cover_both();
    test_center_covers_the_pack();
    test_skips_walled_off_anchor();
    test_snaps_off_blocked_cell();
    if (g_fails != 0) {
        std::fprintf(stderr, "%d failed\n", g_fails);
        return 1;
    }
    std::printf("rf stand ok\n");
    return 0;
}
