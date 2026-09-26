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

constexpr int kOffPath = 56;
constexpr int kStuckMove = 8;
constexpr int kClickFloor = 24;
constexpr int kExpand = 25000;
constexpr auto kStuckTime = std::chrono::milliseconds(2000);
constexpr auto kBlockTime = std::chrono::seconds(15);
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
    tour_.set_coverage(cells);
    replan_ = true;
}

void Explorer::reset() {
    running_ = false;
    done_ = false;
    no_route_ = false;
    replan_ = false;
    map_set_ = false;
    was_near_ = false;
    anchor_set_ = false;
    click_set_ = false;
    map_w_ = 0;
    map_h_ = 0;
    cursor_ = 0;
    checked_cursor_ = -1;
    click_cap_ = kExploreClickCap;
    end_covered_ = -1;
    anchor_x_ = 0;
    anchor_y_ = 0;
    click_ = {};
    path_.clear();
    covered_.clear();
    blocked_.clear();
    walk_bits_.clear();
    block_until_.clear();
    anchor_time_ = {};
    next_move_ = {};
    tour_.clear();
}

void Explorer::start() {
    running_ = true;
    done_ = false;
    no_route_ = false;
    replan_ = true;
    was_near_ = false;
    anchor_set_ = false;
    click_set_ = false;
    cursor_ = 0;
    checked_cursor_ = -1;
    click_cap_ = kExploreClickCap;
    end_covered_ = -1;
    click_ = {};
    path_.clear();
}

void Explorer::stop() {
    running_ = false;
    path_.clear();
    click_set_ = false;
    replan_ = false;
}

void Explorer::finish_done() {
    running_ = false;
    done_ = true;
    no_route_ = false;
    path_.clear();
    click_set_ = false;
    replan_ = false;
}

void Explorer::fail_route() {
    running_ = false;
    done_ = false;
    no_route_ = true;
    path_.clear();
    click_set_ = false;
    replan_ = false;
}

void Explorer::accept_path() {
    path_ = tour_.path();
    cursor_ = 0;
    checked_cursor_ = -1;
    was_near_ = false;
    click_cap_ = kExploreClickCap;
    click_set_ = false;
}

bool Explorer::block_cell(int cx, int cy,
                          std::chrono::steady_clock::time_point now) {
    if (cx < 0 || cy < 0 || cx >= tour_.width_c() || cy >= tour_.height_c()) {
        return false;
    }
    const int i = cy * tour_.width_c() + cx;
    if (i < 0 || static_cast<std::size_t>(i) >= blocked_.size()) {
        return false;
    }
    if (tour_.walkable()[static_cast<std::size_t>(i)] == 0) {
        return false;
    }
    blocked_[static_cast<std::size_t>(i)] = 1;
    block_until_[i] = now + kBlockTime;
    return true;
}

int Explorer::count_covered() const {
    int n = 0;
    for (const auto cell : covered_) {
        n += cell != 0 ? 1 : 0;
    }
    return n;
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
    snap->covered_w = tour_.width_c();
    snap->covered_h = tour_.height_c();
    snap->walkable = walk_bits_;
    const int cells = tour_.cell_count();
    if (cells > 0 && static_cast<int>(covered_.size()) == cells) {
        pack_mask(covered_.data(), cells, &snap->covered);
    }
    if (cursor_ >= 0 && cursor_ < static_cast<int>(path_.size())) {
        snap->path.reserve(path_.size() - static_cast<std::size_t>(cursor_));
        for (std::size_t i = static_cast<std::size_t>(cursor_); i < path_.size();
             ++i) {
            snap->path.push_back(ExplorePoint{path_[i].x, path_[i].y});
        }
    }
    snap->has_click = click_set_;
    snap->click = click_;
    const auto exits_s = std::to_string(exits);
    if (!running_) {
        if (no_route_) {
            snap->note = "no route";
        } else if (done_) {
            snap->note = "covered · " + exits_s + " exits";
        } else {
            snap->note = exits_s + " exits";
        }
        return;
    }
    if (tour_.searching() || path_.empty()) {
        snap->note = "planning · " + exits_s + " exits";
    } else {
        snap->note = "exploring · " + exits_s + " exits";
    }
}

