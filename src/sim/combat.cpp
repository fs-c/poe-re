#include "sim/combat.hpp"

#include "game/log.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

// Fractions of the attack range. A focus is attacked within kInRange. Staying
// keeps between the low mark (kStayLo, kStayLoSpaced while taking damage) and
// kStayHi. A Kill focus that is not ahead holds the Pilot once it is further
// than kKeepUp. Fighting: a Kill target within kLeash.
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
// Leaving: how far away to look for a spot, in how many directions.
constexpr float kFleeDist = 60.0f;
constexpr int kFleeDirs = 16;
// Incoming damage is averaged over this long.
constexpr auto kDangerWindow = std::chrono::milliseconds(2000);
// A track not seen for this long is gone; killed when it was hit and was
// this close (fraction of kScanRange), which is no walking out of range.
constexpr auto kTrackForget = std::chrono::milliseconds(500);
constexpr float kKillNear = 0.75f;
constexpr float kNever = 1e6f;
// A monster missing from the fight list for this long is not there. While the
// scan is known to be incomplete, for kBlindHold.
constexpr auto kDropout = std::chrono::milliseconds(300);
constexpr auto kBlindHold = std::chrono::milliseconds(2000);
// Location cells from the POI stayed by within which every monster is fought.
constexpr float kGuard = 60.0f;
// UseSkill returns before the actor's current action exists.
constexpr auto kAttackStartGrace = std::chrono::milliseconds(250);
// A live CurrentAction is one swing. Past this, stop waiting so a channel
// that is never destroyed cannot hold the Pilot.
constexpr auto kAttackHoldMax = std::chrono::milliseconds(2000);
constexpr float kLearn = 0.3f;
// Worth of a monster with no limit, of one attack on the way and what it
// takes, and a kill time guessed before anything is known.
constexpr float kUnlimited = 1000.0f;
constexpr float kSwingWorth = 1.0f;
constexpr float kSwingCost = 0.3f;
constexpr float kGuessKill = 1.5f;
// Risk per second of doing something else: per monster to kill in reach, and
// per health max lost per second.
constexpr float kThreatPerMonster = 10.0f;
constexpr float kLifeWorth = 50.0f;
constexpr const char* kGaveUpBudget = "taking longer than it is worth";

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

// `p` is floor on a straight open line from `pos`.
bool reachable(const NavGrid& nav, GridPoint pos, GridPoint p) {
    return nav.open(p) && nav.line_open(pos, p);
}

TaskKey kill_key(std::int32_t id) {
    return {TaskKind::Kill, id, {}};
}

Clock::time_point first_hit(const EntityMemory& memory, std::int32_t id) {
    const Memo* m = memory.find(kill_key(id));
    return m != nullptr ? m->first : Clock::time_point{};
}

}  // namespace

bool crowded(const ActivitySnapshot& activity, GridPoint from, GridPoint to) {
    // Location cells from the stretch that count as in the way.
    constexpr float kCrowd = 12.0f;
    for (const auto& h : activity.monsters) {
        if (to_segment(h.at, from, to) <= kCrowd) {
            return true;
        }
    }
    return false;
}

void Combat::observe(const ActivitySnapshot& activity, const LifeSnapshot* life,
                     float window_s, EntityMemory& memory, Clock::time_point now,
                     Clock::duration gap) {
    window_s_ = window_s;
    if (gap > Clock::duration::zero()) {
        for (auto& [id, t] : tracks_) {
            (void)id;
            for (auto& sample : t.samples) {
                sample.first += gap;
            }
        }
    }
    sense_danger(life, now);
    track(activity, memory, now);
}

void Combat::sense_danger(const LifeSnapshot* life, Clock::time_point now) {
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
    danger_ = ehp_max > 0 ? static_cast<float>(lost) / static_cast<float>(ehp_max) /
                                seconds(kDangerWindow)
                          : 0.0f;
}

