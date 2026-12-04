#include "sim/pilot.hpp"

#include "game/log.hpp"
#include "game/offsets.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <string>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

// Ticks further apart than this mean the game was not running (paused).
constexpr auto kTickGap = std::chrono::milliseconds(250);
// Walking distances: how far out (location cells), from how far along the
// route, and how far their origin moves before they are built again.
constexpr float kAroundField = 300.0f;
constexpr float kAheadField = 450.0f;
constexpr float kAnchorAhead = 150.0f;
constexpr float kAroundMove = 6.0f;
constexpr float kAheadMove = 16.0f;
// Exploring: worth a point a second, by definition.
constexpr float kExploreRate = 1.0f;
// A task whose moves stalled is left alone this long, and given up after
// kMaxStalls. Exploring has the Explorer's own stuck handling; fleeing is
// never left alone.
constexpr auto kStallBan = std::chrono::seconds(4);
constexpr int kMaxStalls = 3;

// The Trainer stands waiting for a skill on purpose.
bool stall_watched(TaskKind kind) {
    return kind != TaskKind::Explore && kind != TaskKind::Leave && kind != TaskKind::Learn;
}

PilotMode mode_of(TaskKind kind) {
    switch (kind) {
        case TaskKind::Leave:
            return PilotMode::Leave;
        case TaskKind::Kill:
            return PilotMode::Attack;
        case TaskKind::Loot:
            return PilotMode::Loot;
        case TaskKind::Activate:
        case TaskKind::Guard:
            return PilotMode::Activate;
        case TaskKind::Learn:
            return PilotMode::Learn;
        case TaskKind::Explore:
            break;
    }
    return PilotMode::Route;
}

std::string decision_json(const DecisionTrace& d) {
    const auto entry = [](const Task& t) {
        char buf[160];
        std::snprintf(buf, sizeof(buf),
                      "{\"do\":\"%s\",\"what\":\"%s\",\"worth\":%.1f,\"cost\":%.1f,"
                      "\"risk\":%.1f,\"rate\":%.2f}",
                      task_kind_name(t.key.kind), t.label.c_str(), t.worth, t.cost_s,
                      t.risk, t.rate);
        return std::string(buf);
    };
    std::string out = "{\"chosen\":";
    out += entry(d.tasks[static_cast<std::size_t>(d.chosen)]);
    out += ",\"why\":\"";
    out += d.why;
    out += "\",\"lock\":\"";
    out += lock_name(d.lock);
    out += "\",\"next\":[";
    // The best of the rest.
    std::vector<const Task*> rest;
    for (std::size_t i = 0; i < d.tasks.size(); ++i) {
        if (static_cast<int>(i) != d.chosen && d.tasks[i].why_not == nullptr) {
            rest.push_back(&d.tasks[i]);
        }
    }
    std::sort(rest.begin(), rest.end(),
              [](const Task* a, const Task* b) { return a->rate > b->rate; });
    for (std::size_t i = 0; i < rest.size() && i < 2; ++i) {
        out += i > 0 ? "," : "";
        out += entry(*rest[i]);
    }
    out += "]}";
    return out;
}

}  // namespace

void Pilot::reset() {
    // What the Mover knows of how the character moves outlives the area.
    Mover mover = std::move(mover_);
    *this = Pilot{};
    mover_ = std::move(mover);
    mover_.reset();
}

void Pilot::refresh_fields(const Explorer& route, GridPoint pos) {
    const auto& nav = route.nav();
    if (around_.nav() != nav.get() || dist(around_.origin(), pos) >= kAroundMove) {
        around_.build(nav, pos, kAroundField);
    }
    const auto ahead = route.ahead(kAnchorAhead);
    if (ahead.empty()) {
        ahead_.clear();
    } else if (ahead_.nav() != nav.get() || ahead_.empty() ||
               dist(ahead_.origin(), ahead.back()) >= kAheadMove) {
        ahead_.build(nav, ahead.back(), kAheadField);
    }
}

void Pilot::learn(bool on) {
    if (on && !trainer_.on()) {
        trainer_.start();
    } else if (!on && trainer_.on()) {
        trainer_.stop();
    }
}

