#include "sim/pilot.hpp"

#include "game/actions.hpp"
#include "game/life.hpp"
#include "game/log.hpp"
#include "game/player.hpp"
#include "game/skills.hpp"

#include <cstdio>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

// Fractions of the attack range. A focus is attacked within kInRange, a Kill
// focus is chased within kLeash. Staying keeps between the low mark (kStayLo,
// kStayLoSpaced while taking damage) and kStayHi. On the route a Kill focus
// that is not ahead holds the Pilot once it is further than kKeepUp.
constexpr float kInRange = 1.1f;
constexpr float kLeash = 2.0f;
constexpr float kStayHi = 0.9f;
constexpr float kStayLo = 0.3f;
constexpr float kStayLoSpaced = 0.7f;
constexpr float kKeepUp = 0.7f;
// Strafing between attacks: only when the next attack is at least this far
// off; radians per step.
constexpr float kStrafeMin = 0.12f;
constexpr float kStrafeStepMin = 0.15f;
constexpr float kStrafeStepMax = 0.6f;
// Leaving: how far away to look for a spot, in how many directions, and how
// long to keep leaving once the damage has dropped.
constexpr float kFleeDist = 60.0f;
constexpr int kFleeDirs = 16;
constexpr auto kLeaveHold = std::chrono::milliseconds(1500);
// Incoming damage is averaged over this long.
constexpr auto kDangerWindow = std::chrono::milliseconds(2000);
// A track not seen for this long is gone; killed when it was hit and was
// this close (fraction of kFightRange), which is no walking out of range.
constexpr auto kTrackForget = std::chrono::milliseconds(500);
constexpr float kKillNear = 0.75f;
// A target's rate of dying is trusted after this long.
constexpr float kEtaAfter = 1.0f;
constexpr float kNever = 1e6f;
// Location cells from a travel skill's stretch that count as in the way.
constexpr float kCrowd = 12.0f;
// UseSkill returns before the actor's current action exists.
constexpr auto kAttackStartGrace = std::chrono::milliseconds(250);
// A live CurrentAction is one swing. Past this, stop waiting so a channel
// that is never destroyed cannot hold the Pilot.
constexpr auto kAttackHoldMax = std::chrono::milliseconds(2000);
constexpr float kLearn = 0.3f;

float dist(GridPoint a, GridPoint b) {
    const double dx = static_cast<double>(a.x) - b.x;
    const double dy = static_cast<double>(a.y) - b.y;
    return static_cast<float>(std::sqrt(dx * dx + dy * dy));
}

float seconds(Clock::duration d) {
    return std::chrono::duration<float>(d).count();
}

GridPoint offset(GridPoint from, float dx, float dy) {
    return {from.x + static_cast<int>(std::lround(dx)),
            from.y + static_cast<int>(std::lround(dy))};
}

// Distance from p to the segment a..b.
float to_segment(GridPoint p, GridPoint a, GridPoint b) {
    const double vx = b.x - a.x;
    const double vy = b.y - a.y;
    const double len_sq = vx * vx + vy * vy;
    double t = len_sq > 0.0 ? ((p.x - a.x) * vx + (p.y - a.y) * vy) / len_sq : 0.0;
    t = t < 0.0 ? 0.0 : t > 1.0 ? 1.0 : t;
    const double dx = a.x + vx * t - p.x;
    const double dy = a.y + vy * t - p.y;
    return static_cast<float>(std::sqrt(dx * dx + dy * dy));
}

const SkillSnapshot* find_attack(const SkillsSnapshot& skills,
                                 const std::string& id) {
    if (id.empty()) {
        return nullptr;
    }
    for (const auto& skill : skills.skills) {
        if (skill.id != off::kSkillIdMove && skill.id_name == id) {
            return &skill;
        }
    }
    return nullptr;
}

}  // namespace

void Pilot::reset() {
    *this = Pilot{};
}