ExploreSnapshot Explorer::update(ExploreCommand command,
                                 const poe::ActivitySnapshot& activity,
                                 const poe::SkillsSnapshot* skills,
                                 poe::Actions& actions,
                                 const poe::Game& game,
                                 const poe::PlayerSnapshot& player,
                                 std::chrono::steady_clock::time_point now,
                                 bool hold_move) {
    if (command == ExploreCommand::Stop) {
        stop();
    } else if (command == ExploreCommand::Start) {
        start();
    }

    ExploreSnapshot snap;
    const int exits = exit_count(activity);
    const auto* walk = activity.walk.get();
    const bool walk_ok = walk != nullptr && walk->valid && walk->width > 0 &&
                         walk->height > 0;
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
        tour_.set_map(walk->width, walk->height, walk_open, walk);
        map_w_ = walk->width;
        map_h_ = walk->height;
        map_set_ = true;
        const int cells = tour_.cell_count();
        if (resized || static_cast<int>(covered_.size()) != cells) {
            covered_.assign(static_cast<std::size_t>(cells), 0);
            blocked_.assign(static_cast<std::size_t>(cells), 0);
            block_until_.clear();
        }
        walk_bits_.clear();
        if (cells > 0) {
            pack_mask(tour_.walkable().data(), cells, &walk_bits_);
        }
        replan_ = true;
        path_.clear();
    }

    bool expired = false;
    for (auto it = block_until_.begin(); it != block_until_.end();) {
        if (it->second <= now) {
            const int i = it->first;
            if (i >= 0 && static_cast<std::size_t>(i) < blocked_.size()) {
                blocked_[static_cast<std::size_t>(i)] = 0;
            }
            it = block_until_.erase(it);
            expired = true;
        } else {
            ++it;
        }
    }
    if (expired && !hold_move) {
        replan_ = true;
    }

    if (static_cast<int>(covered_.size()) == tour_.cell_count()) {
        tour_.mark_covered(px, py, covered_.data());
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
    }

    if (replan_ && running_) {
        tour_.begin(covered_.empty() ? nullptr : covered_.data(),
                    blocked_.empty() ? nullptr : blocked_.data(), px, py);
        replan_ = false;
        path_.clear();
        cursor_ = 0;
        was_near_ = false;
        click_set_ = false;
        if (tour_.nothing_left()) {
            finish_done();
        } else if (tour_.no_route()) {
            fail_route();
        } else if (tour_.ready()) {
            accept_path();
        }
    }
    if (running_ && tour_.searching()) {
        tour_.step(kExpand);
        if (tour_.ready()) {
            accept_path();
        } else if (tour_.nothing_left()) {
            finish_done();
        } else if (tour_.no_route()) {
            fail_route();
        }
    }

    const auto key = move_key(skills);
    if (running_ && !hold_move && tour_.ready() && !path_.empty()) {
        int progress = cursor_;
        GridPoint click{};
        const bool have = choose_click(path_, cursor_, GridPoint{px, py}, click_cap_,
                                       walk_open, walk, &click, &progress);
        if (progress > cursor_) {
            cursor_ = progress;
        }
        const int pi = (std::min)(progress, static_cast<int>(path_.size()) - 1);
        const int near = dist_sq(px, py, path_[static_cast<std::size_t>(pi)].x,
                                 path_[static_cast<std::size_t>(pi)].y);
        if (near <= kOffPath * kOffPath) {
            was_near_ = true;
        } else if (was_near_) {
            replan_ = true;
        }

        if (!replan_ && cursor_ - checked_cursor_ >= 8) {
            checked_cursor_ = cursor_;
            if (tour_.missed_behind(cursor_, px, py, covered_.data(),
                                    blocked_.data())) {
                replan_ = true;
            }
        }

        const bool at_end =
            cursor_ >= static_cast<int>(path_.size()) - 1 &&
            dist_sq(px, py, path_.back().x, path_.back().y) <=
                kExploreArrive * kExploreArrive;
        if (!replan_ && at_end) {
            if (tour_.reachable_done(covered_.data(), blocked_.data())) {
                finish_done();
            } else {
                const int covered_n = count_covered();
                if (end_covered_ >= 0 && covered_n <= end_covered_) {
                    finish_done();
                } else {
                    end_covered_ = covered_n;
                    replan_ = true;
                }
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
        } else if (!replan_ && running_ && now - anchor_time_ >= kStuckTime) {
            if (have && click_cap_ > kClickFloor) {
                click_cap_ = (std::max)(kClickFloor, click_cap_ / 2);
                anchor_time_ = now;
            } else {
                const int pcx = px / kExploreCoarse;
                const int pcy = py / kExploreCoarse;
                bool blocked = false;
                if (have) {
                    const int cx = click.x / kExploreCoarse;
                    const int cy = click.y / kExploreCoarse;
                    if (cx != pcx || cy != pcy) {
                        blocked = block_cell(cx, cy, now);
                    }
                }
                if (!blocked && pi + 1 < static_cast<int>(path_.size())) {
                    const auto& ahead = path_[static_cast<std::size_t>(pi + 1)];
                    const int cx = ahead.x / kExploreCoarse;
                    const int cy = ahead.y / kExploreCoarse;
                    if (cx != pcx || cy != pcy) {
                        block_cell(cx, cy, now);
                    }
                }
                click_cap_ = kExploreClickCap;
                anchor_time_ = now;
                replan_ = true;
            }
        }

        if (!running_ || replan_) {
            click_set_ = false;
        } else if (have &&
                   dist_sq(px, py, click.x, click.y) > kExploreArrive * kExploreArrive) {
            const bool changed =
                !click_set_ || click_.x != click.x || click_.y != click.y;
            click_ = ExplorePoint{click.x, click.y};
            click_set_ = true;
            if (key != 0 && (changed || now >= next_move_)) {
                actions.move_to_grid(game, player, key, click.x, click.y);
                next_move_ = now + kMoveInterval;
            }
        } else {
            click_set_ = false;
        }
    } else if (hold_move) {
        click_set_ = false;
    }

    fill(&snap, exits);
    if (running_ && key == 0 && !tour_.searching() && !path_.empty()) {
        snap.note = "no Move skill · " + std::to_string(exits) + " exits";
    }
    return snap;
}

}  // namespace poe::sim
