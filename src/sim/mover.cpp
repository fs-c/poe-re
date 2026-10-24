#include "sim/mover.hpp"

#include "game/actions.hpp"
#include "game/log.hpp"
#include "game/offsets.hpp"
#include "game/player.hpp"
#include "game/skills.hpp"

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
// Weight of a new measurement.
constexpr float kLearn = 0.2f;

float dist(GridPoint a, GridPoint b) {
    const double dx = static_cast<double>(a.x) - b.x;
    const double dy = static_cast<double>(a.y) - b.y;
    return static_cast<float>(std::sqrt(dx * dx + dy * dy));
}

float seconds(Clock::duration d) {
    return std::chrono::duration<float>(d).count();
}

// Bound movement skill `id` of the given kind, or null.
const SkillSnapshot* bound_skill(const SkillsSnapshot& skills,
                                 const std::string& id, bool blink) {
    if (id.empty()) {
        return nullptr;
    }
    for (const auto& skill : skills.skills) {
        if (skill.id_name == id && skill.flags != 0 &&
            (blink ? skill.blink : skill.travel)) {
            return &skill;
        }
    }
    return nullptr;
}

}  // namespace

MoveSkills movement_skills(const SkillsSnapshot& skills,
                           const std::string& travel_id,
                           const std::string& blink_id) {
    return {bound_skill(skills, travel_id, false),
            bound_skill(skills, blink_id, true)};
}

void Mover::reset() {
    *this = Mover{};
}

MoveModel Mover::model(const MoveSkills& skills) const {
    MoveModel m;
    m.walk.speed = walk_speed_;
    if (skills.travel != nullptr) {
        const bool known = travel_skill_ == skills.travel->id && travel_reach_ > 0;
        m.travel = {true,
                    travel_speed_,
                    known ? travel_reach_ : kTravelReach,
                    kTravelMinUse,
                    kTravelCast,
                    kTravelRecovery,
                    skills.travel->cooldown_base};
    }
    if (skills.blink != nullptr) {
        m.blink = {true, 0.0f, blink_reach_, kBlinkMinUse, kBlinkCast, 0.0f,
                   skills.blink->cooldown_base};
    }
    return m;
}

bool Mover::ready(const SkillSnapshot* skill, Clock::time_point next,
                  Clock::time_point now) const {
    return skill != nullptr && skill->usable && !skill->in_use &&
           !skill->on_cooldown && now >= next;
}

void Mover::interrupted() {
    next_click_ = {};
    clicked_ = false;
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
        }
        if (!travel_live_ && (travel_seen_ || now - travel_at_ >= kCastGrace)) {
            travel_ = false;
        } else if (travel_live_ && pos != travel_pos_) {
            travel_pos_ = pos;
            travel_moved_ = now;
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
        // Slower is arriving or bumping into something, not the pace.
        if (v > walk_speed_ * 0.6f && v < walk_speed_ * 2.0f) {
            walk_speed_ += kLearn * (v - walk_speed_);
        }
        walk_from_ = pos;
        walk_at_ = now;
    }

    if (blink_at_ != Clock::time_point{}) {
        blink_far_ = (std::max)(blink_far_, dist(pos, blink_from_));
        if (now - blink_at_ >= kBlinkLand) {
            if (blink_far_ > blink_reach_ * 0.5f) {
                blink_reach_ += kLearn * (blink_far_ - blink_reach_);
            }
            blink_at_ = {};
        }
    }
}

void Mover::cast(const SkillSnapshot& skill, GridPoint at, Actions& actions,
                 const Game& game, const PlayerSnapshot& player) {
    actions.use_skill(game, player, aimed_skill_use(skill, at.x, at.y));
    clicked_ = false;
}

void Mover::click(GridPoint at, std::uint16_t move_key, Actions& actions,
                  const Game& game, const PlayerSnapshot& player,
                  Clock::time_point now) {
    if (now >= next_click_) {
        actions.move_to_grid(game, player, move_key, at.x, at.y, "move");
        next_click_ = now + kClickInterval;
        clicked_ = true;
    }
}

void Mover::go(GridPoint pos, GridPoint aim, const MoveSkills& move,
               MoveOptions opts, const SkillsSnapshot& skills,
               Actions& actions, const Game& game,
               const PlayerSnapshot& player, Clock::time_point now) {
    if (travel_) {
        finish_travel(pos, aim, move, opts, skills, actions, game, player, now);
        return;
    }
    const MoveModel m = model(move);
    const float len = dist(aim, pos);
    // The blink whenever it is ready, the travel skill in between.
    if (opts.blink && m.blink.usable && len >= m.blink.min_use &&
        ready(move.blink, next_blink_, now)) {
        cast(*move.blink, aim, actions, game, player);
        next_blink_ = now + kRecast;
        next_travel_ = (std::max)(next_travel_, now + kBlinkSettle);
        blink_from_ = pos;
        blink_at_ = now;
        blink_far_ = 0.0f;
        note_ = "blink";
        dbg("move blink from %d,%d to %d,%d", pos.x, pos.y, aim.x, aim.y);
        return;
    }
    if (opts.travel && m.travel.usable && len >= m.travel.min_use &&
        ready(move.travel, next_travel_, now)) {
        cast(*move.travel, aim, actions, game, player);
        next_travel_ = now + kRecast;
        travel_ = true;
        travel_live_ = false;
        travel_seen_ = false;
        travel_ending_ = false;
        travel_at_ = now;
        travel_from_ = pos;
        travel_to_ = aim;
        note_ = "travel skill";
        dbg("move travel from %d,%d to %d,%d", pos.x, pos.y, aim.x, aim.y);
        return;
    }
    click(aim, skills.move_key(), actions, game, player, now);
    note_ = "walking";
}

void Mover::finish_travel(GridPoint pos, GridPoint aim, const MoveSkills& move,
                          MoveOptions opts, const SkillsSnapshot& skills,
                          Actions& actions, const Game& game,
                          const PlayerSnapshot& player, Clock::time_point now) {
    note_ = "travel skill";
    if (!travel_live_) {
        return;
    }
    const float went = dist(pos, travel_from_);
    const float aimed = dist(travel_to_, travel_from_);
    const bool stalled = now - travel_moved_ >= kTravelStall;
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
        if (!stalled && now - travel_seen_at_ >= std::chrono::milliseconds(150)) {
            const float v =
                dist(pos, travel_seen_pos_) / seconds(now - travel_seen_at_);
            travel_speed_ += kLearn * (v - travel_speed_);
        }
        dbg("move travel ending went %.0f of %.0f%s, blink %s", went, ends_at,
            stalled ? " (stopped)" : "",
            ready(move.blink, next_blink_, now) ? "ready" : "not ready");
    }
    const MoveModel m = model(move);
    if (opts.blink && m.blink.usable && dist(aim, pos) >= m.blink.min_use &&
        ready(move.blink, next_blink_, now)) {
        cast(*move.blink, aim, actions, game, player);
        next_blink_ = now + kRecast;
        next_travel_ = (std::max)(next_travel_, now + kBlinkSettle);
        blink_from_ = pos;
        blink_at_ = now;
        blink_far_ = 0.0f;
        note_ = "travel skill into blink";
        dbg("move blink out of travel at %d,%d to %d,%d", pos.x, pos.y, aim.x,
            aim.y);
        return;
    }
    // Hold the move into the end, as a player holding the move input does:
    // the character walks on instead of standing through the recovery.
    click(aim, skills.move_key(), actions, game, player, now);
    note_ = "travel skill, walking on";
}

}  // namespace poe::sim
