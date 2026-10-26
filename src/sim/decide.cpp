#include "sim/decide.hpp"

#include <algorithm>
#include <cmath>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

// A challenger's rate has to beat the current task's by this factor; by
// kCutMargin while cutting it would throw work away.
constexpr float kSwitchMargin = 1.3f;
constexpr float kCutMargin = 2.0f;
// A task just started keeps going this long whatever turns up.
constexpr auto kCommit = std::chrono::milliseconds(300);
// No task is quicker than this: a rate stays finite.
constexpr float kMinCost = 0.2f;

}  // namespace

const char* task_kind_name(TaskKind kind) {
    switch (kind) {
        case TaskKind::Leave:
            return "leave";
        case TaskKind::Kill:
            return "kill";
        case TaskKind::Loot:
            return "loot";
        case TaskKind::Activate:
            return "activate";
        case TaskKind::Guard:
            return "guard";
        case TaskKind::Explore:
            return "explore";
    }
    return "?";
}

const char* lock_name(Lock lock) {
    switch (lock) {
        case Lock::Free:
            return "free";
        case Lock::Costly:
            return "costly";
        case Lock::Atomic:
            return "atomic";
    }
    return "?";
}

const char* pilot_mode_name(PilotMode mode) {
    switch (mode) {
        case PilotMode::Off:
            return "off";
        case PilotMode::Paused:
            return "game paused";
        case PilotMode::Manual:
            return "manual control";
        case PilotMode::Waiting:
            return "waiting";
        case PilotMode::Leave:
            return "leave";
        case PilotMode::Attack:
            return "attack";
        case PilotMode::Stay:
            return "stay";
        case PilotMode::Space:
            return "space";
        case PilotMode::Door:
            return "door";
        case PilotMode::Loot:
            return "loot";
        case PilotMode::Activate:
            return "activate";
        case PilotMode::Route:
            return "route";
    }
    return "?";
}

DecisionTrace Arbiter::choose(std::vector<Task> tasks, Lock lock, Clock::time_point now) {
    DecisionTrace d;
    d.lock = lock;
    d.tasks = std::move(tasks);
    auto& ts = d.tasks;
    // The wanted ones of the highest tier there is.
    Tier top = Tier::Normal;
    bool any = false;
    for (auto& t : ts) {
        t.rate = (t.worth - t.risk) / (std::max)(t.cost_s, kMinCost);
        if (t.why_not == nullptr && t.rate > 0.0f) {
            top = !any || t.tier > top ? t.tier : top;
            any = true;
        }
    }
    const auto candidate = [&](const Task& t) {
        return t.why_not == nullptr && t.rate > 0.0f && t.tier == top;
    };
    int best = -1;
    int cur = -1;
    for (int i = 0; i < static_cast<int>(ts.size()); ++i) {
        const Task& t = ts[static_cast<std::size_t>(i)];
        if (!candidate(t)) {
            continue;
        }
        if (best < 0 || t.rate > ts[static_cast<std::size_t>(best)].rate) {
            best = i;
        }
        if (current_ && t.key == *current_) {
            cur = i;
        }
    }
    if (best < 0) {
        current_.reset();
        d.why = "nothing to do";
        return d;
    }
    if (cur >= 0) {
        const float margin = lock == Lock::Costly ? kCutMargin : kSwitchMargin;
        if (now - since_ < kCommit) {
            d.chosen = cur;
            d.why = "just started";
            return d;
        }
        if (best == cur || ts[static_cast<std::size_t>(best)].rate <=
                               ts[static_cast<std::size_t>(cur)].rate * margin) {
            d.chosen = cur;
            d.why = best == cur ? "best" : "kept: none better by the margin";
            return d;
        }
        d.why = "better by the margin";
    } else if (!current_) {
        d.why = "best";
    } else {
        // The current one was outranked, or is no longer on offer.
        const bool listed = std::any_of(ts.begin(), ts.end(), [&](const Task& t) {
            return t.key == *current_ && t.why_not == nullptr && t.rate > 0.0f;
        });
        d.why = listed ? "outranked" : "best, the last one is over";
    }
    d.chosen = best;
    current_ = ts[static_cast<std::size_t>(best)].key;
    since_ = now;
    return d;
}

float Memo::invested_s(Clock::time_point now) const {
    return first == Clock::time_point{} ? 0.0f
                                        : std::chrono::duration<float>(now - first).count();
}

const Memo* EntityMemory::find(const TaskKey& key) const {
    const auto it = memos_.find(key);
    return it == memos_.end() ? nullptr : &it->second;
}

void EntityMemory::shift(Clock::duration gap) {
    for (auto& [key, m] : memos_) {
        (void)key;
        if (m.first != Clock::time_point{}) {
            m.first += gap;
        }
    }
}

std::size_t EntityMemory::Hash::operator()(const TaskKey& k) const {
    std::size_t h = static_cast<std::size_t>(k.kind);
    h = h * 1000003u ^ static_cast<std::uint32_t>(k.id);
    h = h * 1000003u ^ static_cast<std::uint32_t>(k.place.x);
    h = h * 1000003u ^ static_cast<std::uint32_t>(k.place.y);
    return h;
}

std::optional<float> World::detour(GridPoint p, float within) const {
    const auto there = around.to(p);
    if (!there) {
        return std::nullopt;
    }
    const float go = (std::max)(0.0f, *there - within);
    if (ahead.empty()) {
        return go;
    }
    // Back onto the route where it would have been anyway; beyond what the
    // field covers, as far back as there.
    const auto back = ahead.to(p);
    const auto skipped = ahead.to(pos);
    if (!back || !skipped) {
        return 2.0f * go;
    }
    return (std::max)(0.0f, go + (std::max)(0.0f, *back - within) - *skipped);
}

std::optional<GridPoint> World::step_to(GridPoint goal) const {
    if (nav.line_open(pos, goal)) {
        return goal;
    }
    const auto path = around.path(goal);
    for (std::size_t i = path.size(); i-- > 0;) {
        if (dist(path[i], pos) <= static_cast<float>(kAimCap) &&
            nav.line_open(pos, path[i])) {
            return path[i];
        }
    }
    return std::nullopt;
}

}  // namespace poe::sim
