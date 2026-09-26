#pragma once

#include "game/activity.hpp"
#include "sim/explore_plan.hpp"

#include <chrono>
#include <cstdint>
#include <string>
#include <unordered_map>
#include <vector>

namespace poe {
class Actions;
class Game;
struct PlayerSnapshot;
struct SkillsSnapshot;
}  // namespace poe

namespace poe::sim {

struct ExplorePoint {
    std::int32_t x = 0;
    std::int32_t y = 0;
};

// Planned path is in location cells, same space as the walk grid.
// `covered` / `walkable` are bitsets over the coarse grid (row-major).
struct ExploreSnapshot {
    bool running = false;
    bool done = false;
    std::string note;
    std::vector<ExplorePoint> path;
    ExplorePoint click{};
    bool has_click = false;
    int coarse = kExploreCoarse;
    int covered_w = 0;
    int covered_h = 0;
    std::vector<std::uint8_t> covered;
    std::vector<std::uint8_t> walkable;
};

enum class ExploreCommand { None, Start, Stop };

struct ExploreConfig {
    int poi_distance = kPoiDistance;
};

// Covers the walkable grid so the server streams every exit, then stops.
// Started and stopped from the map window. Not saved.
// Coverage is stamped from the player position even while explore is off.
// A restart keeps that coverage and plans whatever is still open.
// Combat holds movement; coverage already walked stays covered.
class Explorer {
   public:
    void reset();
    void set_poi_distance(int cells);
    [[nodiscard]] bool running() const { return running_; }
    ExploreSnapshot update(ExploreCommand command,
                           const poe::ActivitySnapshot& activity,
                           const poe::SkillsSnapshot* skills,
                           poe::Actions& actions,
                           const poe::Game& game,
                           const poe::PlayerSnapshot& player,
                           std::chrono::steady_clock::time_point now,
                           bool hold_move = false);

   private:
    void start();
    void stop();
    void finish_done();
    void fail_route();
    void accept_path();
    bool block_cell(int cx, int cy, std::chrono::steady_clock::time_point now);
    [[nodiscard]] int count_covered() const;
    [[nodiscard]] std::uint16_t move_key(const poe::SkillsSnapshot* skills) const;
    void fill(ExploreSnapshot* snap, int exits) const;

    int poi_distance_ = kPoiDistance;
    bool running_ = false;
    bool done_ = false;
    bool no_route_ = false;
    bool replan_ = false;
    bool map_set_ = false;
    bool was_near_ = false;
    bool anchor_set_ = false;
    bool click_set_ = false;
    int map_w_ = 0;
    int map_h_ = 0;
    int cursor_ = 0;
    int checked_cursor_ = -1;
    int click_cap_ = kExploreClickCap;
    int end_covered_ = -1;
    int anchor_x_ = 0;
    int anchor_y_ = 0;
    ExplorePoint click_{};
    std::vector<GridPoint> path_;
    std::vector<std::uint8_t> covered_;
    std::vector<std::uint8_t> blocked_;
    std::vector<std::uint8_t> walk_bits_;
    std::unordered_map<int, std::chrono::steady_clock::time_point> block_until_;
    std::chrono::steady_clock::time_point anchor_time_{};
    std::chrono::steady_clock::time_point next_move_{};
    TourSearch tour_;
};

}  // namespace poe::sim
