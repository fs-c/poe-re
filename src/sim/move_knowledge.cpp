#include "sim/move_knowledge.hpp"
#include "sim/beliefs.hpp"

#include "base/event_log.hpp"

#include <algorithm>
#include <cstdio>

namespace poe::sim {
namespace {

// A use is a sample of the reach only when it was aimed this much past where
// it would end, and of the share of its aim only this much short of that.
constexpr float kReachMargin = 5.0f;
// A travel cast is held (by the last use's recovery) when its action shows
// up later than this after it.
constexpr float kHeld = 0.09f;
// A travel use whose action ends at the chained use time (travel.chained;
// beyond those it is not yet known which, so neither is a sample).
constexpr float kChainedAfterTravel = belief::kChainedAfterTravel;
constexpr float kChainedAfterBlink = belief::kChainedAfterBlink;

// Adds a sample to an estimate; one beyond its cap is logged.
void sample(Estimate& e, float v, const char* what, bool quiet) {
    const float was = e.value();
    if (!e.add(v) && !quiet) {
        auto ev = events().event("move");
        ev.add("what", "outlier").add("estimate", what).add("value", v).add("expected", was);
        ev.add("now", e.value()).add("samples", static_cast<std::int64_t>(e.count()));
        events().write(std::move(ev));
    }
}

const MoveKnowledge::Travel kPriors{};

}  // namespace

float stat_scale(int pct) {
    return (std::max)(0.1f, 1.0f + static_cast<float>(pct) / 100.0f);
}

float attack_time(const SkillSnapshot& skill) {
    const int aps = skill.stats[Stat::AttacksPerSecond];
    return aps > 0 ? 100.0f / static_cast<float>(aps) : 1.0f;
}

const MoveKnowledge::Travel& MoveKnowledge::travel(std::int16_t skill) const {
    const auto it = travel_.find(skill);
    return it != travel_.end() ? it->second : kPriors;
}

float MoveKnowledge::aim_cap() const {
    return aim_ok_ + kAimProbe < aim_bad_ ? aim_ok_ + kAimProbe : aim_ok_;
}

MoveModel MoveKnowledge::model(const MoveSkills& skills) const {
    MoveModel m;
    m.aim_cap = aim_cap();
    m.walk.speed = walk_speed();
    if (skills.travel != nullptr) {
        // A use takes its share of the attack time whatever its length (a
        // leap), so as a speed it is the reach over that; its recovery is
        // also a share.
        const Travel& t = travel(skills.travel->id);
        const float at = attack_time(*skills.travel);
        const float reach = (std::min)(t.reach.value(), m.aim_cap * t.share.value());
        const float use_s = t.use.value() * at;
        m.travel = {true,
                    reach / (std::max)(use_s, 0.05f),
                    reach,
                    kTravelMinUse,
                    kTravelCast,
                    t.recover.value() * at,
                    skills.travel->cooldown_base};
    }
    if (skills.blink != nullptr) {
        m.blink = {true,
                   0.0f,
                   blink_base_.value() * stat_scale(skills.blink->stats[Stat::TravelDistance]),
                   kBlinkMinUse,
                   kBlinkCast,
                   0.0f,
                   skills.blink->cooldown_base};
    }
    return m;
}

void MoveKnowledge::walked(float speed) {
    if (speed > walk_.value() * 0.6f && speed < walk_.value() * 2.0f) {
        walk_.add(speed);
    }
}

void MoveKnowledge::learn(const MoveRecord& r, bool quiet) {
    const float aimed = dist(r.aim, r.from);
    // Whether the game takes an aim that far.
    if (r.out && aimed > aim_ok_) {
        aim_ok_ = aimed;
        if (!quiet) {
            auto e = events().event("move");
            e.add("what", "aim_ok").add("aimed", aim_ok_);
            events().write(std::move(e));
        }
    } else if (!r.out && aimed > aim_ok_ && aimed < aim_bad_) {
        aim_bad_ = aimed;
        if (!quiet) {
            auto e = events().event("move");
            e.add("what", "aim_dropped").add("aimed", aim_bad_).add("ok", aim_ok_);
            events().write(std::move(e));
        }
    }
    if (!r.out) {
        return;
    }

    if (r.blink) {
        // Short of its aim, it went as far as it goes.
        if (r.went > 0.0f && r.went < aimed - kReachMargin) {
            sample(blink_base_, r.went / stat_scale(r.travel_distance), "blink reach (+0%)",
                   quiet);
        }
        return;
    }

    Travel& t = travel_[r.skill];
    const float at = r.attack_s > 0.0f ? r.attack_s : 1.0f;
    // Cast after the last use ended, nothing between: held, its recovery was
    // over when it went out (less the usual delay); not held, it was over by
    // the cast, which is news only when that is sooner than the estimate.
    if (r.after_land >= 0.0f) {
        const bool held = r.takeoff_s > kHeld;
        const float over = held ? r.after_land + r.takeoff_s - kTravelCast : r.after_land;
        if (held || over < t.recover.value() * at) {
            sample(t.recover, over / at, "travel recovery (share)", quiet);
        }
    }
    if (r.blinked || r.stalled) {
        return;  // a blink out of it cut it short, or it stopped short
    }
    const bool chained = (r.since_travel >= 0.0f && r.since_travel <= kChainedAfterTravel) ||
                         (r.since_blink >= 0.0f && r.since_blink <= kChainedAfterBlink);
    if (chained) {
        sample(t.use, r.flight_s / at, "travel use (share of the attack time)", quiet);
    }
    // Aimed well past where it ends: as far as it goes; well short: the
    // share of the aim it goes.
    const float from_takeoff = dist(r.aim, r.takeoff);
    const float would = from_takeoff * t.share.value();
    if (would > t.reach.value() + kReachMargin) {
        sample(t.reach, r.went, "travel reach", quiet);
    } else if (would < t.reach.value() - kReachMargin && from_takeoff > 0.0f) {
        sample(t.share, r.went / from_takeoff, "travel share of its aim", quiet);
    }
}

std::string MoveKnowledge::note(std::int16_t travel_skill) const {
    const Travel& t = travel(travel_skill);
    char buf[192];
    std::snprintf(buf, sizeof(buf),
                  "walk %.0f (%zu) · travel use %.2f (%zu), reach %.0f (%zu), share %.2f (%zu), "
                  "recovery %.2f (%zu) · blink %.1f (%zu)",
                  walk_.value(), walk_.count(), t.use.value(), t.use.count(), t.reach.value(),
                  t.reach.count(), t.share.value(), t.share.count(), t.recover.value(),
                  t.recover.count(), blink_base_.value(), blink_base_.count());
    return buf;
}

}  // namespace poe::sim
