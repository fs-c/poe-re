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
// A travel skill this close to where it lands, or stopped this long once it
// has gone kFlying (before that, standing is its wind-up), is about to end.
// The blink goes out then: once it has stopped, its recovery ignores casts.
// Position updates about every 33ms.
constexpr float kTravelEndLead = 10.0f;
constexpr auto kTravelStall = std::chrono::milliseconds(70);
constexpr float kFlying = 5.0f;
// A travel cast whose action has not shown up by then did not go out.
constexpr auto kCastGrace = std::chrono::milliseconds(600);
// A blink's jump: the player moving this far from one tick to the next.
constexpr float kBlinkJump = 8.0f;
// A chain trial's second cast not out this long after it was due is dropped.
constexpr auto kChainGrace = std::chrono::seconds(2);
// Minimum time between blinks, until its cooldown shows.
constexpr auto kRecast = std::chrono::milliseconds(500);
// After a travel skill ends, a cast is held until its recovery is over (the
// character walks meanwhile). The next travel cast goes out this much before
// the estimated end, so that it is held a little and shows where the end is.
constexpr float kRecoverLead = 0.05f;
// A travel cast's record runs this long after it ended (walking on), unless
// another goes out first.
constexpr auto kAfterLand = std::chrono::milliseconds(500);
// Measuring: walking is sampled over this long; a blink has landed by then.
constexpr auto kWalkSample = std::chrono::milliseconds(300);
constexpr auto kBlinkLand = std::chrono::milliseconds(150);

float seconds(Clock::duration d) {
    return std::chrono::duration<float>(d).count();
}

Clock::duration secs(float s) {
    return std::chrono::duration_cast<Clock::duration>(std::chrono::duration<float>(s));
}

// Seconds since `at`, negative when it never was.
float since(Clock::time_point at, Clock::time_point now) {
    return at == Clock::time_point{} ? -1.0f : seconds(now - at);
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
    MoveKnowledge known = std::move(known_);
    const std::int16_t skill = travel_skill_;
    *this = Mover{};
    known_ = std::move(known);
    travel_skill_ = skill;
}

void Mover::seed(const std::vector<MoveRecord>& records) {
    for (const auto& r : records) {
        known_.learn(r, true);
        travel_skill_ = r.blink ? travel_skill_ : r.skill;
    }
    dbg("move: learned from %zu records before: %s", records.size(),
        known_.note(travel_skill_).c_str());
}

GridPoint Mover::lands_at() const {
    const GridPoint from = travel_seen_ ? travel_seen_pos_ : travel_from_;
    const float aimed = dist(travel_to_, from);
    if (aimed <= 0.0f) {
        return from;
    }
    const auto& t = known_.travel(travel_skill_);
    const float f = (std::min)(aimed * t.share.value(), t.reach.value()) / aimed;
    return {from.x + static_cast<int>(std::lround((travel_to_.x - from.x) * f)),
            from.y + static_cast<int>(std::lround((travel_to_.y - from.y) * f))};
}

bool Mover::ready(const SkillSnapshot* skill, Clock::time_point next,
                  Clock::time_point now) {
    return skill != nullptr && skill->ready() && now >= next;
}

void Mover::interrupted(Clock::time_point now) {
    next_click_ = {};
    clicked_ = false;
    // A cast after it is not timed by the travel skill's recovery.
    landed_at_ = {};
    if (chain_) {
        dbg("move chain trial dropped: another skill went out");
        chain_.reset();
    }
    if (!travel_) {
        close_record(rec_pos_, now);
    }
}

