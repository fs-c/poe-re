#include "sim/loot.hpp"

#include "game/log.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

// Quiet time after the click (and after the last moment of walking to the
// item) before the pickup is judged: the ground list refreshes every 80ms and
// the server confirms a pickup a little after the action ends.
constexpr auto kSettle = std::chrono::milliseconds(600);
// A pending pickup not looked at for this long was dropped for something else
// (an attack): nothing to judge.
constexpr auto kAbandonGap = std::chrono::milliseconds(250);
// Failed pickups in a row that stop looting.
constexpr int kMaxFailures = 2;
// A re-dropped item lands by the one that was clicked.
constexpr float kRedropNear = 30.0f;

bool lower_eq(char a, char b) {
    return std::tolower(static_cast<unsigned char>(a)) ==
           std::tolower(static_cast<unsigned char>(b));
}

float dist(GridPoint a, GridPoint b) {
    const double dx = static_cast<double>(a.x) - b.x;
    const double dy = static_cast<double>(a.y) - b.y;
    return static_cast<float>(std::sqrt(dx * dx + dy * dy));
}

GridPoint at(const GroundItem& item) {
    return {item.grid_x, item.grid_y};
}

}  // namespace

bool glob_match(std::string_view pattern, std::string_view text) {
    std::size_t p = 0;
    std::size_t t = 0;
    std::size_t star = std::string_view::npos;
    std::size_t mark = 0;
    while (t < text.size()) {
        if (p < pattern.size() && pattern[p] == '*') {
            star = p++;
            mark = t;
        } else if (p < pattern.size() &&
                   (pattern[p] == '?' || lower_eq(pattern[p], text[t]))) {
            ++p;
            ++t;
        } else if (star != std::string_view::npos) {
            p = star + 1;
            t = ++mark;
        } else {
            return false;
        }
    }
    while (p < pattern.size() && pattern[p] == '*') {
        ++p;
    }
    return p == pattern.size();
}

bool loot_wanted(const LootConfig& cfg, const GroundItem& item) {
    // An unreadable rarity is not guessed at.
    if (item.rarity < 0) {
        return false;
    }
    for (const auto& rule : cfg.rules) {
        if (item.rarity >= rule.min_rarity &&
            (rule.name.empty() || glob_match(rule.name, item.name)) &&
            (rule.path.empty() || glob_match(rule.path, item.path))) {
            return true;
        }
    }
    return false;
}

std::optional<GroundItem> Looter::tick(const LootConfig& cfg,
                                       const ActivitySnapshot& activity,
                                       GridPoint pos, bool busy,
                                       Clock::time_point now) {
    note_.clear();
    if (!cfg.enabled || cfg.rules.empty()) {
        pending_.reset();
        return std::nullopt;
    }
    if (now - last_tick_ > kAbandonGap) {
        pending_.reset();
    }
    last_tick_ = now;
    if (stopped_) {
        note_ = "looting stopped";
        return std::nullopt;
    }
    if (busy) {
        if (pending_) {
            pending_->busy_at = now;
        }
        note_ = "walking to an item";
        return std::nullopt;
    }

    const auto& ground = activity.ground_items;
    if (pending_) {
        const Pending& p = *pending_;
        if (now - (std::max)(p.issued, p.busy_at) < kSettle) {
            note_ = "picking up " + p.item.name;
            return std::nullopt;
        }
        bool still = false;
        bool redropped = false;
        for (const auto& item : ground) {
            if (item.id == p.item.id) {
                still = true;
            } else if (!p.before.contains(item.id) && item.name == p.item.name &&
                       dist(at(item), at(p.item)) <= kRedropNear) {
                redropped = true;
            }
        }
        if (still || redropped) {
            ++failures_;
            dbg("loot: %s not picked up (%s), %d in a row", p.item.name.c_str(),
                redropped ? "dropped again, inventory full?" : "still there",
                failures_);
            if (failures_ >= kMaxFailures) {
                stopped_ = true;
                dbg("loot: stopped, restart auto-play to loot again");
                pending_.reset();
                note_ = "looting stopped";
                return std::nullopt;
            }
        } else {
            failures_ = 0;
            dbg("loot: picked up %s", p.item.name.c_str());
        }
        pending_.reset();
    }

    const GroundItem* best = nullptr;
    float best_dist = static_cast<float>(cfg.range_cells);
    for (const auto& item : ground) {
        if (!loot_wanted(cfg, item)) {
            continue;
        }
        const float d = dist(at(item), pos);
        if (d <= best_dist) {
            best_dist = d;
            best = &item;
        }
    }
    if (best == nullptr) {
        return std::nullopt;
    }
    Pending p;
    p.item = *best;
    p.issued = now;
    for (const auto& item : ground) {
        p.before.insert(item.id);
    }
    dbg("loot: picking up %s %s at %.0f cells", item_rarity_name(p.item.rarity),
        p.item.name.c_str(), best_dist);
    pending_ = std::move(p);
    return pending_->item;
}

}  // namespace poe::sim
