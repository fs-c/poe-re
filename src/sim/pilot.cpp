#include "sim/pilot.hpp"

#include "game/actions.hpp"
#include "game/life.hpp"
#include "game/log.hpp"
#include "game/player.hpp"
#include "game/skills.hpp"

#include <cstdio>
#include <cstring>
#include <vector>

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
constexpr float kNever = 1e6f;
// How often a monster without a straight line to it has its way there planned.
constexpr auto kWayEvery = std::chrono::milliseconds(500);
// Location cells from a travel skill's stretch that count as in the way.
constexpr float kCrowd = 12.0f;
// UseSkill returns before the actor's current action exists.
constexpr auto kAttackStartGrace = std::chrono::milliseconds(250);
// A live CurrentAction is one swing. Past this, stop waiting so a channel
// that is never destroyed cannot hold the Pilot.
constexpr auto kAttackHoldMax = std::chrono::milliseconds(2000);
constexpr float kLearn = 0.3f;
// A monster missing from the fight list for this long is not there. While the
// scan is known to be incomplete, for kBlindHold.
constexpr auto kDropout = std::chrono::milliseconds(300);
constexpr auto kBlindHold = std::chrono::milliseconds(2000);
// Ticks further apart than this mean the game was not running (paused).
constexpr auto kTickGap = std::chrono::milliseconds(250);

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

float path_length(const std::vector<GridPoint>& path) {
    float len = 0.0f;
    for (std::size_t i = 1; i < path.size(); ++i) {
        len += dist(path[i - 1], path[i]);
    }
    return len;
}

// Where to walk to get to `goal`: itself on a straight open line, else the
// furthest point of the planned path on one within kAimCap. Empty when there
// is no way.
std::optional<GridPoint> step_toward(const NavGrid& nav, GridPoint pos,
                                     GridPoint goal) {
    if (nav.line_open(pos, goal)) {
        return goal;
    }
    const auto path = find_path(nav, pos, goal);
    for (std::size_t i = path.size(); i-- > 0;) {
        if (dist(path[i], pos) <= static_cast<float>(kAimCap) &&
            nav.line_open(pos, path[i])) {
            return path[i];
        }
    }
    return std::nullopt;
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
    blind_ = !activity.incomplete.empty();
    for (auto& [id, t] : tracks_) {
        (void)id;
        t.dist = dist(pos, t.at);
    }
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
        if (t.hit != Clock::time_point{}) {
            // A sample on a change of life, or a tenth of a second on.
            if (t.samples.empty() || t.samples.back().second != t.life ||
                now - t.samples.back().first >= std::chrono::milliseconds(100)) {
                t.samples.emplace_back(now, t.life);
            }
            // Keep the newest sample at or before the window's start.
            const auto cutoff =
                now - std::chrono::duration_cast<Clock::duration>(
                          std::chrono::duration<float>(window_s_));
            while (t.samples.size() >= 2 && t.samples[1].first <= cutoff) {
                t.samples.pop_front();
            }
        }
    }
    for (auto it = tracks_.begin(); it != tracks_.end();) {
        const Track& t = it->second;
        if (now - t.seen <= (blind_ ? kBlindHold : kTrackForget)) {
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
                dbg("pilot: #%d killed, rarity %d life %d in %.1fs, dps %.0f",
                    it->first, t.rarity, t.life_at_hit, took, dps_);
            }
        } else {
            dbg("pilot: #%d lost, rarity %d at %.0f cells, life %d/%d",
                it->first, t.rarity, t.dist, t.life, t.life_max);
        }
        it = tracks_.erase(it);
    }
}

float Pilot::damage_rate(const Track& t, Clock::time_point now) const {
    if (t.hit == Clock::time_point{} || t.samples.empty() ||
        seconds(now - t.hit) < window_s_) {
        return -1.0f;
    }
    const auto& from = t.samples.front();
    const float span = seconds(now - from.first);
    if (span <= 0.0f) {
        return -1.0f;
    }
    return static_cast<float>(from.second - t.life) / span;
}

float Pilot::eta(const Track& t, Clock::time_point now) const {
    const float rate = damage_rate(t, now);
    if (rate < 0.0f) {
        return -1.0f;
    }
    return rate > 0.0f ? static_cast<float>(t.life) / rate : kNever;
}