void Pilot::sense_danger(const LifeSnapshot* life, Clock::time_point now) {
    if (life == nullptr) {
        return;
    }
    const std::int32_t ehp = life->ehp_current();
    const std::int32_t ehp_max = life->ehp_unreserved_max();
    // A changed max (gear, reservation) is not damage.
    if (last_ehp_ >= 0 && ehp_max == last_ehp_max_ && ehp < last_ehp_) {
        losses_.emplace_back(now, last_ehp_ - ehp);
    }
    last_ehp_ = ehp;
    last_ehp_max_ = ehp_max;
    while (!losses_.empty() && now - losses_.front().first > kDangerWindow) {
        losses_.pop_front();
    }
    std::int64_t lost = 0;
    for (const auto& [at, n] : losses_) {
        (void)at;
        lost += n;
    }
    danger_ = ehp_max > 0 ? static_cast<float>(lost) /
                                static_cast<float>(ehp_max) /
                                seconds(kDangerWindow)
                          : 0.0f;
}

void Pilot::track(const ActivitySnapshot& activity, GridPoint pos,
                  Clock::time_point now) {
    for (const auto& h : activity.fight) {
        if (h.id == 0) {
            continue;
        }
        Track& t = tracks_[h.id];
        t.at = {h.grid_x, h.grid_y};
        t.rarity = h.rarity > 3 ? 3 : h.rarity;
        t.life = h.life;
        t.life_max = h.life_max;
        t.dist = dist(pos, t.at);
        t.seen = now;
    }
    for (auto it = tracks_.begin(); it != tracks_.end();) {
        const Track& t = it->second;
        if (now - t.seen <= kTrackForget) {
            ++it;
            continue;
        }
        // Gone close by after we hit it: dead. Its life when first hit, over
        // the time it took, is what we deal.
        if (t.hit != Clock::time_point{} &&
            t.dist <= kFightRange * kKillNear && t.life_at_hit > 0) {
            const float took = seconds(t.seen - t.hit);
            if (took >= 0.2f) {
                const float sample = static_cast<float>(t.life_at_hit) / took;
                dps_ = dps_ <= 0.0f ? sample : dps_ + kLearn * (sample - dps_);
                dbg("pilot kill rarity %d life %d in %.1fs, dps %.0f", t.rarity,
                    t.life_at_hit, took, dps_);
            }
        }
        it = tracks_.erase(it);
    }
}

float Pilot::eta(const Track& t, Clock::time_point now) const {
    if (t.hit == Clock::time_point{}) {
        return -1.0f;
    }
    const float elapsed = seconds(now - t.hit);
    if (elapsed < kEtaAfter) {
        return -1.0f;
    }
    const float rate = static_cast<float>(t.life_at_hit - t.life) / elapsed;
    return rate > 0.0f ? static_cast<float>(t.life) / rate : kNever;
}

std::pair<std::int32_t, const Pilot::Track*> Pilot::choose_focus(
    const PilotConfig& cfg, bool spaced, Clock::time_point now) {
    const float range = static_cast<float>(clamp_attack_range(cfg.range_cells));
    std::int32_t best_id = 0;
    const Track* best = nullptr;
    for (auto& [id, t] : tracks_) {
        if (t.seen != now || t.gave_up) {
            continue;
        }
        const RarityRule& rule = cfg.rules[t.rarity];
        if (rule.policy == TargetPolicy::Ignore) {
            continue;
        }
        const bool kill = rule.policy == TargetPolicy::Kill;
        if (t.dist > range * (kill ? kLeash : kInRange)) {
            continue;
        }
        if (kill && rule.budget_s > 0.0f) {
            const float budget = spaced ? rule.budget_s * 0.5f : rule.budget_s;
            bool spent = false;
            if (t.hit != Clock::time_point{}) {
                const float elapsed = seconds(now - t.hit);
                const float left = eta(t, now);
                spent = elapsed > budget ||
                        (left >= 0.0f && elapsed + left > budget * 1.25f);
            } else {
                spent = dps_ > 0.0f &&
                        static_cast<float>(t.life) / dps_ > budget;
            }
            if (spent) {
                t.gave_up = true;
                dbg("pilot gave up rarity %d life %d/%d", t.rarity, t.life,
                    t.life_max);
                continue;
            }
        }
        // Keep the focus unless something rarer turns up; else the nearest.
        const bool better =
            best == nullptr || t.rarity > best->rarity ||
            (t.rarity == best->rarity &&
             (best_id != focus_ && (id == focus_ || t.dist < best->dist)));
        if (better) {
            best_id = id;
            best = &t;
        }
    }
    return {best_id, best};
}