void Combat::track(const ActivitySnapshot& activity, EntityMemory& memory,
                   Clock::time_point now) {
    const GridPoint pos = activity.pos;
    blind_ = !activity.incomplete.empty();
    for (auto& [id, t] : tracks_) {
        (void)id;
        t.dist = dist(pos, t.at);
    }
    for (const auto& h : activity.monsters) {
        Track& t = tracks_[h.id];
        t.at = h.at;
        t.rarity = h.rarity;
        t.life = h.life;
        t.life_max = h.life_max;
        t.dist = dist(pos, t.at);
        t.seen = now;
        if (first_hit(memory, h.id) != Clock::time_point{}) {
            // A sample on a change of life, or a tenth of a second on.
            if (t.samples.empty() || t.samples.back().second != t.life ||
                now - t.samples.back().first >= std::chrono::milliseconds(100)) {
                t.samples.emplace_back(now, t.life);
            }
            // Keep the newest sample at or before the window's start.
            const auto cutoff = now - std::chrono::duration_cast<Clock::duration>(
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
        const auto hit = first_hit(memory, it->first);
        if (hit != Clock::time_point{} && t.dist <= kScanRange * kKillNear &&
            t.life_at_hit > 0) {
            const float took = seconds(t.seen - hit);
            if (took >= 0.2f) {
                const float sample = static_cast<float>(t.life_at_hit) / took;
                dps_ = dps_ <= 0.0f ? sample : dps_ + kLearn * (sample - dps_);
                dbg("combat: #%d killed, rarity %d life %d in %.1fs, dps %.0f", it->first,
                    t.rarity, t.life_at_hit, took, dps_);
            }
        } else {
            dbg("combat: #%d lost, rarity %d at %.0f cells, life %d/%d", it->first,
                t.rarity, t.dist, t.life, t.life_max);
        }
        it = tracks_.erase(it);
    }
}

RarityRule Combat::rule_for(const AutoPlayConfig& cfg, const std::optional<GridPoint>& guard,
                            const Track& t) const {
    const RarityRule& r = cfg.targets[t.rarity];
    if (r.policy != TargetPolicy::Kill && guard && dist(t.at, *guard) <= kGuard) {
        return {TargetPolicy::Kill, 0.0f};
    }
    return r;
}

float Combat::worth(const RarityRule& rule, bool spaced) {
    const float w = rule.worth > 0.0f ? rule.worth : kUnlimited;
    return spaced ? w * 0.5f : w;
}

float Combat::damage_rate(const Track& t, Clock::time_point hit, Clock::time_point now) const {
    if (hit == Clock::time_point{} || t.samples.empty() || seconds(now - hit) < window_s_) {
        return -1.0f;
    }
    const auto& from = t.samples.front();
    const float span = seconds(now - from.first);
    if (span <= 0.0f) {
        return -1.0f;
    }
    return static_cast<float>(from.second - t.life) / span;
}

float Combat::eta(const Track& t, Clock::time_point hit, Clock::time_point now) const {
    const float rate = damage_rate(t, hit, now);
    if (rate < 0.0f) {
        return -1.0f;
    }
    return rate > 0.0f ? static_cast<float>(t.life) / rate : kNever;
}

float Combat::expected_s(const Track& t, Clock::time_point hit, Clock::time_point now) const {
    if (const float left = eta(t, hit, now); left >= 0.0f) {
        return left;
    }
    return dps_ > 0.0f ? static_cast<float>(t.life) / dps_ : kGuessKill;
}

bool Combat::swinging(const SkillsSnapshot& skills, Clock::time_point now) {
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

bool Combat::can_attack(const World& w, const Track& t) const {
    const float range = static_cast<float>(w.cfg.range);
    return w.attack != nullptr && w.attack->ready() && w.now >= next_attack_ &&
           w.can_cast && t.dist <= range * kInRange && w.nav.line_open(w.pos, t.at);
}

bool Combat::propose(const World& w, EntityMemory& memory, std::vector<Task>& out) {
    const auto& cfg = w.cfg;
    const float range = static_cast<float>(cfg.range);
    if (danger_ >= cfg.danger_leave) {
        leaving_ = true;
    } else if (danger_ < cfg.danger_space) {
        leaving_ = false;
    }
    if (leaving_) {
        Task t;
        t.key = {TaskKind::Leave, 0, {}};
        t.tier = Tier::Safety;
        t.at = w.pos;
        t.label = "away from the monsters";
        t.worth = 1.0f;
        t.cost_s = 1.0f;
        out.push_back(std::move(t));
    }
    threat_ = kLifeWorth * danger_;
    bool fighting = false;
    for (auto& [id, t] : tracks_) {
        if (w.now - t.seen > (blind_ ? kBlindHold : kDropout)) {
            continue;
        }
        const RarityRule rule = rule_for(cfg, w.guard, t);
        if (rule.policy == TargetPolicy::Ignore) {
            continue;
        }
        Task task;
        task.key = kill_key(id);
        task.at = t.at;
        char label[48];
        std::snprintf(label, sizeof(label), "%s #%d", kRarityNames[t.rarity], id);
        task.label = label;
        Memo& memo = memory[task.key];
        if (memo.gave_up != nullptr) {
            task.why_not = memo.gave_up;
            out.push_back(std::move(task));
            continue;
        }
        if (rule.policy == TargetPolicy::OnTheWay) {
            // Never stopped for: one attack while one can go out.
            if (can_attack(w, t)) {
                task.worth = kSwingWorth;
                task.cost_s = kSwingCost;
                out.push_back(std::move(task));
            }
            continue;
        }
        const auto detour = w.detour(t.at, range * kStayHi);
        if (!detour) {
            task.why_not = "no way there";
            out.push_back(std::move(task));
            continue;
        }
        task.worth = worth(rule, w.spaced);
        const float elapsed = memo.invested_s(w.now);
        const float left = eta(t, memo.first, w.now);
        if (rule.worth > 0.0f && memo.first != Clock::time_point{} &&
            (elapsed > task.worth || (left >= 0.0f && elapsed + left > task.worth * 1.25f))) {
            memo.gave_up = kGaveUpBudget;
            dbg("combat: #%d gave up: %.1fs since first hit, %.1fs more expected, "
                "worth %.1f%s, life %d/%d",
                id, elapsed, left, task.worth, w.spaced ? " (halved)" : "", t.life,
                t.life_max);
            task.why_not = kGaveUpBudget;
            out.push_back(std::move(task));
            continue;
        }
        task.cost_s = w.time_s(*detour) + expected_s(t, memo.first, w.now);
        if (t.dist <= range * kLeash) {
            fighting = true;
            threat_ += kThreatPerMonster;
        }
        out.push_back(std::move(task));
    }
    return fighting;
}

Intent Combat::leave(const World& w) const {
    Intent in;
    in.mode = PilotMode::Leave;
    float best_score = -1.0f;
    GridPoint best{};
    for (const float r : {kFleeDist, kFleeDist * 0.5f}) {
        for (int i = 0; i < kFleeDirs; ++i) {
            const float a = 6.2831853f * static_cast<float>(i) / kFleeDirs;
            const GridPoint p = offset(w.pos, std::cos(a) * r, std::sin(a) * r);
            if (!reachable(w.nav, w.pos, p)) {
                continue;
            }
            float score = kNever;
            for (const auto& h : w.activity.monsters) {
                score = (std::min)(score, dist(p, h.at));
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
        in.note = "nowhere to go";
        return in;
    }
    in.what = Intent::Do::Move;
    in.at = best;
    in.move = {!crowded(w.activity, w.pos, best), true};
    return in;
}

Intent Combat::stay(const World& w, const Track& t) {
    // In range of it, out of its face, strafing between attacks.
    Intent in;
    in.mode = w.spaced ? PilotMode::Space : PilotMode::Stay;
    const float range = static_cast<float>(w.cfg.range);
    const float fx = static_cast<float>(t.at.x - w.pos.x);
    const float fy = static_cast<float>(t.at.y - w.pos.y);
    const float d = (std::max)(t.dist, 1.0f);
    const float ux = -fx / d;
    const float uy = -fy / d;
    const float hi = range * kStayHi;
    const float lo = range * (w.spaced ? kStayLoSpaced : kStayLo);
    // Closing in goes round walls; with no straight line to it, it is the
    // monster itself that is walked to.
    const auto close_to = [&](GridPoint goal, const char* note) {
        if (const auto aim = w.step_to(goal)) {
            in.what = Intent::Do::Move;
            in.at = *aim;
            in.move = {!(w.spaced && crowded(w.activity, w.pos, *aim)), true};
            in.note = note;
        } else {
            in.note = "no way there";
        }
        return in;
    };
    if (!w.nav.line_open(w.pos, t.at)) {
        return close_to(t.at, "closing in");
    }
    if (d > hi) {
        return close_to(offset(t.at, ux * hi * 0.85f, uy * hi * 0.85f), "closing in");
    }
    if (d < lo) {
        const float mid = (lo + hi) * 0.5f;
        return close_to(offset(t.at, ux * mid, uy * mid), "backing off");
    }
    float wait = seconds(next_attack_ - w.now);
    if (w.attack != nullptr) {
        wait = (std::max)(wait, w.attack->cooldown_remaining);
    }
    if (w.attack == nullptr || wait < kStrafeMin) {
        in.note = w.attack == nullptr ? "no attack skill" : "in range";
        return in;
    }
    const float step =
        std::clamp(w.model.walk.speed * wait / d, kStrafeStepMin, kStrafeStepMax);
    const float at = std::atan2(uy, ux);
    for (const int side : {strafe_side_, -strafe_side_}) {
        const float a = at + static_cast<float>(side) * step;
        const GridPoint p = offset(t.at, std::cos(a) * d, std::sin(a) * d);
        if (reachable(w.nav, w.pos, p)) {
            strafe_side_ = side;
            in.what = Intent::Do::Move;
            in.at = p;
            in.move = {false, false};
            in.note = "strafing";
            return in;
        }
    }
    in.note = "in range";
    return in;
}

Intent Combat::run(const World& w, const Task& task, EntityMemory& memory) {
    if (task.key.kind == TaskKind::Leave) {
        return leave(w);
    }
    Intent in;
    in.mode = PilotMode::Attack;
    const auto it = tracks_.find(task.key.id);
    if (it == tracks_.end()) {
        in.note = "gone";
        return in;
    }
    Track& t = it->second;
    Memo& memo = memory[task.key];
    if (can_attack(w, t)) {
        next_attack_ = w.now + std::chrono::duration_cast<Clock::duration>(
                                   std::chrono::duration<float>(w.cfg.attack_pause_s));
        waiting_attack_ = true;
        saw_attack_ = false;
        ignore_live_ = false;
        attack_issued_ = w.now;
        if (memo.first == Clock::time_point{}) {
            memo.first = w.now;
            t.life_at_hit = t.life;
            t.samples.assign(1, {w.now, t.life});
        }
        dbg("combat: attack #%d with %s, rarity %d at %.0f cells, life %d/%d",
            task.key.id, w.attack->name.c_str(), t.rarity, t.dist, t.life, t.life_max);
        in.what = Intent::Do::Cast;
        in.skill = w.attack;
        in.at = t.at;
        in.note = w.attack->name;
        return in;
    }
    const float range = static_cast<float>(w.cfg.range);
    const bool kill = rule_for(w.cfg, w.guard, t).policy == TargetPolicy::Kill;
    const bool ahead = static_cast<float>(t.at.x - w.pos.x) * w.route_dx +
                           static_cast<float>(t.at.y - w.pos.y) * w.route_dy >
                       0.0f;
    // One not hit yet is stayed for even when ahead: a travel skill or blink
    // along the route would carry past it out of range.
    const bool unhit = memo.first == Clock::time_point{};
    if (kill && (unhit || (!ahead && t.dist > range * kKeepUp))) {
        return stay(w, t);
    }
    // Ahead: on along the route, which leads to it.
    in.what = Intent::Do::Route;
    in.note = "on along the route";
    return in;
}

std::vector<TrackView> Combat::tracks(const AutoPlayConfig& cfg,
                                      const std::optional<GridPoint>& guard,
                                      const EntityMemory& memory) const {
    std::vector<TrackView> out;
    for (const auto& [id, t] : tracks_) {
        const Memo* m = memory.find(kill_key(id));
        out.push_back({id, t.at, t.rarity, rule_for(cfg, guard, t).policy,
                       m != nullptr && m->gave_up != nullptr});
    }
    return out;
}

std::optional<FocusView> Combat::focus(std::int32_t id, const AutoPlayConfig& cfg,
                                       const std::optional<GridPoint>& guard,
                                       const EntityMemory& memory,
                                       Clock::time_point now) const {
    const auto it = tracks_.find(id);
    if (it == tracks_.end()) {
        return std::nullopt;
    }
    const Track& t = it->second;
    const auto hit = first_hit(memory, id);
    const RarityRule rule = rule_for(cfg, guard, t);
    FocusView f;
    f.id = id;
    f.at = t.at;
    f.rarity = t.rarity;
    f.life = t.life_max > 0 ? static_cast<float>(t.life) / static_cast<float>(t.life_max)
                            : 0.0f;
    f.eta_s = eta(t, hit, now);
    f.elapsed_s = hit != Clock::time_point{} ? seconds(now - hit) : -1.0f;
    f.worth = rule.policy == TargetPolicy::Kill ? rule.worth : 0.0f;
    f.dps = (std::max)(damage_rate(t, hit, now), 0.0f);
    return f;
}

}  // namespace poe::sim
