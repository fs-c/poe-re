#include "sim/activate.hpp"

#include "game/log.hpp"

#include <algorithm>
#include <cmath>
#include <string>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

// Time after the last moment of walking to the POI before the click is judged:
// its state shows within a scan pass (80ms) of the click.
constexpr auto kSettle = std::chrono::milliseconds(400);
// Clicks that did not take, and walks cut short, before a POI is left alone.
constexpr int kMaxFailures = 3;
constexpr int kMaxCutShort = 3;
// POIs of a kind given up that way in a row before the kind is left alone.
constexpr int kMaxGivenUp = 3;
// A walk that ended further than this from the POI (location cells) was cut
// short, which says nothing about the click.
constexpr float kReach = 10.0f;
// Location cells from the POI that the floor to walk to may be.
constexpr int kFloorNear = 4;
// Location cells from the floor by it that it is clicked within; the game's
// Interact walks the rest.
constexpr float kClickNear = 24.0f;
// Seconds a click takes once there.
constexpr float kClick = 0.3f;
// Staying by a POI: nothing fought or clicked for kQuiet once it is spent ends
// it, and for kIdle when it is not (it was not told to open, or its state is
// not one we read); it ends after the kind's stay_s whatever.
constexpr auto kQuiet = std::chrono::milliseconds(2000);
constexpr auto kIdle = std::chrono::seconds(8);
// Location cells from the POI a stay keeps within; the rate of a stay, above
// exploring by more than the Arbiter's margin, below any fight near it.
constexpr float kGuardNear = 30.0f;
constexpr float kGuardRate = 2.0f;

constexpr const char* kStayed = "stayed by";

ActivatePolicy policy(const AutoPlayConfig& cfg, MapPoiKind kind) {
    return activatable(kind) ? cfg.activate[static_cast<std::size_t>(kind)].policy
                             : ActivatePolicy::Off;
}

std::chrono::seconds stay_max(const AutoPlayConfig& cfg, MapPoiKind kind) {
    return std::chrono::seconds(cfg.activate[static_cast<std::size_t>(kind)].stay_s);
}

// Run its course: opened, or, for the kinds without a chest (essence, shrine),
// no longer targetable.
bool spent(const MapPoi& poi) {
    const bool chest = poi.kind != MapPoiKind::Essence && poi.kind != MapPoiKind::Shrine;
    return poi.opened || (!chest && !poi.targetable);
}

TaskKey poi_key(TaskKind kind, const MapPoi& poi) {
    return {kind, poi.id, poi.at};
}

}  // namespace

bool Activator::wanted(const AutoPlayConfig& cfg, const MapPoi& poi,
                       const EntityMemory& memory) const {
    if (policy(cfg, poi.kind) == ActivatePolicy::Off ||
        given_up_[static_cast<std::size_t>(poi.kind)] >= kMaxGivenUp || !poi.targetable ||
        poi.opened) {
        return false;
    }
    const Memo* m = memory.find(poi_key(TaskKind::Activate, poi));
    return m == nullptr || (!m->engaged && m->gave_up == nullptr);
}

std::vector<Objective> Activator::objectives(const AutoPlayConfig& cfg,
                                             const ActivitySnapshot& activity,
                                             const EntityMemory& memory) const {
    std::vector<Objective> out;
    for (const auto& poi : activity.pois) {
        if (policy(cfg, poi.kind) == ActivatePolicy::Seek && wanted(cfg, poi, memory)) {
            out.push_back({poi.id, poi.at});
        }
    }
    return out;
}

std::optional<GridPoint> Activator::guarding() const {
    if (!stay_) {
        return std::nullopt;
    }
    return stay_->poi.at;
}