bool Pilot::attack_busy(const SkillsSnapshot& skills, Clock::time_point now) {
    const bool live = skills.using_skill && skills.current_action != 0;
    if (!live) {
        ignore_live_ = false;
    } else if (ignore_live_) {
        return false;
    }
    const bool anim_done = skills.anim_duration > 0.05f &&
                           skills.anim_elapsed + 0.05f >= skills.anim_duration;
    if (waiting_attack_) {
        if (live) {
            saw_attack_ = true;
            const bool held = now - attack_issued_ >= kAttackStartGrace;
            if (held && (anim_done || now - attack_issued_ >= kAttackHoldMax)) {
                waiting_attack_ = false;
                saw_attack_ = false;
                ignore_live_ = true;
                return false;
            }
            return true;
        }
        if (saw_attack_ || now - attack_issued_ >= kAttackStartGrace) {
            waiting_attack_ = false;
            saw_attack_ = false;
            return false;
        }
        return true;
    }
    return live;
}

bool Pilot::reachable(const Explorer& route, GridPoint pos, GridPoint p) const {
    const NavGrid* nav = route.nav();
    return nav != nullptr && nav->open(p) && nav->line_open(pos, p);
}

bool Pilot::crowded(const ActivitySnapshot& activity, GridPoint pos,
                    GridPoint aim) const {
    for (const auto& h : activity.fight) {
        if (to_segment({h.grid_x, h.grid_y}, pos, aim) <= kCrowd) {
            return true;
        }
    }
    return false;
}

