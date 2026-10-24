#include "sim/explore.hpp"

#include "game/actions.hpp"
#include "game/offsets.hpp"
#include "game/player.hpp"
#include "game/skills.hpp"

#include <algorithm>
#include <string>
#include <utility>

namespace poe::sim {
namespace {

constexpr int kStuckMove = 8;
constexpr int kClickFloor = 16;
// Coarse cells expanded per tick. Each one flood-fills a single 8x8 block.
constexpr int kPlanBudget = 8000;
constexpr auto kStuckTime = std::chrono::milliseconds(2000);
constexpr auto kMoveInterval = std::chrono::milliseconds(450);

int dist_sq(int ax, int ay, int bx, int by) {
    const long long dx = static_cast<long long>(ax) - bx;
    const long long dy = static_cast<long long>(ay) - by;
    const long long d = dx * dx + dy * dy;
    if (d > 0x7fffffffLL) {
        return 0x7fffffff;
    }
    return static_cast<int>(d);
}

int exit_count(const poe::ActivitySnapshot& activity) {
    int n = 0;
    for (const auto& poi : activity.pois) {
        if (poi.kind == poe::MapPoiKind::Exit) {
            ++n;
        }
    }
    return n;
}

bool walk_open(const void* ctx, int x, int y) {
    return static_cast<const poe::WalkMap*>(ctx)->nibble(x, y) != 0;
}

void pack_mask(const std::uint8_t* src, int n, std::vector<std::uint8_t>* dst) {
    dst->assign(static_cast<std::size_t>((n + 7) / 8), 0);
    for (int i = 0; i < n; ++i) {
        if (src[i] != 0) {
            (*dst)[static_cast<std::size_t>(i >> 3)] |=
                static_cast<std::uint8_t>(1u << (i & 7));
        }
    }
}

}  // namespace

void Explorer::set_poi_distance(int cells) {
    cells = std::clamp(cells, kPoiDistanceMin, kPoiDistanceMax);
    if (cells == poi_distance_) {
        return;
    }
    poi_distance_ = cells;
    map_.set_coverage(cells);
    replan_ = true;
}

void Explorer::reset() {
    running_ = false;
    done_ = false;
    no_route_ = false;
    replan_ = false;
    map_set_ = false;
    anchor_set_ = false;
    click_set_ = false;
    held_ = false;
    map_w_ = 0;
    map_h_ = 0;
    click_cap_ = kExploreClickCap;
    path_i_ = 0;
    click_ = {};
    path_.clear();
    covered_.clear();
    walk_bits_.clear();
    anchor_time_ = {};
    next_move_ = {};
    anchor_x_ = 0;
    anchor_y_ = 0;
    map_.clear();
}

void Explorer::start() {
    running_ = true;
    done_ = false;
    no_route_ = false;
    replan_ = true;
    anchor_set_ = false;
    click_set_ = false;
    click_cap_ = kExploreClickCap;
    path_i_ = 0;
    click_ = {};
    path_.clear();
}

void Explorer::stop() {
    running_ = false;
    path_.clear();
    path_i_ = 0;
    click_set_ = false;
    replan_ = false;
}

void Explorer::finish_done() {
    running_ = false;
    done_ = true;
    no_route_ = false;
    path_.clear();
    path_i_ = 0;
    click_set_ = false;
    replan_ = false;
}

void Explorer::fail_route() {
    running_ = false;
    done_ = false;
    no_route_ = true;
    path_.clear();
    path_i_ = 0;
    click_set_ = false;
    replan_ = false;
}

std::uint16_t Explorer::move_key(const poe::SkillsSnapshot* skills) const {
    if (skills == nullptr) {
        return 0;
    }
    for (const auto& skill : skills->skills) {
        if (skill.id == poe::off::kSkillIdMove && skill.flags != 0) {
            return skill.flags;
        }
    }
    return 0;
}

void Explorer::fill(ExploreSnapshot* snap, int exits) const {
    snap->running = running_;
    snap->done = done_;
    snap->coarse = kExploreCoarse;
    snap->covered_w = map_.width_c();
    snap->covered_h = map_.height_c();
    snap->walkable = walk_bits_;
    const int cells = map_.cell_count();
    if (cells > 0 && static_cast<int>(covered_.size()) == cells) {
        pack_mask(covered_.data(), cells, &snap->covered);
    }
    snap->path.reserve(path_.size());
    for (const auto& point : path_) {
        snap->path.push_back(ExplorePoint{point.x, point.y});
    }
    snap->has_click = click_set_;
    snap->click = click_;
    const auto exits_s = std::to_string(exits);
    if (!running_) {
        if (no_route_) {
            snap->note = map_.cell_count() == 0 ? "map too large" : "no route";
        } else if (done_) {
            snap->note = "covered · " + exits_s + " exits";
        } else {
            snap->note = exits_s + " exits";
        }
        return;
    }
    if (path_.empty()) {
        snap->note = "planning · " + exits_s + " exits";
    } else {
        snap->note = "exploring · " + exits_s + " exits";
    }
}

ExploreSnapshot Explorer::update(ExploreCommand command, const poe::ActivitySnapshot& activity,
                                 const poe::SkillsSnapshot* skills, poe::Actions& actions,
                                 const poe::Game& game, const poe::PlayerSnapshot& player,
                                 std::chrono::steady_clock::time_point now, bool hold_move) {
    if (command == ExploreCommand::Stop) {
        stop();
    } else if (command == ExploreCommand::Start) {
        start();
    }

    ExploreSnapshot snap;
    const int exits = exit_count(activity);
    const auto* walk = activity.walk.get();
    const bool walk_ok =
        walk != nullptr && walk->valid && walk->width > 0 && walk->height > 0;
    if (!activity.valid || !walk_ok) {
        fill(&snap, exits);
        if (running_ && !walk_ok) {
            snap.note = "no walk grid";
        } else if (running_ && !activity.valid) {
            snap.note = "no position";
        }
        return snap;
    }

    const int px = activity.grid_x;
    const int py = activity.grid_y;
    if (!map_set_ || map_w_ != walk->width || map_h_ != walk->height) {
        const bool resized = map_set_ && (map_w_ != walk->width || map_h_ != walk->height);
        map_.set_map(walk->width, walk->height, walk_open, walk);
        map_w_ = walk->width;
        map_h_ = walk->height;
        map_set_ = true;
        const int cells = map_.cell_count();
        if (resized || static_cast<int>(covered_.size()) != cells) {
            covered_.assign(static_cast<std::size_t>(cells), 0);
        }
        walk_bits_.clear();
        if (cells > 0) {
            pack_mask(map_.walkable().data(), cells, &walk_bits_);
        }
        replan_ = true;
        path_.clear();
    }

    if (static_cast<int>(covered_.size()) == map_.cell_count()) {
        map_.mark_covered(px, py, covered_.data());
    }

    if (!running_) {
        fill(&snap, exits);
        return snap;
    }

    if (hold_move) {
        anchor_x_ = px;
        anchor_y_ = py;
        anchor_time_ = now;
        anchor_set_ = true;
        held_ = true;
        click_set_ = false;
    } else if (held_) {
        held_ = false;
        replan_ = true;
    }

    const bool at_end =
        !path_.empty() && path_i_ + 1 >= static_cast<int>(path_.size()) &&
        dist_sq(px, py, path_.back().x, path_.back().y) <= kExploreArrive * kExploreArrive;
    if (at_end) {
        const int goal = map_.goal();
        if (goal >= 0 && static_cast<std::size_t>(goal) < covered_.size()) {
            covered_[static_cast<std::size_t>(goal)] = 1;
        }
        replan_ = true;
    }

    if (replan_) {
        map_.begin(covered_.empty() ? nullptr : covered_.data(), px, py, walk_open, walk);
        replan_ = false;
        path_.clear();
        path_i_ = 0;
        click_set_ = false;
    }
    if (running_ && map_.searching()) {
        map_.step(kPlanBudget, walk_open, walk);
    }
    if (running_ && !map_.searching() && path_.empty()) {
        if (map_.nothing_left()) {
            finish_done();
        } else if (map_.no_route()) {
            fail_route();
        } else if (map_.ready()) {
            path_ = map_.path();
            anchor_x_ = px;
            anchor_y_ = py;
            anchor_time_ = now;
            anchor_set_ = true;
        }
    }

    const auto key = move_key(skills);
    if (running_ && !path_.empty() && !hold_move) {
        GridPoint click{};
        const bool have = choose_click(path_, GridPoint{px, py}, click_cap_, walk_open, walk,
                                       &click, nullptr, &path_i_) &&
                          line_walkable(px, py, click.x, click.y, walk_open, walk);
        if (!have) {
            click_set_ = false;
        } else {
            const bool changed = !click_set_ || click_.x != click.x || click_.y != click.y;
            click_ = ExplorePoint{click.x, click.y};
            click_set_ = true;
            if (key != 0 && (changed || now >= next_move_)) {
                actions.move_to_grid(game, player, key, click.x, click.y);
                next_move_ = now + kMoveInterval;
            }
        }

        if (!anchor_set_) {
            anchor_x_ = px;
            anchor_y_ = py;
            anchor_time_ = now;
            anchor_set_ = true;
        } else if (dist_sq(px, py, anchor_x_, anchor_y_) >= kStuckMove * kStuckMove) {
            anchor_x_ = px;
            anchor_y_ = py;
            anchor_time_ = now;
            click_cap_ = kExploreClickCap;
        } else if (now - anchor_time_ >= kStuckTime) {
            anchor_time_ = now;
            if (click_cap_ > kClickFloor) {
                click_cap_ = (std::max)(kClickFloor, click_cap_ / 2);
            } else {
                click_cap_ = kExploreClickCap;
                replan_ = true;
            }
        }
    }

    fill(&snap, exits);
    if (running_ && hold_move) {
        snap.note = "paused · " + std::to_string(exits) + " exits";
    } else if (running_ && key == 0 && !path_.empty()) {
        snap.note = "no Move skill · " + std::to_string(exits) + " exits";
    }
    return snap;
}

}  // namespace poe::sim