void Activator::judge(const MapPoi& before, const MapPoi* poi, GridPoint pos,
                      EntityMemory& memory) {
    Memo& m = memory[poi_key(TaskKind::Activate, before)];
    const auto kind = static_cast<std::size_t>(before.kind);
    if (poi == nullptr || poi->state() != before.state()) {
        m.failures = 0;
        m.cut_short = 0;
        m.engaged = !reclick(before.kind);
        given_up_[kind] = 0;
        dbg("activate: %s #%d took", poi_name(before.kind), before.id);
        return;
    }
    if (const float away = dist(pos, before.at); away > kReach) {
        ++m.cut_short;
        dbg("activate: %s #%d walk cut short %.0f cells away (%d)", poi_name(before.kind),
            before.id, away, m.cut_short);
        if (m.cut_short >= kMaxCutShort) {
            m.gave_up = "walks there cut short";
        }
        return;
    }
    ++m.failures;
    dbg("activate: %s #%d did not take (%d in a row)", poi_name(before.kind), before.id,
        m.failures);
    if (m.failures >= kMaxFailures) {
        m.gave_up = "clicks did not take";
        if (++given_up_[kind] == kMaxGivenUp) {
            dbg("activate: %d %s in a row did not open, leaving them alone", kMaxGivenUp,
                poi_name(before.kind));
        }
    }
}

void Activator::keep_stay(const World& w, EntityMemory& memory, std::vector<Task>& out) {
    const auto& cfg = w.cfg;
    const MapPoi* poi = nullptr;
    for (const auto& p : w.activity.pois) {
        if (p.id == stay_->poi.id && p.at == stay_->poi.at) {
            poi = &p;
        }
    }
    Memo& m = memory[poi_key(TaskKind::Activate, stay_->poi)];
    const char* name = poi_name(stay_->poi.kind);
    const bool over = poi == nullptr || spent(*poi);
    const char* end = nullptr;
    if (policy(cfg, stay_->poi.kind) == ActivatePolicy::Off ||
        stay_max(cfg, stay_->poi.kind).count() == 0) {
        end = "its kind is no longer stayed by";
    } else if (m.gave_up != nullptr && m.gave_up != kStayed) {
        end = "its clicks did not take";
    } else if (over && w.now - stirred_ >= kQuiet) {
        end = "it is over";
    } else if (!over && w.now - stirred_ >= kIdle &&
               (poi == nullptr || !wanted(cfg, *poi, memory))) {
        end = "nothing has happened for a while";
    } else if (w.now - stay_->since >= stay_max(cfg, stay_->poi.kind)) {
        end = "stayed as long as it may";
    }
    if (end != nullptr) {
        dbg("activate: leaving %s #%d, %s", name, stay_->poi.id, end);
        if (m.gave_up == nullptr) {
            m.gave_up = kStayed;
        }
        stay_.reset();
        return;
    }
    Task t;
    t.key = poi_key(TaskKind::Guard, stay_->poi);
    t.at = stay_->poi.at;
    t.label = std::string("by ") + name;
    t.worth = kGuardRate;
    t.cost_s = 1.0f;
    out.push_back(std::move(t));
}