void Pilot::log_changes(const PilotSnapshot& s) {
    if (s.mode != logged_mode_) {
        logged_mode_ = s.mode;
        dbg("pilot: %s%s%s (damage %.0f%%/s)", pilot_mode_name(s.mode),
            s.note.empty() ? "" : " · ", s.note.c_str(), s.danger * 100.0f);
    }
    const auto& d = s.decision;
    const std::optional<TaskKey> chosen =
        d.chosen >= 0 ? std::optional<TaskKey>(d.tasks[static_cast<std::size_t>(d.chosen)].key)
                      : std::nullopt;
    if (chosen != logged_task_) {
        logged_task_ = chosen;
        if (chosen) {
            dbg("decide: %s", decision_json(d).c_str());
        }
    }
}

PilotSnapshot Pilot::tick(const AutoPlayConfig& cfg, const ActivitySnapshot& activity,
                          const SkillsSnapshot* skills, const LifeSnapshot* life,
                          const MoveSkills& move, Explorer& route, const Controls& ctl,
                          Clock::time_point now, PilotHold hold) {
    PilotSnapshot s = decide(cfg, activity, skills, life, move, route, ctl, now, hold);
    log_changes(s);
    s.range = static_cast<float>(cfg.range);
    s.travelling = mover_.travelling();
    s.move_estimates = mover_.estimates_note();
    if (trainer_.on()) {
        s.learn = std::to_string(trainer_.total() - trainer_.left()) + "/" +
                  std::to_string(trainer_.total()) + " · " + trainer_.note();
    }
    const auto ready = [](const SkillSnapshot* skill) {
        return skill != nullptr && skill->ready();
    };
    s.blink_ready = ready(move.blink);
    s.travel_ready = ready(move.travel);
    if (skills != nullptr) {
        s.attack_ready = ready(skills->find(cfg.attack_id));
    }
    const auto guard = activator_.guarding();
    s.tracks = combat_.tracks(cfg, guard, memory_);
    if (s.decision.chosen >= 0) {
        const Task& t = s.decision.tasks[static_cast<std::size_t>(s.decision.chosen)];
        if (t.key.kind == TaskKind::Kill) {
            s.focus = combat_.focus(t.key.id, cfg, guard, memory_, now);
        }
    }
    return s;
}

