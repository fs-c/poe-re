#include "sim/loot.hpp"

#include "game/log.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

// Quiet time after the click before the Interact action is taken to be over:
// it only shows up in the skill state a tick or two after the click.
constexpr auto kStart = std::chrono::milliseconds(150);
// Time after the last moment of walking to the item before the pickup is
// judged: the ground list refreshes every 80ms and the server confirms a pickup
// a little after the action ends. The next item is not waited for it.
constexpr auto kSettle = std::chrono::milliseconds(600);
// A walk not looked at for this long was dropped for something else (an
// attack): the item is chosen again.
constexpr auto kAbandonGap = std::chrono::milliseconds(250);
// Failed pickups in a row that stop looting.
constexpr int kMaxFailures = 2;
// A walk that ended further than this from the item (location cells) was cut
// short, not a failed pickup.
constexpr float kReach = 10.0f;
// Walks to one item cut short before it is left alone.
constexpr int kMaxCutShort = 3;
// A re-dropped item lands by the one that was clicked.
constexpr float kRedropNear = 30.0f;

bool lower_eq(char a, char b) {
    return std::tolower(static_cast<unsigned char>(a)) ==
           std::tolower(static_cast<unsigned char>(b));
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

bool loot_wanted(const AutoPlayConfig& cfg, const GroundItem& item) {
    for (const auto& rule : cfg.loot_rules) {
        if (item.rarity >= rule.min_rarity &&
            (rule.name.empty() || glob_match(rule.name, item.name)) &&
            (rule.path.empty() || glob_match(rule.path, item.path))) {
            return true;
        }
    }
    return false;
}

void Looter::judge(const std::vector<GroundItem>& ground, Clock::time_point now) {
    for (std::size_t i = 0; i < settling_.size() && !stopped_;) {
        const Pending& p = settling_[i];
        if (now - p.last < kSettle) {
            ++i;
            continue;
        }
        bool still = false;
        bool redropped = false;
        for (const auto& item : ground) {
            if (item.id == p.item.id) {
                still = true;
            } else if (!p.before.contains(item.id) && item.name == p.item.name &&
                       dist(item.at, p.item.at) <= kRedropNear) {
                redropped = true;
            }
        }
        const float away = dist(p.end, p.item.at);
        if (redropped || (still && away <= kReach)) {
            ++failures_;
            dbg("loot: %s not picked up (%s), %d in a row", p.item.name.c_str(),
                redropped ? "dropped again, inventory full?" : "still there",
                failures_);
            if (failures_ >= kMaxFailures) {
                stopped_ = true;
                dbg("loot: stopped, restart auto-play to loot again");
            }
        } else if (still) {
            dbg("loot: %s walk cut short %.0f cells away, try %d", p.item.name.c_str(),
                away, ++cut_short_[p.item.id]);
        } else {
            failures_ = 0;
            dbg("loot: picked up %s", p.item.name.c_str());
        }
        settling_.erase(settling_.begin() + static_cast<std::ptrdiff_t>(i));
    }
    if (stopped_) {
        walking_.reset();
        settling_.clear();
    }
}

std::optional<GroundItem> Looter::tick(const AutoPlayConfig& cfg,
                                       const ActivitySnapshot& activity,
                                       GridPoint pos, bool busy,
                                       Clock::time_point now) {
    note_.clear();
    if (!cfg.loot || cfg.loot_rules.empty()) {
        walking_.reset();
        settling_.clear();
        return std::nullopt;
    }
    if (now - last_tick_ > kAbandonGap) {
        walking_.reset();
    }
    last_tick_ = now;
    if (stopped_) {
        note_ = "looting stopped";
        return std::nullopt;
    }

    const auto& ground = activity.ground_items;
    judge(ground, now);
    if (stopped_) {
        note_ = "looting stopped";
        return std::nullopt;
    }
    if (busy) {
        if (walking_) {
            walking_->last = now;
        }
        note_ = "walking to an item";
        return std::nullopt;
    }
    if (walking_) {
        if (now - walking_->last < kStart) {
            note_ = "picking up " + walking_->item.name;
            return std::nullopt;
        }
        // The walk is over; the verdict comes later, the next item now.
        walking_->end = pos;
        settling_.push_back(std::move(*walking_));
        walking_.reset();
    }

    const auto skipped = [&](const GroundItem& item) {
        const auto it = cut_short_.find(item.id);
        return (it != cut_short_.end() && it->second >= kMaxCutShort) ||
               std::any_of(settling_.begin(), settling_.end(),
                           [&](const Pending& p) { return p.item.id == item.id; });
    };
    const GroundItem* best = nullptr;
    float best_dist = static_cast<float>(cfg.loot_range);
    for (const auto& item : ground) {
        if (!loot_wanted(cfg, item) || skipped(item)) {
            continue;
        }
        const float d = dist(item.at, pos);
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
    p.last = now;
    for (const auto& item : ground) {
        p.before.insert(item.id);
    }
    dbg("loot: picking up %s %s at %.0f cells", kRarityNames[p.item.rarity],
        p.item.name.c_str(), best_dist);
    walking_ = std::move(p);
    return walking_->item;
}

}  // namespace poe::sim