void Activator::propose(const World& w, EntityMemory& memory, std::vector<Task>& out) {
    const auto& cfg = w.cfg;
    const bool any = std::any_of(cfg.activate.begin(), cfg.activate.end(),
                                 [](const ActivateRule& r) {
                                     return r.policy != ActivatePolicy::Off;
                                 });
    if (!any) {
        pending_.reset();
        stay_.reset();
        return;
    }
    if (w.fighting) {
        stirred_ = w.now;
    }
    if (pending_ && w.now - pending_->last >= kSettle) {
        const MapPoi before = pending_->poi;
        pending_.reset();
        const MapPoi* now = nullptr;
        for (const auto& poi : w.activity.pois) {
            if (poi.id == before.id && poi.at == before.at) {
                now = &poi;
            }
        }
        judge(before, now, w.pos, memory);
    }
    // Not targetable for a moment: whatever it had going is over.
    for (const auto& poi : w.activity.pois) {
        if (!poi.targetable) {
            if (const Memo* m = memory.find(poi_key(TaskKind::Activate, poi));
                m != nullptr && m->engaged) {
                memory[poi_key(TaskKind::Activate, poi)].engaged = false;
            }
        }
    }
    if (stay_) {
        keep_stay(w, memory, out);
    }

    for (const auto& poi : w.activity.pois) {
        if (policy(cfg, poi.kind) == ActivatePolicy::Off || !poi.targetable || poi.opened) {
            continue;
        }
        Task t;
        t.key = poi_key(TaskKind::Activate, poi);
        const Memo* m = memory.find(t.key);
        if (m != nullptr && m->engaged) {
            continue;  // running its course
        }
        t.at = poi.at;
        t.label = std::string(poi_name(poi.kind)) + " #" + std::to_string(poi.id);
        t.worth = cfg.activate[static_cast<std::size_t>(poi.kind)].worth;
        const auto floor = w.nav.nearest_open(poi.at, kFloorNear);
        const auto detour = floor ? w.detour(*floor) : std::nullopt;
        if (given_up_[static_cast<std::size_t>(poi.kind)] >= kMaxGivenUp) {
            t.why_not = "clicks on its kind do not take";
        } else if (m != nullptr && m->gave_up != nullptr) {
            t.why_not = m->gave_up;
        } else if (w.fighting) {
            t.why_not = "a fight is on";
        } else if (stay_ && !(stay_->poi.id == poi.id && stay_->poi.at == poi.at)) {
            t.why_not = "staying by another";
        } else if (!detour) {
            if (dist(w.pos, poi.at) > static_cast<float>(kScanRange)) {
                continue;  // the route's business, if it is sought
            }
            t.why_not = "no way there";
        } else {
            t.cost_s = w.time_s(*detour) + kClick;
        }
        out.push_back(std::move(t));
    }
}

Intent Activator::run(const World& w, const Task& task, EntityMemory& memory) {
    Intent in;
    in.mode = PilotMode::Activate;
    if (task.key.kind == TaskKind::Guard) {
        if (!stay_) {
            return in;
        }
        const char* name = poi_name(stay_->poi.kind);
        if (dist(w.pos, stay_->poi.at) > kGuardNear) {
            if (const auto aim = w.step_to(stay_->poi.at)) {
                in.what = Intent::Do::Move;
                in.at = *aim;
            }
            in.note = std::string("back to ") + name;
            return in;
        }
        in.note = std::string("staying by ") + name;
        return in;
    }
    const MapPoi* poi = nullptr;
    for (const auto& p : w.activity.pois) {
        if (poi_key(TaskKind::Activate, p) == task.key) {
            poi = &p;
        }
    }
    if (poi == nullptr) {
        return in;
    }
    const char* name = poi_name(poi->kind);
    if (pending_ && pending_->poi.id == poi->id && pending_->poi.at == poi->at) {
        if (w.interacting) {
            pending_->last = w.now;
            in.note = std::string("walking to ") + name;
        } else {
            in.note = std::string("opening ") + name;
        }
        return in;
    }
    const auto floor = w.nav.nearest_open(poi->at, kFloorNear);
    if (!floor) {
        return in;
    }
    if (dist(w.pos, *floor) > kClickNear || !w.nav.line_open(w.pos, *floor)) {
        if (const auto aim = w.step_to(*floor)) {
            in.what = Intent::Do::Move;
            in.at = *aim;
        }
        in.note = std::string("going to ") + name;
        return in;
    }
    if (!w.can_cast) {
        return in;
    }
    dbg("activate: clicking %s #%d at %.0f cells", name, poi->id, dist(w.pos, poi->at));
    pending_ = Pending{*poi, w.now};
    stirred_ = w.now;
    Memo& m = memory[task.key];
    if (m.first == Clock::time_point{}) {
        m.first = w.now;
    }
    if (!stay_ && stay_max(w.cfg, poi->kind).count() > 0) {
        stay_ = Stay{*poi, w.now};
        dbg("activate: staying by %s #%d at %d,%d", name, poi->id, poi->at.x, poi->at.y);
    }
    in.what = Intent::Do::Interact;
    in.entity = poi->id;
    in.at = poi->at;
    in.note = std::string("clicking ") + name;
    return in;
}

}  // namespace poe::sim