PilotSnapshot Pilot::decide(const AutoPlayConfig& cfg, const ActivitySnapshot& activity,
                            const SkillsSnapshot* skills, const LifeSnapshot* life,
                            const MoveSkills& move, Explorer& route, const Controls& ctl,
                            Clock::time_point now, PilotHold hold) {
    PilotSnapshot s;
    // Time the Pilot did not act (paused, manual, off, or the game not ticking)
    // is not time spent on anything.
    const auto gap = last_tick_ == Clock::time_point{} ? Clock::duration::zero()
                                                       : now - last_tick_;
    last_tick_ = now;
    const bool idle = hold == PilotHold::Manual || hold == PilotHold::Paused;
    const auto lost = idle || !route.running() || gap > kTickGap
                          ? gap
                          : Clock::duration::zero();
    memory_.shift(lost);
    combat_.observe(cfg, activity, life,
                    skills != nullptr ? skills->find(cfg.attack_id) : nullptr,
                    route.nav().get(), memory_, now, lost);
    s.danger = combat_.danger();
    s.health = combat_.health();
    s.careful = combat_.careful();
    s.crowd = combat_.crowd_here();
    s.enclosed = combat_.enclosed_here();
    if (skills != nullptr) {
        s.action = skills->current_action != 0 ? skills->current_skill_id : 0;
        s.using_skill = skills->using_skill;
    }
    s.dps = combat_.dps();
    s.model = mover_.model(move);
    if (!route.running()) {
        doors_.reset();
        looter_.reset();
        activator_.reset();
        arbiter_.reset();
        memory_.reset();
        acting_.reset();
        s.mode = PilotMode::Off;
        return s;
    }
    if (idle) {
        s.mode = hold == PilotHold::Paused ? PilotMode::Paused : PilotMode::Manual;
        return s;
    }
    if (!activity.valid || skills == nullptr || skills->move_key() == 0) {
        s.mode = PilotMode::Waiting;
        s.note = "no Move skill bound";
        return s;
    }
    mover_.observe(activity.pos, *skills, move, now);
    if (!route.nav()) {
        s.mode = PilotMode::Waiting;
        s.note = "no walk grid";
        return s;
    }

    // The action in flight. A swing is not cut (no other cast goes out; a
    // move waits for its hit); nor (until we know which can be) is a travel
    // skill: decisions are made from where it lands.
    const bool interacting = skills->current_action != 0 &&
                             skills->current_skill_id == off::kSkillIdInteract;
    const bool travelling = mover_.travelling();
    const bool swinging = combat_.swinging(*skills, now) && !travelling && !interacting;
    const Lock lock = travelling || swinging              ? Lock::Atomic
                      : interacting || looter_.walking() ? Lock::Costly
                                                          : Lock::Free;
    const GridPoint here = activity.pos;
    const GridPoint pos = travelling ? mover_.lands_at() : here;
    refresh_fields(route, pos);

    World w{cfg, activity, *route.nav(), now, pos, around_, ahead_, s.model};
    w.danger = combat_.danger();
    w.careful = combat_.careful();
    w.can_cast = mover_.can_cast(now);
    w.interacting = interacting;
    w.attack = skills->find(cfg.attack_id);
    w.guard = activator_.guarding();
    if (const auto ahead = route.ahead(w.model.aim_cap); ahead.size() >= 2) {
        const float dx = static_cast<float>(ahead.back().x - pos.x);
        const float dy = static_cast<float>(ahead.back().y - pos.y);
        if (const float len = std::sqrt(dx * dx + dy * dy); len > 1.0f) {
            w.route_dx = dx / len;
            w.route_dy = dy / len;
        }
    }

    std::vector<Task> tasks;
    w.fighting = combat_.propose(w, memory_, tasks);
    looter_.propose(w, memory_, tasks);
    activator_.propose(w, memory_, tasks);
    const TrainerMover trainee{mover_.measuring(),
                               mover_.trials_started(),
                               mover_.trials_done(),
                               move.travel != nullptr,
                               move.blink != nullptr,
                               move.blink != nullptr && move.blink->ready()};
    trainer_.propose(w, trainee, tasks);
    Task explore;
    explore.key = {TaskKind::Explore, 0, {}};
    explore.at = ahead_.empty() ? pos : ahead_.origin();
    explore.label = "the route";
    explore.worth = kExploreRate;
    explore.cost_s = 1.0f;
    tasks.push_back(std::move(explore));
    for (auto& t : tasks) {
        const Memo* m = stall_watched(t.key.kind) ? memory_.find(t.key) : nullptr;
        if (t.why_not == nullptr && m != nullptr && m->stalled_until > now) {
            t.why_not = kGaveUpStalled;
        }
    }
    // Errands off the fight put what is coming in at stake, and the crowd
    // where they are.
    s.threat = combat_.threat();
    for (auto& t : tasks) {
        if (t.key.kind == TaskKind::Loot || t.key.kind == TaskKind::Activate) {
            t.risk = combat_.errand_risk(activity, t);
        }
    }
    s.decision = arbiter_.choose(std::move(tasks), lock, now);
    if (s.decision.chosen < 0) {
        s.mode = PilotMode::Waiting;
        s.note = s.decision.why;
        return s;
    }
    const Task& task = s.decision.tasks[static_cast<std::size_t>(s.decision.chosen)];
    if (acting_ && !(*acting_ == task.key) && acting_->kind == TaskKind::Loot) {
        looter_.preempted(here);
    }
    acting_ = task.key;

    if (swinging && !combat_.can_move()) {
        s.mode = PilotMode::Attack;
        s.note = "swinging";
        return s;
    }
    Intent in;
    bool routed = false;
    if (travelling) {
        // The Mover finishes the travel skill toward the winner, which acts
        // once it has landed.
        if (task.key.kind == TaskKind::Explore) {
            in = follow_route(w, route, here);
        } else if (task.key.kind == TaskKind::Learn) {
            in = trainer_.run(w);
        }
        if (in.what != Intent::Do::Move) {
            in = Intent{};
            in.what = Intent::Do::Move;
            in.at = task.at;
        }
        in.mode = mode_of(task.key.kind);
    } else {
        in = run(w, task);
        if (in.what == Intent::Do::Route) {
            routed = true;
            in = follow_route(w, route, here);
        }
        if (swinging) {
            // Moving on as the hit lands; nothing else goes out.
            if (in.what == Intent::Do::Move) {
                in.move = {false, false};
            } else {
                in = Intent{};
                in.mode = PilotMode::Attack;
                in.note = "swinging";
            }
        } else {
            open_doors(w, here, in);
        }
    }
    if (in.mode != PilotMode::Route) {
        // Doing something else: standing still is not being stuck.
        route.hold();
    }
    switch (in.what) {
        case Intent::Do::Wait:
        case Intent::Do::Route:
            break;
        case Intent::Do::Move:
            mover_.go(here, in.at, move, in.move, *skills, ctl, now, in.trial);
            s.has_aim = true;
            s.aim = in.at;
            if (in.note.empty()) {
                in.note = mover_.note();
            }
            break;
        case Intent::Do::Cast:
            ctl.cast(*in.skill, in.at);
            mover_.interrupted(now);
            break;
        case Intent::Do::Interact:
            ctl.interact(in.entity, in.at);
            mover_.interrupted(now);
            break;
    }
    // The route has its own stuck handling.
    if (stalls_.tick(task.key,
                     in.what == Intent::Do::Move && !travelling && !routed &&
                         stall_watched(task.key.kind),
                     here, now)) {
        Memo& m = memory_[task.key];
        m.stalled_until = now + kStallBan;
        if (++m.stalls >= kMaxStalls) {
            m.gave_up = kGaveUpStalled;
        }
        dbg("pilot: %s %s stalled at %d,%d (%d)%s", task_kind_name(task.key.kind),
            task.label.c_str(), here.x, here.y, m.stalls,
            m.gave_up == kGaveUpStalled ? ", given up" : "");
    }
    s.mode = in.mode;
    s.note = std::move(in.note);
    s.did = in.what;
    s.did_at = in.at;
    return s;
}

