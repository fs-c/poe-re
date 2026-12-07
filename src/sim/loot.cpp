#include "sim/loot.hpp"

#include "sim/beliefs.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

// Quiet time (no Interact action, no getting closer) after which the walk is
// taken to be over: the action only shows up a tick or two after the click.
// Closer is by more than kCloser location cells a tick.
constexpr auto kStart = belief::kInteractShows;
constexpr float kCloser = 0.5f;
// Time after the last moment of walking to the item before the pickup is
// judged. The next item is not waited for it.
constexpr auto kSettle = belief::kItemSettles;
// Failed pickups in a row that stop looting.
constexpr int kMaxFailures = 2;
// A walk that ended further than this from the item (location cells) was cut
// short, not a failed pickup.
constexpr float kReach = belief::kItemReach;
// Walks to one item cut short before it is left alone.
constexpr int kMaxCutShort = 3;
// A re-dropped item lands by the one that was clicked.
constexpr float kRedropNear = 30.0f;
// Location cells from the item it is clicked within; the game walks the rest.
constexpr float kClickNear = belief::kItemClickRange;
// Seconds a pickup takes once there.
constexpr float kPickup = 0.3f;

TaskKey loot_key(const GroundItem& item) {
    return {TaskKind::Loot, item.id, item.at};
}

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

std::optional<float> loot_worth(const AutoPlayConfig& cfg, const GroundItem& item) {
    std::optional<float> worth;
    for (const auto& rule : cfg.loot_rules) {
        if (item.rarity >= rule.min_rarity &&
            (rule.name.empty() || glob_match(rule.name, item.name)) &&
            (rule.path.empty() || glob_match(rule.path, item.path))) {
            worth = (std::max)(worth.value_or(0.0f), rule.worth);
        }
    }
    return worth;
}

void Looter::judge(const std::vector<GroundItem>& ground, EntityMemory& memory,
                   Clock::time_point now) {
    Memo& looting = memory[kind_key(TaskKind::Loot)];
    for (std::size_t i = 0; i < settling_.size() && looting.gave_up == nullptr;) {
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
        if (redropped || (still && away <= kReach && !p.preempted)) {
            ++looting.failures;
            auto e = interact_event("missed", "item", p.item.id, p.item.at);
            e.add("name", p.item.name).add("why", redropped ? "dropped again" : "still there");
            e.add("streak", looting.failures);
            events().write(std::move(e));
            if (looting.failures >= kMaxFailures) {
                // Until auto-play is started again.
                looting.gave_up = kGaveUpPickups;
                auto g = interact_event("gave_up_kind", "item", p.item.id, p.item.at);
                g.add("streak", looting.failures);
                events().write(std::move(g));
            }
        } else if (still) {
            Memo& m = memory[loot_key(p.item)];
            count_try(m, Try::CutShort, kMaxFailures, kMaxCutShort);
            auto e = interact_event("cut_short", "item", p.item.id, p.item.at);
            e.add("name", p.item.name).add("away", away).add("n", m.cut_short);
            events().write(std::move(e));
        } else {
            looting.failures = 0;
            auto e = interact_event("took", "item", p.item.id, p.item.at);
            e.add("name", p.item.name);
            events().write(std::move(e));
        }
        settling_.erase(settling_.begin() + static_cast<std::ptrdiff_t>(i));
    }
    if (looting.gave_up != nullptr) {
        walking_.reset();
        settling_.clear();
    }
}

void Looter::settle(GridPoint end, bool preempted) {
    walking_->end = end;
    walking_->preempted = preempted;
    settling_.push_back(std::move(*walking_));
    walking_.reset();
}

void Looter::preempted(GridPoint pos) {
    if (walking_) {
        settle(pos, true);
    }
}

bool Looter::stopped(const EntityMemory& memory) {
    const Memo* m = memory.find(kind_key(TaskKind::Loot));
    return m != nullptr && m->gave_up != nullptr;
}

void Looter::propose(const World& w, EntityMemory& memory, std::vector<Task>& out) {
    if (!w.cfg.loot || w.cfg.loot_rules.empty()) {
        walking_.reset();
        settling_.clear();
        return;
    }
    const auto& ground = w.activity.ground_items;
    judge(ground, memory, w.now);
    if (stopped(memory)) {
        Task t;
        t.key = {TaskKind::Loot, 0, {}};
        t.label = "looting";
        t.why_not = "stopped: pickups failed (inventory full?)";
        out.push_back(std::move(t));
        return;
    }
    for (const auto& item : ground) {
        const auto worth = loot_worth(w.cfg, item);
        if (!worth || *worth <= 0.0f ||
            std::any_of(settling_.begin(), settling_.end(),
                        [&](const Pending& p) { return p.item.id == item.id; })) {
            continue;
        }
        Task t;
        t.key = loot_key(item);
        t.at = item.at;
        t.label = item.name;
        t.worth = *worth;
        if (const Memo* m = memory.find(t.key); m != nullptr && m->gave_up != nullptr) {
            t.why_not = m->gave_up;
        } else if (const auto detour = w.detour(item.at)) {
            t.cost_s = w.time_s(*detour) + kPickup;
        } else {
            t.why_not = "no way there";
        }
        out.push_back(std::move(t));
    }
}

Intent Looter::run(const World& w, const Task& task, EntityMemory& memory) {
    Intent in;
    in.mode = PilotMode::Loot;
    in.note = task.label;
    const auto& ground = w.activity.ground_items;
    const auto it = std::find_if(ground.begin(), ground.end(), [&](const GroundItem& item) {
        return loot_key(item) == task.key;
    });
    if (it == ground.end()) {
        return in;
    }
    if (walking_ && walking_->item.id == it->id) {
        const float away = dist(w.pos, it->at);
        const bool closer = away < walking_->away - kCloser;
        walking_->away = away;
        if (w.interacting || closer) {
            walking_->last = w.now;
            in.note = "walking to " + it->name;
            return in;
        }
        if (w.now - walking_->last < kStart) {
            in.note = "picking up " + it->name;
            return in;
        }
        // The walk is over; the verdict comes later, the next item now.
        settle(w.pos, false);
        return in;
    }
    if (walking_) {
        settle(w.pos, true);
    }
    if (dist(w.pos, it->at) > kClickNear) {
        if (const auto aim = w.step_to(it->at)) {
            in.what = Intent::Do::Move;
            in.at = *aim;
            in.note = "going to " + it->name;
        }
        return in;
    }
    if (!w.can_cast) {
        return in;
    }
    Pending p;
    p.item = *it;
    p.last = w.now;
    p.away = dist(w.pos, it->at);
    for (const auto& item : ground) {
        p.before.insert(item.id);
    }
    Memo& m = memory[task.key];
    if (m.first == Clock::time_point{}) {
        m.first = w.now;
    }
    auto e = interact_event("try", "item", it->id, it->at);
    e.add("name", it->name).add("rarity", kRarityNames[it->rarity]).add("d", dist(w.pos, it->at));
    events().write(std::move(e));
    walking_ = std::move(p);
    in.what = Intent::Do::Interact;
    in.entity = it->id;
    in.at = it->at;
    return in;
}

}  // namespace poe::sim
