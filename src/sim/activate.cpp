#include "sim/activate.hpp"

#include "game/log.hpp"

#include <algorithm>
#include <cmath>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

// Time after the last moment of walking to the POI before the click is judged:
// its state shows within a scan pass (80ms) of the click.
constexpr auto kSettle = std::chrono::milliseconds(400);
// A walk not looked at for this long was dropped for something else (an
// attack): the POI is chosen again.
constexpr auto kAbandonGap = std::chrono::milliseconds(250);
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
// Staying by a POI: nothing fought or clicked for kQuiet once it is spent ends
// it, and for kIdle when it is not (it was not told to open, or its state is
// not one we read); it ends after the kind's stay_s whatever.
constexpr auto kQuiet = std::chrono::milliseconds(2000);
constexpr auto kIdle = std::chrono::seconds(8);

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

}  // namespace

Activator::Tries& Activator::tries(const MapPoi& poi) {
    Tries& t = tries_[poi.id];
    if (!(t.at == poi.at)) {
        t = Tries{poi.at};
    }
    return t;
}

bool Activator::wanted(const AutoPlayConfig& cfg, const MapPoi& poi) const {
    if (policy(cfg, poi.kind) == ActivatePolicy::Off ||
        given_up_[static_cast<std::size_t>(poi.kind)] >= kMaxGivenUp ||
        !poi.targetable || poi.opened) {
        return false;
    }
    const auto it = tries_.find(poi.id);
    return it == tries_.end() || !(it->second.at == poi.at) ||
           (!it->second.engaged && !it->second.done &&
            it->second.failures < kMaxFailures && it->second.cut_short < kMaxCutShort);
}