Intent Pilot::run(const World& w, const Task& task) {
    switch (task.key.kind) {
        case TaskKind::Leave:
        case TaskKind::Kill:
            return combat_.run(w, task, memory_);
        case TaskKind::Loot:
            return looter_.run(w, task, memory_);
        case TaskKind::Activate:
        case TaskKind::Guard:
            return activator_.run(w, task, memory_);
        case TaskKind::Learn:
            return trainer_.run(w);
        case TaskKind::Explore:
            break;
    }
    Intent in;
    in.what = Intent::Do::Route;
    return in;
}

void Pilot::open_doors(const World& w, GridPoint here, Intent& in) {
    if (in.what != Intent::Do::Move || !w.can_cast) {
        return;
    }
    const auto door = doors_.tick(w.activity, {here, in.at}, here, w.interacting, w.now);
    if (!door && doors_.note().empty()) {
        return;
    }
    in = Intent{};
    in.mode = PilotMode::Door;
    in.note = doors_.note();
    if (door) {
        in.what = Intent::Do::Interact;
        in.entity = door->id;
        in.at = door->at;
    }
}

Intent Pilot::follow_route(const World& w, Explorer& route, GridPoint here) {
    Intent in;
    // Taking damage, travel skills keep out of the monsters, where they would
    // stop anyway.
    in.mode = PilotMode::Route;
    const auto aim = route.follow(here, static_cast<int>(w.model.aim_cap), mover_.travelling(), around_, w.now);
    if (!aim) {
        in.note = "waiting for the route";
        return in;
    }
    // Round monsters in the way rather than into them.
    in.what = Intent::Do::Move;
    in.at = sidestep(w.activity, w.nav, here, *aim);
    in.move = {!(w.careful && crowded(w.activity, here, in.at)), true};
    return in;
}

}  // namespace poe::sim
