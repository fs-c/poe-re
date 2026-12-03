#include "sim/mover.hpp"

#include "game/log.hpp"
#include "game/offsets.hpp"

#include <cmath>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

constexpr auto kClickInterval = std::chrono::milliseconds(200);
// A cast issued while a blink lands is dropped.
constexpr auto kBlinkSettle = std::chrono::milliseconds(250);
// A travel skill this close to where it ends (aim or learned reach), or
// stopped this long, is about to end. The blink goes out then: once it has
// stopped, its recovery ignores casts. Position updates about every 33ms.
constexpr float kTravelEndLead = 10.0f;
constexpr auto kTravelStall = std::chrono::milliseconds(70);
// A travel cast whose action has not shown up by then did not go out. A cast
// right after a travel skill waits out its ~0.4s recovery first (walking is
// allowed meanwhile).
constexpr auto kCastGrace = std::chrono::milliseconds(600);
// Minimum time between casts of one movement skill, until its cooldown shows.
constexpr auto kRecast = std::chrono::milliseconds(500);
// Measuring: walking is sampled over this long; a blink has landed by then.
constexpr auto kWalkSample = std::chrono::milliseconds(300);
constexpr auto kBlinkLand = std::chrono::milliseconds(150);
float seconds(Clock::duration d) {
    return std::chrono::duration<float>(d).count();
}

// 1 + a "+%" stat: what it scales a base by.
float scale(int pct) {
    return (std::max)(0.1f, 1.0f + static_cast<float>(pct) / 100.0f);
}

// A skill's attack time in seconds; 1 for a skill without attack speed, so
// its use time is learned in seconds.
float attack_time(const SkillSnapshot& skill) {
    const int aps = skill.stats[Stat::AttacksPerSecond];
    return aps > 0 ? 100.0f / static_cast<float>(aps) : 1.0f;
}

}  // namespace

MoveSkills movement_skills(const SkillsSnapshot& skills, std::string_view travel_id,
                           std::string_view blink_id) {
    const auto* travel = skills.find(travel_id);
    const auto* blink = skills.find(blink_id);
    return {travel != nullptr && travel->travel ? travel : nullptr,
            blink != nullptr && blink->blink ? blink : nullptr, skills.player_stats};
}

void Mover::reset() {
    *this = Mover{};
}

MoveModel Mover::model(const MoveSkills& skills) const {
    MoveModel m;
    m.walk.speed = walk_base_.value() * scale(skills.player[Stat::MovementSpeed]);
    if (skills.travel != nullptr) {
        // Until it has stopped short of an aim, it goes where it is aimed,
        // and aims go at most kAimCap out. A use takes its share of the
        // attack time whatever its length (a leap), so as a speed it is the
        // reach over that.
        const bool known = travel_skill_ == skills.travel->id && travel_reach_ > 0;
        const float reach = known ? travel_reach_ : static_cast<float>(kAimCap);
        const float use_s = travel_use_.value() * attack_time(*skills.travel);
        m.travel = {true,
                    reach / (std::max)(use_s, 0.05f),
                    reach,
                    kTravelMinUse,
                    kTravelCast,
                    move_lockout_,
                    skills.travel->cooldown_base};
    }
    if (skills.blink != nullptr) {
        m.blink = {true,
                   0.0f,
                   blink_base_.value() * scale(skills.blink->stats[Stat::TravelDistance]),
                   kBlinkMinUse,
                   kBlinkCast,
                   0.0f,
                   skills.blink->cooldown_base};
    }
    return m;
}

GridPoint Mover::lands_at() const {
    const GridPoint from = takeoff();
    const float aimed = dist(travel_to_, from);
    if (travel_reach_ <= 0.0f || aimed <= travel_reach_) {
        return travel_to_;
    }
    const float f = travel_reach_ / aimed;
    return {from.x + static_cast<int>(std::lround((travel_to_.x - from.x) * f)),
            from.y + static_cast<int>(std::lround((travel_to_.y - from.y) * f))};
}