void Mover::observe(GridPoint pos, const SkillsSnapshot& skills,
                    const MoveSkills& move, Clock::time_point now) {
    if (travel_) {
        travel_live_ = move.travel != nullptr && skills.current_action != 0 &&
                       skills.current_skill_id == move.travel->id;
        if (travel_live_ && !travel_seen_) {
            travel_seen_ = true;
            travel_seen_at_ = now;
            travel_seen_pos_ = pos;
            travel_pos_ = pos;
            travel_moved_ = now;
            rec_.out = true;
            rec_.takeoff_s = seconds(now - travel_at_);
            rec_.takeoff = pos;
        }
        if (!travel_live_ && (travel_seen_ || now - travel_at_ >= kCastGrace)) {
            travel_ = false;
            landed_at_ = {};
            rec_.landed = pos;
            rec_.blinked = travel_blinked_;
            // One that never got going stopped too (into a wall).
            rec_.stalled = travel_stalled_ || (travel_seen_ && !travel_flying_);
            if (travel_seen_) {
                rec_.flight_s = seconds(now - travel_seen_at_);
                rec_.went = dist(pos, travel_seen_pos_);
                rec_until_ = now + kAfterLand;
                travel_end_at_ = now;
            } else {
                close_record(pos, now);
            }
            if (travel_seen_ && !travel_blinked_ && move.travel != nullptr) {
                travel_ended(*move.travel, now);
            } else if (chain_) {
                dbg("move chain trial dropped: its first use %s",
                    travel_seen_ ? "was cut short by a blink" : "did not go out");
                chain_.reset();
            }
        } else if (travel_live_) {
            if (pos != travel_pos_) {
                travel_pos_ = pos;
                travel_moved_ = now;
                travel_flying_ = travel_flying_ || dist(pos, travel_seen_pos_) >= kFlying;
            } else if (travel_flying_ && now - travel_moved_ >= kTravelStall) {
                travel_stalled_ = true;
            }
        }
    }

    // The record: standing still once it first moved, and its end.
    if (rec_open_) {
        if (pos != rec_pos_) {
            if (travel_flying_ && now - still_since_ >= kTravelStall) {
                rec_.stood_s += seconds(now - still_since_);
            }
            rec_pos_ = pos;
            still_since_ = now;
        }
        if (!travel_ && rec_until_ != Clock::time_point{} && now >= rec_until_) {
            close_record(pos, now);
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
        known_.walked(dist(pos, walk_from_) / seconds(now - walk_at_));
        walk_from_ = pos;
        walk_at_ = now;
    }

    if (blink_at_ != Clock::time_point{}) {
        // Its jump, not the walking on after it.
        if (dist(pos, blink_last_) >= kBlinkJump) {
            if (!blink_jumped_) {
                blink_jumped_ = true;
                blink_jump_from_ = blink_last_;
            }
            blink_jump_to_ = pos;
        }
        blink_last_ = pos;
        if (now - blink_at_ >= kBlinkLand) {
            if (!blink_jumped_) {
                dbg("move blink: no jump seen");
            }
            blink_at_ = {};
            blink_rec_.out = blink_jumped_;
            blink_rec_.went = blink_jumped_ ? dist(blink_jump_to_, blink_jump_from_) : 0.0f;
            blink_rec_.landed = blink_jumped_ ? blink_jump_to_ : pos;
            blink_rec_.end = pos;
            blink_rec_.window_s = seconds(now - blink_rec_at_);
            trials_done_ += blink_rec_.trial ? 1 : 0;
            known_.learn(blink_rec_);
            records_.push_back(blink_rec_);
        }
    }
}

void Mover::travel_ended(const SkillSnapshot& skill, Clock::time_point now) {
    const float recover_s = known_.travel(skill.id).recover.value() * attack_time(skill);
    landed_at_ = now;
    next_travel_ = (std::max)(next_travel_, now + secs((std::max)(0.0f, recover_s - kRecoverLead)));
    cast_free_ = now + secs(recover_s);
    if (chain_ && chain_->from == Clock::time_point{}) {
        chain_->from = now;
    }
}

void Mover::close_record(GridPoint pos, Clock::time_point now) {
    if (!rec_open_) {
        return;
    }
    rec_open_ = false;
    if (rec_pos_ == pos && travel_flying_ && now - still_since_ >= kTravelStall) {
        rec_.stood_s += seconds(now - still_since_);
    }
    rec_.window_s = seconds(now - rec_at_);
    rec_.end = pos;
    trials_done_ += rec_.trial ? 1 : 0;
    known_.learn(rec_);
    if (rec_.out) {
        const auto& t = known_.travel(rec_.skill);
        dbg("move travel took %.2fs, went %.0f of %.0f: use %.2f, reach %.0f, share %.2f, "
            "recovery %.2f",
            rec_.flight_s, rec_.went, dist(rec_.aim, rec_.takeoff), t.use.value(),
            t.reach.value(), t.share.value(), t.recover.value());
    }
    records_.push_back(rec_);
}

void Mover::cast_travel(GridPoint pos, GridPoint aim, const MoveSkills& move,
                        const Controls& ctl, Clock::time_point now, bool trial,
                        float chain_s) {
    close_record(pos, now);
    if (move.travel->id != travel_skill_) {
        travel_skill_ = move.travel->id;
        landed_at_ = {};
    }
    const float after_land = since(landed_at_, now);
    landed_at_ = {};
    ctl.cast(*move.travel, aim);
    clicked_ = false;
    travel_ = true;
    travel_live_ = false;
    travel_seen_ = false;
    travel_flying_ = false;
    travel_blinked_ = false;
    travel_ending_ = false;
    travel_stalled_ = false;
    travel_at_ = now;
    travel_from_ = pos;
    travel_to_ = aim;
    rec_ = MoveRecord{};
    rec_.trial = trial;
    rec_.chain_s = chain_s;
    rec_.skill = move.travel->id;
    rec_.from = pos;
    rec_.aim = aim;
    rec_.attack_s = attack_time(*move.travel);
    rec_.move_speed = move.player[Stat::MovementSpeed];
    rec_.travel_distance = move.travel->stats[Stat::TravelDistance];
    rec_.after_land = after_land;
    rec_.since_travel = since(travel_end_at_, now);
    rec_.since_blink = since(blink_cast_at_, now);
    rec_open_ = true;
    rec_at_ = now;
    rec_until_ = {};
    rec_pos_ = pos;
    still_since_ = now;
    trials_started_ += trial ? 1 : 0;
    dbg("move travel from %d,%d to %d,%d%s", pos.x, pos.y, aim.x, aim.y,
        trial ? " (trial)" : "");
}

void Mover::blink(GridPoint pos, GridPoint aim, const MoveSkills& move,
                  const Controls& ctl, Clock::time_point now, bool trial) {
    ctl.cast(*move.blink, aim);
    blink_rec_ = MoveRecord{};
    blink_rec_.blink = true;
    blink_rec_.trial = trial;
    blink_rec_.skill = move.blink->id;
    blink_rec_.from = pos;
    blink_rec_.aim = aim;
    blink_rec_.move_speed = move.player[Stat::MovementSpeed];
    blink_rec_.travel_distance = move.blink->stats[Stat::TravelDistance];
    blink_rec_.since_travel = since(travel_end_at_, now);
    blink_rec_.since_blink = since(blink_cast_at_, now);
    blink_rec_at_ = now;
    trials_started_ += trial ? 1 : 0;
    clicked_ = false;
    next_blink_ = now + kRecast;
    next_travel_ = (std::max)(next_travel_, now + kBlinkSettle);
    cast_free_ = now + kBlinkSettle;
    blink_at_ = now;
    blink_cast_at_ = now;
    blink_last_ = pos;
    blink_jumped_ = false;
    landed_at_ = {};
}

void Mover::click(GridPoint at, std::uint16_t move_key, const Controls& ctl,
                  Clock::time_point now) {
    if (now >= next_click_) {
        ctl.move(move_key, at);
        next_click_ = now + kClickInterval;
        clicked_ = true;
    }
}

void Mover::chain_cast(GridPoint pos, GridPoint aim, const MoveSkills& move,
                       const SkillsSnapshot& skills, const Controls& ctl,
                       Clock::time_point now) {
    // When it says, whatever the recovery (the game holds it until that is
    // over); walking on meanwhile.
    if (chain_->from != Clock::time_point{}) {
        const auto due = chain_->from + secs(chain_->after_s);
        if (now >= due + kChainGrace) {
            dbg("move chain trial dropped: its second cast did not go");
            chain_.reset();
        } else if (now >= due && ready(move.travel, {}, now)) {
            const Chain c = *chain_;
            chain_.reset();
            cast_travel(pos, along(pos, c.angle_deg, c.dist), move, ctl, now, true, c.after_s);
            note_ = "trial: travel skill again";
            return;
        }
    }
    click(aim, skills.move_key(), ctl, now);
    note_ = "trial: walking on";
}

void Mover::go(GridPoint pos, GridPoint aim, const MoveSkills& move,
               MoveOptions opts, const SkillsSnapshot& skills,
               const Controls& ctl, Clock::time_point now, const MoveTrial* trial) {
    if (travel_) {
        finish_travel(pos, aim, move, opts, skills, ctl, now);
        return;
    }
    if (chain_) {
        chain_cast(pos, aim, move, skills, ctl, now);
        return;
    }
    if (trial != nullptr && !measuring()) {
        // Aimed from where it is cast.
        const GridPoint at = along(pos, trial->angle_deg, trial->dist);
        const bool can = trial->blink ? ready(move.blink, next_blink_, now)
                                      : ready(move.travel, next_travel_, now);
        if (!can) {
            note_ = "trial: waiting for the skill";
            return;
        }
        if (trial->blink) {
            blink(pos, at, move, ctl, now, true);
            dbg("move blink from %d,%d to %d,%d (trial)", pos.x, pos.y, at.x, at.y);
        } else {
            cast_travel(pos, at, move, ctl, now, true);
        }
        note_ = trial->blink ? "trial: blink" : "trial: travel skill";
        if (trial->chain()) {
            chain_ = Chain{trial->chain_s, trial->angle_deg, trial->chain_dist,
                           trial->blink ? now : Clock::time_point{}};
        }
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
    // Not before the last one's recovery is (about to be) over: a cast is held
    // through it, where a click walks on.
    if (opts.travel && m.travel.usable && len >= m.travel.min_use &&
        ready(move.travel, next_travel_, now)) {
        cast_travel(pos, aim, move, ctl, now, false);
        note_ = "travel skill";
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
    // From where it took off. Standing still before it first moves is its
    // wind-up, not a stop.
    const float went = dist(pos, travel_seen_pos_);
    const float ends_at = dist(lands_at(), travel_seen_pos_);
    const bool stalled = travel_flying_ && now - travel_moved_ >= kTravelStall;
    if (went >= ends_at - kTravelEndLead || stalled) {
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
            dbg("move blink out of travel at %d,%d to %d,%d", pos.x, pos.y, aim.x, aim.y);
            return;
        }
    }
    // The Move input held through it: it ends as soon as the game lets it,
    // and the character walks on.
    click(aim, skills.move_key(), ctl, now);
    note_ = "travel skill, move held";
}

}  // namespace poe::sim