std::vector<Objective> Activator::objectives(const AutoPlayConfig& cfg,
                                             const ActivitySnapshot& activity) const {
    std::vector<Objective> out;
    for (const auto& poi : activity.pois) {
        if (policy(cfg, poi.kind) == ActivatePolicy::Seek && wanted(cfg, poi)) {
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

void Activator::judge(const MapPoi& before, const MapPoi* poi, GridPoint pos) {
    Tries& t = tries(before);
    const auto kind = static_cast<std::size_t>(before.kind);
    if (poi == nullptr || poi->state() != before.state()) {
        t.failures = 0;
        t.cut_short = 0;
        t.engaged = !reclick(before.kind);
        given_up_[kind] = 0;
        dbg("activate: %s #%d took", poi_name(before.kind), before.id);
        return;
    }
    if (const float away = dist(pos, before.at); away > kReach) {
        ++t.cut_short;
        dbg("activate: %s #%d walk cut short %.0f cells away (%d)", poi_name(before.kind),
            before.id, away, t.cut_short);
        return;
    }
    ++t.failures;
    dbg("activate: %s #%d did not take (%d in a row)", poi_name(before.kind), before.id,
        t.failures);
    if (t.failures >= kMaxFailures && ++given_up_[kind] == kMaxGivenUp) {
        dbg("activate: %d %s in a row did not open, leaving them alone", kMaxGivenUp,
            poi_name(before.kind));
    }
}

std::optional<MapPoi> Activator::tick(const AutoPlayConfig& cfg,
                                      const ActivitySnapshot& activity,
                                      const NavGrid& nav, GridPoint pos, bool fighting,
                                      bool busy, Clock::time_point now) {
    note_.clear();
    const bool any = std::any_of(cfg.activate.begin(), cfg.activate.end(),
                                 [](const ActivateRule& r) {
                                     return r.policy != ActivatePolicy::Off;
                                 });
    if (!any) {
        pending_.reset();
        stay_.reset();
        return std::nullopt;
    }
    // Not looked at for a while: the Pilot had something else on (the Pilot
    // says when that was a fight, see stir).
    if (now - last_tick_ > kAbandonGap) {
        pending_.reset();
    }
    last_tick_ = now;
    if (fighting) {
        stirred_ = now;
    }

    const auto find = [&](const MapPoi& like) -> const MapPoi* {
        for (const auto& poi : activity.pois) {
            if (poi.id == like.id && poi.at == like.at) {
                return &poi;
            }
        }
        return nullptr;
    };

    if (busy) {
        if (pending_) {
            pending_->last = now;
            note_ = std::string("walking to ") + poi_name(pending_->poi.kind);
        }
        return std::nullopt;
    }
    if (pending_) {
        if (now - pending_->last < kSettle) {
            note_ = std::string("opening ") + poi_name(pending_->poi.kind);
            return std::nullopt;
        }
        const MapPoi before = pending_->poi;
        pending_.reset();
        judge(before, find(before), pos);
    }

    // Not targetable for a moment: whatever it had going is over.
    for (const auto& poi : activity.pois) {
        if (!poi.targetable) {
            if (const auto it = tries_.find(poi.id); it != tries_.end() && it->second.at == poi.at) {
                it->second.engaged = false;
            }
        }
    }

    const auto click = [&](const MapPoi& poi) {
        dbg("activate: clicking %s #%d at %.0f cells", poi_name(poi.kind), poi.id,
            dist(pos, poi.at));
        pending_ = Pending{poi, now};
        stirred_ = now;
        note_ = std::string("walking to ") + poi_name(poi.kind);
        return poi;
    };

    if (stay_) {
        const MapPoi* poi = find(stay_->poi);
        Tries& t = tries(stay_->poi);
        const char* name = poi_name(stay_->poi.kind);
        const bool over = poi == nullptr || spent(*poi);
        if (policy(cfg, stay_->poi.kind) == ActivatePolicy::Off ||
            stay_max(cfg, stay_->poi.kind).count() == 0) {
            stay_.reset();
        } else if (t.failures >= kMaxFailures || t.cut_short >= kMaxCutShort) {
            dbg("activate: leaving %s #%d, its clicks did not take", name, stay_->poi.id);
            stay_.reset();
        } else if (over && now - stirred_ >= kQuiet) {
            dbg("activate: %s #%d is over", name, stay_->poi.id);
            t.done = true;
            stay_.reset();
        } else if (!over && now - stirred_ >= kIdle &&
                   (poi == nullptr || !wanted(cfg, *poi))) {
            dbg("activate: leaving %s #%d, nothing has happened for a while", name,
                stay_->poi.id);
            t.done = true;
            stay_.reset();
        } else if (now - stay_->since >= stay_max(cfg, stay_->poi.kind)) {
            dbg("activate: leaving %s #%d, stayed as long as it may", name,
                stay_->poi.id);
            t.done = true;
            stay_.reset();
        } else {
            // Clicked again when it is to be: an essence's next step, a cursed
            // treasure after its fight.
            if (!fighting && poi != nullptr && wanted(cfg, *poi)) {
                return click(*poi);
            }
            note_ = std::string("staying by ") + name;
            return std::nullopt;
        }
    }
    if (fighting) {
        return std::nullopt;
    }

    // The nearest in range on a straight line to the floor by it.
    const float range = static_cast<float>(cfg.activate_range);
    const MapPoi* best = nullptr;
    float best_dist = 0.0f;
    for (const auto& poi : activity.pois) {
        const float d = dist(poi.at, pos);
        if (d > range || (best != nullptr && d >= best_dist) || !wanted(cfg, poi)) {
            continue;
        }
        const auto floor = nav.nearest_open(poi.at, kFloorNear);
        if (!floor || !nav.line_open(pos, *floor)) {
            continue;
        }
        best = &poi;
        best_dist = d;
    }
    if (best == nullptr) {
        return std::nullopt;
    }
    if (stay_max(cfg, best->kind).count() > 0) {
        stay_ = Stay{*best, now};
        dbg("activate: staying by %s #%d at %d,%d", poi_name(best->kind), best->id,
            best->at.x, best->at.y);
    }
    return click(*best);
}

}  // namespace poe::sim
