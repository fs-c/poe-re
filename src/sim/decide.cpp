#include "sim/decide.hpp"

#include "sim/beliefs.hpp"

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
// Moves that keep the player within kStallMove cells for kStall are stalled.
constexpr float kStallMove = belief::kMoveTakesCells;
constexpr auto kStall = belief::kMoveTakes;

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
        case TaskKind::Learn:
            return "learn";
        case TaskKind::Door:
            return "door";
    }
    return "?";
}

std::optional<TaskKind> task_kind_named(std::string_view name) {
    for (const auto k : {TaskKind::Leave, TaskKind::Kill, TaskKind::Loot, TaskKind::Activate,
                         TaskKind::Guard, TaskKind::Explore, TaskKind::Learn,
                          TaskKind::Door}) {
        if (name == task_kind_name(k)) {
            return k;
        }
    }
    return std::nullopt;
}

const char* gave_up_named(std::string_view text) {
    for (const char* known : {kGaveUpCutShort, kGaveUpClicks, kGaveUpStayed, kGaveUpBudget,
                              kGaveUpStalled, kGaveUpPickups, kGaveUpKind}) {
        if (text == known) {
            return known;
        }
    }
    return nullptr;
}

Event interact_event(const char* what, const char* on, int id, GridPoint at) {
    auto e = events().event("interact");
    e.add("what", what).add("on", on).add("id", id).add("at", at);
    return e;
}

bool count_try(Memo& m, Try t, int max_failures, int max_cut_short) {
    switch (t) {
        case Try::Took:
            m.failures = 0;
            m.cut_short = 0;
            return false;
        case Try::Failed:
            if (++m.failures >= max_failures && m.gave_up == nullptr) {
                m.gave_up = kGaveUpClicks;
                return true;
            }
            return false;
        case Try::CutShort:
            if (++m.cut_short >= max_cut_short && m.gave_up == nullptr) {
                m.gave_up = kGaveUpCutShort;
                return true;
            }
            return false;
    }
    return false;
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

const char* intent_name(Intent::Do what) {
    switch (what) {
        case Intent::Do::Wait:
            return "wait";
        case Intent::Do::Move:
            return "move";
        case Intent::Do::Cast:
            return "cast";
        case Intent::Do::Interact:
            return "interact";
        case Intent::Do::Route:
            return "route";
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
        case PilotMode::Learn:
            return "learn";
    }
    return "?";
}

PilotMode pilot_mode_named(std::string_view name) {
    for (int m = 0; m <= static_cast<int>(PilotMode::Learn); ++m) {
        if (name == pilot_mode_name(static_cast<PilotMode>(m))) {
            return static_cast<PilotMode>(m);
        }
    }
    return PilotMode::Off;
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
        if (m.stalled_until != Clock::time_point{}) {
            m.stalled_until += gap;
        }
    }
}

std::size_t TaskKeyHash::operator()(const TaskKey& k) const {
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
    const float cap = model.aim_cap;
    if (nav.line_open(pos, goal)) {
        // A click further out than the aim cap is dropped: that far along the line.
        const float d = dist(pos, goal);
        if (d <= cap) {
            return goal;
        }
        const float f = cap / d;
        return GridPoint{pos.x + static_cast<int>(std::lround((goal.x - pos.x) * f)),
                         pos.y + static_cast<int>(std::lround((goal.y - pos.y) * f))};
    }
    const auto path = around.path(goal);
    for (std::size_t i = path.size(); i-- > 0;) {
        const bool step = dist(path[i], pos) >= kMinStep || i + 1 == path.size();
        if (dist(path[i], pos) <= cap && nav.line_open(pos, path[i]) && step) {
            return path[i];
        }
    }
    // No straight line gets anywhere: the player stands where the walk grid
    // has wall (against one, its cells a notch short). The furthest point of
    // the way within reach; the game walks round what is in between.
    for (std::size_t i = path.size(); i-- > 0;) {
        if (dist(path[i], pos) <= cap &&
            (dist(path[i], pos) >= kMinStep || i + 1 == path.size())) {
            return path[i];
        }
    }
    return std::nullopt;
}

bool StallWatch::tick(const TaskKey& key, bool moving, GridPoint pos, Clock::time_point now) {
    if (!moving) {
        key_.reset();
        return false;
    }
    if (!key_ || !(*key_ == key) || dist(pos, from_) > kStallMove) {
        key_ = key;
        from_ = pos;
        since_ = now;
        return false;
    }
    if (now - since_ < kStall) {
        return false;
    }
    key_.reset();
    return true;
}

}  // namespace poe::sim