bool Mover::ready(const SkillSnapshot* skill, Clock::time_point next,
                  Clock::time_point now) {
    return skill != nullptr && skill->ready() && now >= next;
}

void Mover::interrupted() {
    next_click_ = {};
    clicked_ = false;
}

void Mover::observe(GridPoint pos, const SkillsSnapshot& skills,
                    const MoveSkills& move, Clock::time_point now) {
    if (skills.move_lockout_max > 0.0f) {
        move_lockout_ = skills.move_lockout_max;
    }
    if (travel_) {
        travel_live_ = move.travel != nullptr && skills.current_action != 0 &&
                       skills.current_skill_id == move.travel->id;
        if (travel_live_ && !travel_seen_) {
            travel_seen_ = true;
            travel_seen_at_ = now;
            travel_seen_pos_ = pos;
            travel_pos_ = pos;
            travel_moved_ = now;
        }
        if (!travel_live_ && (travel_seen_ || now - travel_at_ >= kCastGrace)) {
            travel_ = false;
            // A whole use, from its action showing up to its end: its share
            // of the attack time.
            if (travel_seen_ && !travel_blinked_ && move.travel != nullptr) {
                const float took = seconds(now - travel_seen_at_);
                travel_use_.add(took / attack_time(*move.travel));
                dbg("move travel took %.2fs: use %.2f of the attack time (%zu samples)",
                    took, travel_use_.value(), travel_use_.count());
            }
            if (travel_seen_) {
                cast_free_ = now + std::chrono::milliseconds(
                                       static_cast<int>(kTravelRecovery * 1000.0f));
            }
        } else if (travel_live_ && pos != travel_pos_) {
            travel_pos_ = pos;
            travel_moved_ = now;
            travel_flying_ = true;
        }
    }

    // Walking: only between clicks, with no skill out.
    const bool walking =
        clicked_ && !travel_ &&
        (skills.current_action == 0 || skills.current_skill_id == off::kSkillIdMove);
    if (!walking) {
        walk_at_ = {};
    } else if (walk_at_ == Clock::time_point{}) {
        walk_from_ = pos;
        walk_at_ = now;
    } else if (now - walk_at_ >= kWalkSample) {
        const float v = dist(pos, walk_from_) / seconds(now - walk_at_);
        const float f = scale(move.player[Stat::MovementSpeed]);
        // Slower is arriving or bumping into something, not the pace.
        const float pace = walk_base_.value() * f;
        if (v > pace * 0.6f && v < pace * 2.0f) {
            walk_base_.add(v / f);
        }
        walk_from_ = pos;
        walk_at_ = now;
    }

    if (blink_at_ != Clock::time_point{}) {
        blink_far_ = (std::max)(blink_far_, dist(pos, blink_from_));
        if (now - blink_at_ >= kBlinkLand) {
            const float f =
                move.blink != nullptr ? scale(move.blink->stats[Stat::TravelDistance]) : 1.0f;
            if (blink_far_ > blink_base_.value() * f * 0.5f) {
                blink_base_.add(blink_far_ / f);
                dbg("move blink went %.0f: %.1f at +0%% (%zu samples)", blink_far_,
                    blink_base_.value(), blink_base_.count());
            }
            blink_at_ = {};
        }
    }
}

void Mover::blink(GridPoint pos, GridPoint aim, const MoveSkills& move,
                  const Controls& ctl, Clock::time_point now) {
    ctl.cast(*move.blink, aim);
    clicked_ = false;
    next_blink_ = now + kRecast;
    next_travel_ = (std::max)(next_travel_, now + kBlinkSettle);
    cast_free_ = now + kBlinkSettle;
    blink_from_ = pos;
    blink_at_ = now;
    blink_far_ = 0.0f;
}

void Mover::click(GridPoint at, std::uint16_t move_key, const Controls& ctl,
                  Clock::time_point now) {
    if (now >= next_click_) {
        ctl.move(move_key, at);
        next_click_ = now + kClickInterval;
        clicked_ = true;
    }
}