std::pair<std::int32_t, const Pilot::Track*> Pilot::choose_focus(
    const PilotConfig& cfg, bool spaced, const NavGrid& nav, GridPoint pos,
    Clock::time_point now) {
    const float range = static_cast<float>(clamp_attack_range(cfg.range_cells));
    std::int32_t best_id = 0;
    const Track* best = nullptr;
    // Each monster's decision is logged when it changes, with its id.
    const auto why = [](std::int32_t id, Track& t, const char* reason) {
        if (std::strcmp(t.why, reason) != 0) {
            t.why = reason;
            dbg("pilot: #%d rarity %d %s (%.0f cells, life %d/%d)", id,
                t.rarity, reason, t.dist, t.life, t.life_max);
        }
    };
    std::vector<std::pair<std::int32_t, Track*>> wanted;
    for (auto& [id, t] : tracks_) {
        if (t.gave_up) {
            why(id, t, "given up");
            continue;
        }
        if (now - t.seen > (blind_ ? kBlindHold : kDropout)) {
            why(id, t, "missing from the fight list");
            continue;
        }
        const RarityRule& rule = cfg.rules[t.rarity];
        if (rule.policy == TargetPolicy::Ignore) {
            why(id, t, "ignored by rule");
            continue;
        }
        const bool kill = rule.policy == TargetPolicy::Kill;
        const float reach = range * (kill ? kLeash : kInRange);
        if (t.dist > reach) {
            why(id, t, "out of reach");
            continue;
        }
        // Not through walls: without a straight line, by the way the walk
        // grid allows (planned now and then).
        if (!nav.line_open(pos, t.at)) {
            if (now - t.way_at >= kWayEvery) {
                const auto path = find_path(nav, pos, t.at);
                t.way = path.empty() ? kNever : path_length(path);
                t.way_at = now;
            }
            if (t.way > reach) {
                why(id, t, "no way there");
                continue;
            }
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
                if (t.hit != Clock::time_point{}) {
                    dbg("pilot: #%d gave up: %.1fs since first hit, %.1fs more "
                        "expected, budget %.1fs%s, life %d/%d",
                        id, seconds(now - t.hit), eta(t, now), budget,
                        spaced ? " (halved)" : "", t.life, t.life_max);
                } else {
                    dbg("pilot: #%d gave up before a hit: %.1fs expected at dps "
                        "%.0f, budget %.1fs%s, life %d/%d",
                        id, static_cast<float>(t.life) / dps_, dps_, budget,
                        spaced ? " (halved)" : "", t.life, t.life_max);
                }
                why(id, t, "given up");
                continue;
            }
        }
        // Keep the focus unless something rarer turns up; else the nearest.
        const bool better =
            best == nullptr || t.rarity > best->rarity ||
            (t.rarity == best->rarity &&
             (best_id != focus_ && (id == focus_ || t.dist < best->dist)));
        wanted.emplace_back(id, &t);
        if (better) {
            best_id = id;
            best = &t;
        }
    }
    for (auto& [id, t] : wanted) {
        why(id, *t, id == best_id ? "focus" : "wanted, another is focused");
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

void Pilot::log_changes(const PilotSnapshot& s) {
    if (s.mode != logged_mode_) {
        logged_mode_ = s.mode;
        dbg("pilot: %s%s%s (damage %.0f%%/s)", s.mode.c_str(),
            s.note.empty() ? "" : " · ", s.note.c_str(), s.danger * 100.0f);
    }
    if (focus_ != logged_focus_) {
        logged_focus_ = focus_;
        if (const auto it = tracks_.find(focus_); it != tracks_.end()) {
            dbg("pilot: focus #%d rarity %d at %.0f cells, life %d/%d", focus_,
                it->second.rarity, it->second.dist, it->second.life,
                it->second.life_max);
        } else {
            dbg("pilot: focus cleared");
        }
    }
}

PilotSnapshot Pilot::tick(const PilotConfig& cfg,
                          const ActivitySnapshot& activity,
                          const SkillsSnapshot* skills, const LifeSnapshot* life,
                          const MoveSkills& move, Explorer& route,
                          Actions& actions, const Game& game,
                          const PlayerSnapshot& player, Clock::time_point now,
                          PilotHold hold) {
    PilotSnapshot s = decide(cfg, activity, skills, life, move, route, actions,
                             game, player, now, hold);
    log_changes(s);
    s.range = static_cast<float>(clamp_attack_range(cfg.range_cells));
    s.travelling = mover_.travelling();
    const auto usable = [](const SkillSnapshot* skill) {
        return skill != nullptr && skill->usable && !skill->in_use &&
               !skill->on_cooldown;
    };
    s.blink_ready = usable(move.blink);
    s.travel_ready = usable(move.travel);
    if (skills != nullptr) {
        const SkillSnapshot* attack = find_attack(*skills, cfg.attack_id);
        s.attack_ready = usable(attack) && attack->flags != 0 && now >= next_attack_;
    }
    for (const auto& [id, t] : tracks_) {
        (void)id;
        s.tracks.push_back(
            {id, t.at, t.rarity, cfg.rules[t.rarity].policy, t.gave_up});
    }
    return s;
}

PilotSnapshot Pilot::decide(const PilotConfig& cfg,
                            const ActivitySnapshot& activity,
                            const SkillsSnapshot* skills,
                            const LifeSnapshot* life, const MoveSkills& move,
                            Explorer& route, Actions& actions, const Game& game,
                            const PlayerSnapshot& player, Clock::time_point now,
                            PilotHold hold) {
    PilotSnapshot s;
    const GridPoint pos{activity.grid_x, activity.grid_y};
    window_s_ = cfg.dps_window_s;
    // Time the Pilot did not act (paused, manual, off, or the game not ticking)
    // does not count against a target's budget.
    const auto gap = last_tick_ == Clock::time_point{} ? Clock::duration::zero()
                                                       : now - last_tick_;
    last_tick_ = now;
    if (hold != PilotHold::None || !route.running() || gap > kTickGap) {
        for (auto& [id, t] : tracks_) {
            (void)id;
            if (t.hit != Clock::time_point{}) {
                t.hit += gap;
                for (auto& sample : t.samples) {
                    sample.first += gap;
                }
            }
        }
    }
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
        looter_.reset();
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
    const NavGrid* nav = route.nav();
    if (nav == nullptr) {
        s.mode = "waiting";
        s.note = "no walk grid";
        return s;
    }
    const auto [focus_id, focus] = choose_focus(cfg, spaced, *nav, pos, now);
    focus_ = focus_id;
    if (focus != nullptr) {
        s.has_focus = true;
        s.focus = focus->at;
        s.focus_rarity = focus->rarity;
        s.focus_life = focus->life_max > 0 ? static_cast<float>(focus->life) /
                                                 static_cast<float>(focus->life_max)
                                           : 0.0f;
        s.focus_eta_s = eta(*focus, now);
        s.focus_id = focus_id;
        s.focus_budget_s = cfg.rules[focus->rarity].policy == TargetPolicy::Kill
                               ? cfg.rules[focus->rarity].budget_s
                               : 0.0f;
        if (focus->hit != Clock::time_point{}) {
            s.focus_elapsed_s = seconds(now - focus->hit);
        }
        s.focus_dps = (std::max)(damage_rate(*focus, now), 0.0f);
    }

    // A swing in progress: moving would cancel it. A travel skill's action is
    // not one: the Mover finishes it along the route, clicking Move or
    // blinking out of its end.
    // Walking to an item to pick it up is no swing: a monster worth fighting
    // still takes precedence.
    const bool picking = skills->current_action != 0 &&
                         skills->current_skill_id == off::kSkillIdInteract;
    if (!mover_.travelling() && !picking && attack_busy(*skills, now)) {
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
            focus->dist <= range * kInRange && nav->line_open(pos, focus->at);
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
                t.samples.assign(1, {now, t.life});
            }
            mover_.interrupted();
            dbg("pilot: attack #%d with %s, rarity %d at %.0f cells, life %d/%d",
                focus_id, attack->name.c_str(), focus->rarity, focus->dist, focus->life,
                focus->life_max);
            s.mode = "attack";
            s.note = attack->name;
            return s;
        }

        const bool kill = cfg.rules[focus->rarity].policy == TargetPolicy::Kill;
        const float fx = static_cast<float>(focus->at.x - pos.x);
        const float fy = static_cast<float>(focus->at.y - pos.y);
        const bool ahead = fx * route_dx_ + fy * route_dy_ > 0.0f;
        // A Kill focus not hit yet is stayed for even when ahead: a travel skill
        // or blink along the route would carry past it out of range.
        const bool unhit = focus->hit == Clock::time_point{};
        if (kill && (unhit || (!ahead && focus->dist > range * kKeepUp))) {
            // Stay: within range of it, out of its face, strafing between
            // attacks.
            const float d = (std::max)(focus->dist, 1.0f);
            const float ux = -fx / d;
            const float uy = -fy / d;
            const float hi = range * kStayHi;
            const float lo = range * (spaced ? kStayLoSpaced : kStayLo);
            s.mode = spaced ? "space" : "stay";
            // Closing in goes round walls; with no straight line to the focus
            // it is the focus itself that is walked to.
            const auto close_to = [&](GridPoint goal, const char* note) {
                if (const auto aim = step_toward(*nav, pos, goal)) {
                    go(*aim, {!(spaced && crowded(activity, pos, *aim)), true});
                    s.note = note;
                } else {
                    s.note = "no way there";
                }
            };
            if (!nav->line_open(pos, focus->at)) {
                close_to(focus->at, "closing in");
                return s;
            }
            if (d > hi) {
                close_to(offset(focus->at, ux * hi * 0.85f, uy * hi * 0.85f),
                         "closing in");
                return s;
            }
            if (d < lo) {
                const float mid = (lo + hi) * 0.5f;
                close_to(offset(focus->at, ux * mid, uy * mid), "backing off");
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

    if (!mover_.travelling()) {
        if (const auto item = looter_.tick(cfg.loot, activity, pos, picking, now)) {
            actions.pick_up(game, player, item->id, item->grid_x, item->grid_y);
            mover_.interrupted();
            s.mode = "loot";
            s.note = item->name;
            return s;
        }
        if (!looter_.note().empty() && !looter_.stopped()) {
            s.mode = "loot";
            s.note = looter_.note();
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