PilotSnapshot Pilot::tick(const PilotConfig& cfg,
                          const ActivitySnapshot& activity,
                          const SkillsSnapshot* skills, const LifeSnapshot* life,
                          const MoveSkills& move, Explorer& route,
                          Actions& actions, const Game& game,
                          const PlayerSnapshot& player, Clock::time_point now,
                          PilotHold hold) {
    PilotSnapshot s;
    const GridPoint pos{activity.grid_x, activity.grid_y};
    sense_danger(life, now);
    track(activity, pos, now);
    s.danger = danger_;
    s.dps = dps_;
    s.model = mover_.model(move);
    if (!route.running()) {
        focus_ = 0;
        waiting_attack_ = false;
        saw_attack_ = false;
        ignore_live_ = false;
        s.mode = "off";
        return s;
    }
    if (hold != PilotHold::None) {
        s.mode = hold == PilotHold::Paused ? "game paused" : "manual control";
        return s;
    }
    if (!activity.valid || skills == nullptr || skills->move_key() == 0) {
        s.mode = "waiting";
        s.note = "no Move skill bound";
        return s;
    }
    mover_.observe(pos, *skills, move, now);

    const auto go = [&](GridPoint at, MoveOptions opts) {
        mover_.go(pos, at, move, opts, *skills, actions, game, player, now);
        s.has_aim = true;
        s.aim = at;
    };

    // Leave: away from the monsters, as far as a straight line allows.
    if (danger_ >= cfg.danger_leave) {
        leave_until_ = now + kLeaveHold;
    }
    if (now < leave_until_) {
        focus_ = 0;
        s.mode = "leave";
        float best_score = -1.0f;
        GridPoint best{};
        for (const float r : {kFleeDist, kFleeDist * 0.5f}) {
            for (int i = 0; i < kFleeDirs; ++i) {
                const float a = 6.2831853f * static_cast<float>(i) / kFleeDirs;
                const GridPoint p = offset(pos, std::cos(a) * r, std::sin(a) * r);
                if (!reachable(route, pos, p)) {
                    continue;
                }
                float score = kNever;
                for (const auto& h : activity.fight) {
                    score = (std::min)(score, dist(p, {h.grid_x, h.grid_y}));
                }
                if (score > best_score) {
                    best_score = score;
                    best = p;
                }
            }
            if (best_score >= 0.0f) {
                break;
            }
        }
        if (best_score < 0.0f) {
            s.note = "nowhere to go";
            return s;
        }
        go(best, {!crowded(activity, pos, best), true});
        s.note = mover_.note();
        return s;
    }

    const bool spaced = danger_ >= cfg.danger_space;
    const auto [focus_id, focus] = choose_focus(cfg, spaced, now);
    focus_ = focus_id;
    if (focus != nullptr) {
        s.has_focus = true;
        s.focus = focus->at;
        s.focus_rarity = focus->rarity;
        s.focus_life = focus->life_max > 0 ? static_cast<float>(focus->life) /
                                                 static_cast<float>(focus->life_max)
                                           : 0.0f;
        s.focus_eta_s = eta(*focus, now);
    }

    // A swing in progress: moving would cancel it. A travel skill's action is
    // not one: the Mover finishes it along the route, clicking Move or
    // blinking out of its end.
    if (!mover_.travelling() && attack_busy(*skills, now)) {
        s.mode = "attack";
        s.note = "swinging";
        return s;
    }

    const float range = static_cast<float>(clamp_attack_range(cfg.range_cells));
    const SkillSnapshot* attack = find_attack(*skills, cfg.attack_id);
    if (focus != nullptr && !mover_.travelling()) {
        const bool can_attack =
            attack != nullptr && attack->flags != 0 && attack->usable &&
            !attack->in_use && !attack->on_cooldown && now >= next_attack_ &&
            focus->dist <= range * kInRange;
        if (can_attack) {
            actions.use_skill(game, player,
                              aimed_skill_use(*attack, focus->at.x, focus->at.y));
            next_attack_ = now + std::chrono::duration_cast<Clock::duration>(
                                     std::chrono::duration<float>(cfg.attack_pause_s));
            waiting_attack_ = true;
            saw_attack_ = false;
            ignore_live_ = false;
            attack_issued_ = now;
            Track& t = tracks_[focus_id];
            if (t.hit == Clock::time_point{}) {
                t.hit = now;
                t.life_at_hit = t.life;
            }
            mover_.interrupted();
            s.mode = "attack";
            s.note = attack->name;
            return s;
        }

        const bool kill = cfg.rules[focus->rarity].policy == TargetPolicy::Kill;
        const float fx = static_cast<float>(focus->at.x - pos.x);
        const float fy = static_cast<float>(focus->at.y - pos.y);
        const bool ahead = fx * route_dx_ + fy * route_dy_ > 0.0f;
        if (kill && !ahead && focus->dist > range * kKeepUp) {
            // Stay: within range of it, out of its face, strafing between
            // attacks.
            const float d = (std::max)(focus->dist, 1.0f);
            const float ux = -fx / d;
            const float uy = -fy / d;
            const float hi = range * kStayHi;
            const float lo = range * (spaced ? kStayLoSpaced : kStayLo);
            s.mode = spaced ? "space" : "stay";
            if (d > hi) {
                go(offset(focus->at, ux * hi * 0.85f, uy * hi * 0.85f),
                   {false, true});
                s.note = "closing in";
                return s;
            }
            if (d < lo) {
                const float mid = (lo + hi) * 0.5f;
                go(offset(focus->at, ux * mid, uy * mid), {false, true});
                s.note = "backing off";
                return s;
            }
            float wait = seconds(next_attack_ - now);
            if (attack != nullptr) {
                wait = (std::max)(wait, attack->cooldown_remaining);
            }
            if (attack == nullptr || wait < kStrafeMin) {
                s.note = attack == nullptr ? "no attack skill" : "in range";
                return s;
            }
            const float step = std::clamp(s.model.walk.speed * wait / d,
                                          kStrafeStepMin, kStrafeStepMax);
            const float at = std::atan2(uy, ux);
            for (const int side : {strafe_side_, -strafe_side_}) {
                const float a = at + static_cast<float>(side) * step;
                const GridPoint p =
                    offset(focus->at, std::cos(a) * d, std::sin(a) * d);
                if (reachable(route, pos, p)) {
                    strafe_side_ = side;
                    go(p, {false, false});
                    s.note = "strafing";
                    return s;
                }
            }
            s.note = "in range";
            return s;
        }
    }

    // On along the route. Taking damage, travel skills keep out of the
    // monsters, where they would stop anyway.
    s.mode = "route";
    const auto aim = route.follow(pos, kAimCap, mover_.travelling(), now);
    if (!aim) {
        s.note = "waiting for the route";
        return s;
    }
    const float ax = static_cast<float>(aim->x - pos.x);
    const float ay = static_cast<float>(aim->y - pos.y);
    if (const float len = std::sqrt(ax * ax + ay * ay); len > 1.0f) {
        route_dx_ = ax / len;
        route_dy_ = ay / len;
    }
    go(*aim, {!(spaced && crowded(activity, pos, *aim)), true});
    s.note = mover_.note();
    return s;
}

}  // namespace poe::sim