void Mover::go(GridPoint pos, GridPoint aim, const MoveSkills& move,
               MoveOptions opts, const SkillsSnapshot& skills,
               const Controls& ctl, Clock::time_point now) {
    if (travel_) {
        finish_travel(pos, aim, move, opts, skills, ctl, now);
        return;
    }
    const MoveModel m = model(move);
    const float len = dist(aim, pos);
    // The blink whenever it is ready, the travel skill in between.
    if (opts.blink && m.blink.usable && len >= m.blink.min_use &&
        ready(move.blink, next_blink_, now)) {
        blink(pos, aim, move, ctl, now);
        note_ = "blink";
        dbg("move blink from %d,%d to %d,%d", pos.x, pos.y, aim.x, aim.y);
        return;
    }
    // A travel cast during the game's lockout is held until it ends while
    // the character walks on, so the travel would start short of here and
    // land at the old aim: walk now, cast once it is over.
    if (opts.travel && m.travel.usable && len >= m.travel.min_use &&
        skills.move_lockout <= 0.0f && ready(move.travel, next_travel_, now)) {
        ctl.cast(*move.travel, aim);
        clicked_ = false;
        next_travel_ = now + kRecast;
        travel_ = true;
        travel_live_ = false;
        travel_seen_ = false;
        travel_flying_ = false;
        travel_blinked_ = false;
        travel_ending_ = false;
        travel_at_ = now;
        travel_from_ = pos;
        travel_to_ = aim;
        note_ = "travel skill";
        dbg("move travel from %d,%d to %d,%d", pos.x, pos.y, aim.x, aim.y);
        return;
    }
    click(aim, skills.move_key(), ctl, now);
    note_ = "walking";
}

void Mover::finish_travel(GridPoint pos, GridPoint aim, const MoveSkills& move,
                          MoveOptions opts, const SkillsSnapshot& skills,
                          const Controls& ctl, Clock::time_point now) {
    note_ = "travel skill";
    if (!travel_live_) {
        return;
    }
    // From where it took off: the game may hold a cast while the character
    // walks on. Standing still before it first moves is its wind-up, not a stop.
    const float went = dist(pos, travel_seen_pos_);
    const float aimed = dist(travel_to_, travel_seen_pos_);
    const bool stalled = travel_flying_ && now - travel_moved_ >= kTravelStall;
    // Stopped on its own short of the aim: that is its reach. Only ever
    // raised, so a travel cut short (by a monster, or our own click) does
    // not shrink it.
    if (travel_skill_ != move.travel->id) {
        travel_skill_ = move.travel->id;
        travel_reach_ = 0.0f;
    }
    if (stalled && !travel_ending_ && went < aimed - kTravelEndLead &&
        went > travel_reach_) {
        travel_reach_ = went;
        dbg("move travel reach %.0f", travel_reach_);
    }
    // It ends where it was aimed or at its reach, whichever is nearer. Until
    // the reach is known, a stop is the end.
    const float ends_at =
        travel_reach_ > 0.0f ? (std::min)(aimed, travel_reach_) : aimed;
    if (went < ends_at - kTravelEndLead && !stalled) {
        return;
    }
    if (!travel_ending_) {
        travel_ending_ = true;
        dbg("move travel ending went %.0f of %.0f%s, blink %s", went, ends_at,
            stalled ? " (stopped)" : "",
            ready(move.blink, next_blink_, now) ? "ready" : "not ready");
    }
    const MoveModel m = model(move);
    if (opts.blink && m.blink.usable && dist(aim, pos) >= m.blink.min_use &&
        ready(move.blink, next_blink_, now)) {
        blink(pos, aim, move, ctl, now);
        travel_blinked_ = true;
        note_ = "travel skill into blink";
        dbg("move blink out of travel at %d,%d to %d,%d", pos.x, pos.y, aim.x,
            aim.y);
        return;
    }
    // Hold the move into the end, as a player holding the move input does:
    // the character walks on instead of standing through the recovery.
    click(aim, skills.move_key(), ctl, now);
    note_ = "travel skill, walking on";
}

}  // namespace poe::sim
