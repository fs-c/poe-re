#include "sim/combat.hpp"

#include "base/event_log.hpp"
#include "sim/beliefs.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>

namespace poe::sim {
namespace {

// A "combat" event: `what` the fight came to.
Event combat_event(const char* what) {
    auto e = events().event("combat");
    e.add("what", what);
    return e;
}

using Clock = std::chrono::steady_clock;

// Fractions of the attack range. A focus is attacked within kInRange. Gliding
// keeps between the low mark (kStayLo, kStayLoCareful when careful) and
// kStayHi. Fighting: a Kill target within kLeash.
constexpr float kInRange = 1.1f;
constexpr float kLeash = 2.0f;
constexpr float kStayHi = 0.9f;
constexpr float kStayLo = 0.5f;
constexpr float kStayLoCareful = 0.7f;
// Gliding between attacks: steps this long (at most the band's high mark), in
// kFleeDirs directions; keeping
// on the way it went is worth this much crowd.
constexpr float kGlideStep = 20.0f;
constexpr float kGlideKeep = 0.3f;
// Crowding (see crowd): a monster counts 1 at the spot, 0 from kCrowdReach
// cells. Monsters are no worry until they show they are one (careful):
// careful lasts kCarefulHold past what made it careful. Then an errand risks
// kCrowdRisk per crowd at its spot.
constexpr float kCrowdReach = 30.0f;
constexpr auto kCarefulHold = std::chrono::milliseconds(2500);
constexpr float kCrowdRisk = 5.0f;
// Ways out: straight lines kExit cells long; a monster within kBody cells of
// one (past the player) is in the way. Pinned: careful, in a crowd
// (kCrowdPinned), with kPinned of the ways out that are not into walls in
// someone's way; still pinned while fleeing down to kUnpinned. Walking the
// route turns up to kSidestepDirs directions either way round a body, on a
// step at most kSidestep long.
constexpr float kExit = 16.0f;
constexpr float kBody = 3.0f;
constexpr float kPinned = 0.5f;
constexpr float kUnpinned = 0.25f;
constexpr float kCrowdPinned = 2.5f;
constexpr int kSidestepDirs = 4;
constexpr float kSidestep = 32.0f;
// Incoming damage is averaged over this long.
constexpr auto kDangerWindow = std::chrono::milliseconds(1000);
// Fleeing: when the damage coming in would empty health within kFleeTte
// seconds; over once nothing has hit for kFleeQuiet (and health is above the
// flee mark), or health is back with less than kCalm coming in.
constexpr float kCalm = 0.01f;
// Where to flee to: trail points within this walk, spots this far out in so
// many directions. Going back along the trail is worth up to kTrailBonus
// crowd.
constexpr float kFleeTrail = 150.0f;
constexpr float kFleeDist = 60.0f;
constexpr int kFleeDirs = 16;
constexpr float kTrailBonus = 1.0f;
// The trail: a point every kTrailStep cells walked, kTrailLen of them; a jump
// further than kTrailJump (a new area, a portal) starts it again.
constexpr float kTrailStep = 8.0f;
constexpr std::size_t kTrailLen = 80;
constexpr float kTrailJump = 100.0f;
// A track not seen for this long is gone; killed when it was hit and was
// this close (location cells): well inside belief::kAwakeRange, so it did not just
// fall asleep.
constexpr auto kTrackForget = belief::kMonsterGone;
constexpr float kKillNear = belief::kKillNear;
constexpr float kNever = 1e6f;
// A monster missing from the fight list for this long is not there. While the
// scan is known to be incomplete, for kBlindHold.
constexpr auto kDropout = std::chrono::milliseconds(300);
constexpr auto kBlindHold = std::chrono::milliseconds(2000);
// Location cells from the POI stayed by within which every monster is fought.
constexpr float kGuard = 60.0f;
// UseSkill returns before the actor's current action exists: an attack that
// has not shown by then did not go out.
constexpr auto kAttackStartGrace = belief::kAttackShows;
// A live CurrentAction is one swing. Past this, stop waiting so a channel
// that is never destroyed cannot hold the Pilot.
constexpr auto kAttackHoldMax = std::chrono::milliseconds(2000);
// Worth of a monster with no limit (never given up; worth a lot, but not so
// much that an errand right there waits for it), of one attack on the way and
// what it takes, and a kill time guessed before anything is known.
constexpr float kUnlimited = 100.0f;
constexpr float kSwingWorth = 1.0f;
constexpr float kSwingCost = 0.3f;
constexpr float kGuessKill = 1.5f;
// Risk per second of doing something else: per monster to kill in reach, and
// per health max lost per second.
constexpr float kThreatPerMonster = 10.0f;
constexpr float kLifeWorth = 50.0f;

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

// The first kExit cells from `from` toward `to` have no monster's body in
// them (one behind or beside the player is not in the way).
bool way_clear(const ActivitySnapshot& activity, GridPoint from, GridPoint to) {
    const float dx = static_cast<float>(to.x - from.x);
    const float dy = static_cast<float>(to.y - from.y);
    const float len = std::sqrt(dx * dx + dy * dy);
    if (len < 1.0f) {
        return true;
    }
    const float ux = dx / len;
    const float uy = dy / len;
    const float reach = (std::min)(len, kExit);
    for (const auto& m : activity.monsters) {
        const float mx = static_cast<float>(m.at.x - from.x);
        const float my = static_cast<float>(m.at.y - from.y);
        const float along = mx * ux + my * uy;
        if (along > 0.0f && along <= reach + kBody && std::abs(mx * uy - my * ux) <= kBody) {
            return false;
        }
    }
    return true;
}

// A unit step in direction i of kFleeDirs, `r` long.
GridPoint around_at(GridPoint from, int i, float r) {
    const float a = 6.2831853f * static_cast<float>(i) / kFleeDirs;
    return offset(from, std::cos(a) * r, std::sin(a) * r);
}

TaskKey kill_key(std::int32_t id) {
    return {TaskKind::Kill, id, {}};
}

Clock::time_point first_hit(const EntityMemory& memory, std::int32_t id) {
    const Memo* m = memory.find(kill_key(id));
    return m != nullptr ? m->first : Clock::time_point{};
}

}  // namespace

float crowd(const ActivitySnapshot& activity, GridPoint p) {
    float c = 0.0f;
    for (const auto& m : activity.monsters) {
        c += (std::max)(0.0f, 1.0f - dist(p, m.at) / kCrowdReach);
    }
    return c;
}

GridPoint sidestep(const ActivitySnapshot& activity, const NavGrid& nav, GridPoint from,
                   GridPoint aim) {
    if (way_clear(activity, from, aim)) {
        return aim;
    }
    const float dx = static_cast<float>(aim.x - from.x);
    const float dy = static_cast<float>(aim.y - from.y);
    const float len = std::sqrt(dx * dx + dy * dy);
    const float step = (std::min)(len, kSidestep);
    const float at = std::atan2(dy, dx);
    for (int i = 1; i <= kSidestepDirs; ++i) {
        for (const int side : {1, -1}) {
            const float a = at + static_cast<float>(side * i) * 6.2831853f / kFleeDirs;
            const GridPoint p = offset(from, std::cos(a) * step, std::sin(a) * step);
            if (reachable(nav, from, p) && way_clear(activity, from, p)) {
                return p;
            }
        }
    }
    return aim;
}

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

void Combat::observe(const AutoPlayConfig& cfg, const ActivitySnapshot& activity,
                     const LifeSnapshot* life, const SkillSnapshot* attack,
                     const NavGrid* nav, EntityMemory& memory, Clock::time_point now,
                     Clock::duration gap) {
    window_s_ = cfg.dps_window_s;
    tooltip_dps_ =
        attack != nullptr ? static_cast<float>(attack->stats[Stat::DamagePerSecond]) / 100.0f
                          : 0.0f;
    glide_s_ = cfg.glide_s;
    if (gap > Clock::duration::zero()) {
        for (auto& [id, t] : tracks_) {
            (void)id;
            for (auto& sample : t.samples) {
                sample.first += gap;
            }
        }
    }
    if (activity.valid) {
        if (!trail_.empty() && dist(trail_.back(), activity.pos) > kTrailJump) {
            trail_.clear();
        }
        if (trail_.empty() || dist(trail_.back(), activity.pos) >= kTrailStep) {
            trail_.push_back(activity.pos);
            if (trail_.size() > kTrailLen) {
                trail_.pop_front();
            }
        }
    }
    sense_danger(life, now);
    track(activity, memory, now);
    crowd_ = activity.valid ? crowd(activity, activity.pos) : 0.0f;
    enclosed_ = activity.valid && nav != nullptr ? enclosed(activity, *nav, activity.pos) : 0.0f;
    take_stance(cfg, now);
}

float Combat::enclosed(const ActivitySnapshot& activity, const NavGrid& nav, GridPoint pos) {
    int open = 0;
    int blocked = 0;
    for (int i = 0; i < kFleeDirs; ++i) {
        const GridPoint p = around_at(pos, i, kExit);
        if (!reachable(nav, pos, p)) {
            continue;
        }
        ++open;
        blocked += way_clear(activity, pos, p) ? 0 : 1;
    }
    return open > 0 ? static_cast<float>(blocked) / static_cast<float>(open) : 0.0f;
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
        hurt_at_ = now;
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
    health_ = ehp_max > 0 ? (std::min)(1.0f, life->ehp_unreserved_ratio()) : 1.0f;
}

void Combat::take_stance(const AutoPlayConfig& cfg, Clock::time_point now) {
    if (health_ < cfg.careful_health || danger_ >= cfg.danger_space) {
        careful_until_ = now + kCarefulHold;
    }
    const bool careful = now < careful_until_;
    if (careful != careful_) {
        careful_ = careful;
        auto e = combat_event(careful ? "careful" : "at_ease");
        e.add("health", health_).add("damage", danger_).add("crowd", crowd_);
        events().write(std::move(e));
    }
    const bool emptying = danger_ > 0.0f && health_ / danger_ < kFleeTte;
    const bool pinned = careful_ && crowd_ >= kCrowdPinned &&
                        enclosed_ >= (leaving_ ? kUnpinned : kPinned);
    if (!leaving_ && (health_ < cfg.flee_health || emptying || pinned)) {
        leaving_ = true;
        auto e = combat_event("flee");
        e.add("health", health_).add("damage", danger_).add("enclosed", enclosed_);
        events().write(std::move(e));
    } else if (leaving_ && !emptying && !pinned &&
               ((health_ >= cfg.recover_health && danger_ < kCalm) ||
                (now - hurt_at_ >= kFleeQuiet && health_ >= cfg.flee_health))) {
        leaving_ = false;
        auto e = combat_event("flee_done");
        e.add("health", health_);
        events().write(std::move(e));
    }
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
        if (hit != Clock::time_point{} && t.dist <= kKillNear &&
            t.life_at_hit > 0) {
            const float took = seconds(t.seen - hit);
            if (took >= 0.2f && tooltip_dps_ > 0.0f) {
                const float dealt = static_cast<float>(t.life_at_hit) / took;
                dps_share_.add(dealt / tooltip_dps_);
                auto e = combat_event("killed");
                e.add("id", it->first).add("rarity", t.rarity).add("life", t.life_at_hit);
                e.add("secs", took).add("dps", dealt).add("tooltip_dps", tooltip_dps_);
                e.add("share", dps_share_.value());
                e.add("samples", static_cast<std::int64_t>(dps_share_.count()));
                events().write(std::move(e));
            }
        } else {
            auto e = combat_event("lost");
            e.add("id", it->first).add("rarity", t.rarity).add("d", t.dist);
            e.add("life", t.life).add("life_max", t.life_max);
            events().write(std::move(e));
        }
        it = tracks_.erase(it);
    }
}

bool Combat::guarded(const std::optional<GridPoint>& guard, const Track& t) {
    return guard && dist(t.at, *guard) <= kGuard;
}

RarityRule Combat::rule_for(const AutoPlayConfig& cfg, const std::optional<GridPoint>& guard,
                            const Track& t) const {
    if (guarded(guard, t)) {
        return {TargetPolicy::Kill, 0.0f};
    }
    return cfg.targets[t.rarity];
}

float Combat::worth(const RarityRule& rule, bool careful) {
    const float w = rule.worth > 0.0f ? rule.worth : kUnlimited;
    return careful ? w * 0.5f : w;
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
    const float d = dps();
    return d > 0.0f ? static_cast<float>(t.life) / d : kGuessKill;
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
    // Over: the next attack after the glide.
    const auto over = [&] {
        waiting_attack_ = false;
        saw_attack_ = false;
        next_attack_ = now + std::chrono::duration_cast<Clock::duration>(
                                 std::chrono::duration<float>(glide_s_));
    };
    if (waiting_attack_) {
        if (live) {
            // A finished clip before one in progress was seen is the swing
            // before (still live as this one was cast), not this one.
            saw_attack_ = saw_attack_ || !anim_done;
            const bool started = saw_attack_ || now - attack_issued_ >= kAttackStartGrace;
            if (started && (anim_done || now - attack_issued_ >= kAttackHoldMax)) {
                over();
                ignore_live_ = true;
                return false;
            }
            return true;
        }
        if (saw_attack_ || now - attack_issued_ >= kAttackStartGrace) {
            over();
            return false;
        }
        return true;
    }
    return live;
}

bool Combat::in_reach(const World& w, const Track& t) const {
    const float range = static_cast<float>(w.cfg.range);
    return w.attack != nullptr && t.dist <= range * kInRange && w.nav.line_open(w.pos, t.at);
}

bool Combat::can_attack(const World& w, const Track& t) const {
    return in_reach(w, t) && w.attack->ready() && !waiting_attack_ && w.now >= next_attack_ &&
           w.can_cast;
}

float Combat::errand_risk(const ActivitySnapshot& activity, const Task& t) const {
    return threat_ * t.cost_s + (careful_ ? kCrowdRisk * crowd(activity, t.at) : 0.0f);
}

bool Combat::propose(const World& w, EntityMemory& memory, std::vector<Task>& out) {
    const auto& cfg = w.cfg;
    const float range = static_cast<float>(cfg.range);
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
    const auto there = [&](const Track& t) {
        return w.now - t.seen <= (blind_ ? kBlindHold : kDropout);
    };
    // The Kill monsters not given up, for packs: where, worth, time to kill.
    struct Member {
        GridPoint at;
        float worth;
        float kill_s;
    };
    std::vector<Member> members;
    for (const auto& [id, t] : tracks_) {
        const RarityRule rule = rule_for(cfg, w.guard, t);
        const Memo* m = memory.find(kill_key(id));
        if (there(t) && rule.policy == TargetPolicy::Kill &&
            (m == nullptr || m->gave_up == nullptr || guarded(w.guard, t))) {
            const auto hit = m != nullptr ? m->first : Clock::time_point{};
            members.push_back({t.at, worth(rule, careful_), expected_s(t, hit, w.now)});
        }
    }
    bool fighting = false;
    for (auto& [id, t] : tracks_) {
        if (!there(t)) {
            continue;
        }
        const RarityRule rule = rule_for(cfg, w.guard, t);
        Task task;
        task.key = kill_key(id);
        task.at = t.at;
        char label[48];
        std::snprintf(label, sizeof(label), "%s #%d", kRarityNames[t.rarity], id);
        task.label = label;
        Memo& memo = memory[task.key];
        const bool given_up = memo.gave_up != nullptr && !guarded(w.guard, t);
        // Whatever the rules say: back at one in reach while damage comes in,
        // worth the health it costs over a swing (its rate is that damage's
        // threat), so a scratch does not outrank an errand.
        const auto self_defence = [&] {
            if (danger_ > 0.0f && in_reach(w, t)) {
                task.label += " (self-defence)";
                task.worth = kLifeWorth * danger_ * kSwingCost;
                task.cost_s = kSwingCost;
                return true;
            }
            return false;
        };
        if (rule.policy == TargetPolicy::Ignore) {
            if (self_defence()) {
                out.push_back(std::move(task));
            }
            continue;
        }
        if (given_up) {
            if (!self_defence()) {
                task.why_not = memo.gave_up;
            }
            out.push_back(std::move(task));
            continue;
        }
        if (rule.policy == TargetPolicy::OnTheWay) {
            // Never stopped for: one attack while it is in reach.
            if (in_reach(w, t)) {
                task.worth = kSwingWorth;
                task.cost_s = kSwingCost;
                out.push_back(std::move(task));
            }
            continue;
        }
        if (careful_ && memo.first == Clock::time_point{} && t.dist > range * kInRange &&
            !guarded(w.guard, t)) {
            task.why_not = "careful: not starting a fight";
            out.push_back(std::move(task));
            continue;
        }
        const auto detour = w.detour(t.at, range * kStayHi);
        if (!detour) {
            task.why_not = "no way there";
            out.push_back(std::move(task));
            continue;
        }
        task.worth = worth(rule, careful_);
        // How long it may take is its rule's worth. Being careful makes it
        // worth less for now (the price above), not given up for good in
        // half the time.
        const float budget = worth(rule, false);
        const float elapsed = memo.invested_s(w.now);
        const float left = eta(t, memo.first, w.now);
        if (rule.worth > 0.0f && memo.first != Clock::time_point{} &&
            (elapsed > budget || (left >= 0.0f && elapsed + left > budget * 1.25f))) {
            memo.gave_up = kGaveUpBudget;
            auto e = combat_event("gave_up");
            e.add("id", id).add("secs", elapsed).add("more", left).add("worth", budget);
            e.add("life", t.life).add("life_max", t.life_max);
            events().write(std::move(e));
            if (!self_defence()) {
                task.why_not = kGaveUpBudget;
            }
            out.push_back(std::move(task));
            continue;
        }
        // Priced as its pack (itself among them), so going there is worth
        // more where they are many; capped like one without limit.
        float pack_worth = 0.0f;
        float pack_kill_s = 0.0f;
        int pack = 0;
        for (const Member& m : members) {
            if (dist(m.at, t.at) <= static_cast<float>(cfg.pack_radius)) {
                pack_worth += m.worth;
                pack_kill_s += m.kill_s;
                ++pack;
            }
        }
        if (pack > 1) {
            task.label += " (pack of " + std::to_string(pack) + ")";
        }
        task.worth = (std::min)(pack_worth, kUnlimited);
        task.cost_s = w.time_s(*detour) + pack_kill_s;
        // One that hits while its kill is priced out (it would take longer
        // than it is worth) is hit back all the same: an attack at it in
        // reach is worth at least what the damage costs.
        if (danger_ > 0.0f && in_reach(w, t) &&
            task.worth / (std::max)(task.cost_s, kSwingCost) < kLifeWorth * danger_) {
            self_defence();
        }
        if (t.dist <= range * kLeash) {
            fighting = true;
            threat_ += kThreatPerMonster;
        }
        out.push_back(std::move(task));
    }
    return fighting;
}

std::optional<GridPoint> Combat::safest(
    const World& w, const std::vector<std::pair<GridPoint, float>>& candidates) const {
    float best_score = 0.0f;
    std::optional<GridPoint> best;
    for (const auto& [p, bonus] : candidates) {
        if (dist(w.pos, p) < kExit || !w.nav.open(p) || !way_clear(w.activity, w.pos, p)) {
            continue;
        }
        const float score = bonus - crowd(w.activity, p);
        if (!best || score > best_score) {
            best_score = score;
            best = p;
        }
    }
    return best;
}

Intent Combat::leave(const World& w, EntityMemory& memory) {
    Intent in;
    in.mode = PilotMode::Leave;
    // Back along the trail (ground already cleared), the older the better, or
    // a spot all around: whichever is least crowded, through a gap.
    std::vector<std::pair<GridPoint, float>> candidates;
    for (std::size_t i = 0; i < trail_.size(); ++i) {
        const GridPoint p = trail_[trail_.size() - 1 - i];
        const auto walk = w.around.to(p);
        if (walk && *walk <= kFleeTrail && w.nav.line_open(w.pos, p)) {
            candidates.emplace_back(p, kTrailBonus * *walk / kFleeTrail);
        }
    }
    for (const float r : {kFleeDist, kFleeDist * 0.5f}) {
        for (int i = 0; i < kFleeDirs; ++i) {
            const GridPoint p = around_at(w.pos, i, r);
            if (reachable(w.nav, w.pos, p)) {
                candidates.emplace_back(p, 0.0f);
            }
        }
    }
    const auto goal = safest(w, candidates);
    if (!goal) {
        // No gap: through the nearest one.
        std::int32_t id = 0;
        Track* nearest = nullptr;
        for (auto& [tid, t] : tracks_) {
            if (w.now - t.seen <= kDropout && (nearest == nullptr || t.dist < nearest->dist)) {
                id = tid;
                nearest = &t;
            }
        }
        if (nearest != nullptr && can_attack(w, *nearest)) {
            in = attack(w, kill_key(id), *nearest, memory);
            in.mode = PilotMode::Leave;
            in.note = "fighting the way out";
            return in;
        }
        in.note = "boxed in";
        return in;
    }
    const auto aim = w.step_to(*goal);
    if (!aim) {
        in.note = "nowhere to go";
        return in;
    }
    in.what = Intent::Do::Move;
    in.at = *aim;
    in.move = {!crowded(w.activity, w.pos, *aim), true};
    in.note = "fleeing";
    return in;
}

Intent Combat::glide(const World& w, const Track& t) {
    Intent in;
    in.mode = careful_ ? PilotMode::Space : PilotMode::Stay;
    const float range = static_cast<float>(w.cfg.range);
    const float lo = range * (careful_ ? kStayLoCareful : kStayLo);
    const float hi = range * kStayHi;
    const float step = (std::min)(kGlideStep, hi);
    std::optional<GridPoint> best;
    float best_score = 0.0f;
    float best_dx = 0.0f;
    float best_dy = 0.0f;
    for (int i = 0; i < kFleeDirs; ++i) {
        const GridPoint p = around_at(w.pos, i, step);
        if (!reachable(w.nav, w.pos, p) || !way_clear(w.activity, w.pos, p)) {
            continue;
        }
        // Out of the band, or out of sight of it: as bad as a crowd of one a
        // step.
        const float d = dist(p, t.at);
        const float astray = ((std::max)(0.0f, d - hi) + (std::max)(0.0f, lo - d)) / step +
                             (w.nav.line_open(p, t.at) ? 0.0f : 1.0f);
        const float a = 6.2831853f * static_cast<float>(i) / kFleeDirs;
        const float keep = kGlideKeep * (std::cos(a) * glide_dx_ + std::sin(a) * glide_dy_);
        const float score = keep - crowd(w.activity, p) - astray;
        if (!best || score > best_score) {
            best = p;
            best_score = score;
            best_dx = std::cos(a);
            best_dy = std::sin(a);
        }
    }
    if (!best) {
        in.note = "boxed in";
        return in;
    }
    glide_dx_ = best_dx;
    glide_dy_ = best_dy;
    in.what = Intent::Do::Move;
    in.at = *best;
    in.move = {false, false};
    in.note = "gliding";
    return in;
}

Intent Combat::close_in(const World& w, const Track& t) const {
    Intent in;
    in.mode = careful_ ? PilotMode::Space : PilotMode::Stay;
    // Inside the band, on the near side; with no straight line to it, the
    // way round walls to the monster itself.
    GridPoint goal = t.at;
    if (w.nav.line_open(w.pos, t.at)) {
        const float d = (std::max)(t.dist, 1.0f);
        const float f = static_cast<float>(w.cfg.range) * kStayHi * 0.85f / d;
        goal = offset(t.at, static_cast<float>(w.pos.x - t.at.x) * f,
                      static_cast<float>(w.pos.y - t.at.y) * f);
    }
    const auto aim = w.step_to(goal);
    if (!aim) {
        in.note = "no way there";
        return in;
    }
    in.what = Intent::Do::Move;
    in.at = *aim;
    in.move = {!(careful_ && crowded(w.activity, w.pos, *aim)), true};
    in.note = "closing in";
    return in;
}

Intent Combat::attack(const World& w, const TaskKey& key, Track& t, EntityMemory& memory) {
    waiting_attack_ = true;
    saw_attack_ = false;
    ignore_live_ = false;
    attack_issued_ = w.now;
    Memo& memo = memory[key];
    if (memo.first == Clock::time_point{}) {
        memo.first = w.now;
        t.life_at_hit = t.life;
        t.samples.assign(1, {w.now, t.life});
    }
    auto e = combat_event("attack");
    e.add("id", key.id).add("skill", w.attack->name).add("rarity", t.rarity).add("d", t.dist);
    e.add("life", t.life).add("life_max", t.life_max);
    events().write(std::move(e));
    Intent in;
    in.mode = PilotMode::Attack;
    in.what = Intent::Do::Cast;
    in.skill = w.attack;
    in.at = t.at;
    in.note = w.attack->name;
    return in;
}

Intent Combat::run(const World& w, const Task& task, EntityMemory& memory) {
    if (task.key.kind == TaskKind::Leave) {
        return leave(w, memory);
    }
    Intent in;
    in.mode = PilotMode::Attack;
    const auto it = tracks_.find(task.key.id);
    if (it == tracks_.end()) {
        in.note = "gone";
        return in;
    }
    Track& t = it->second;
    if (can_attack(w, t)) {
        return attack(w, task.key, t, memory);
    }
    const Memo& memo = memory[task.key];
    const float range = static_cast<float>(w.cfg.range);
    const bool kill = rule_for(w.cfg, w.guard, t).policy == TargetPolicy::Kill &&
                      (memo.gave_up == nullptr || guarded(w.guard, t));
    if (kill && t.dist <= range * kStayHi && w.nav.line_open(w.pos, t.at)) {
        return glide(w, t);
    }
    const bool ahead = static_cast<float>(t.at.x - w.pos.x) * w.route_dx +
                           static_cast<float>(t.at.y - w.pos.y) * w.route_dy >
                       0.0f;
    // One not hit yet is closed in on even when ahead: a travel skill or blink
    // along the route would carry past it out of range.
    const bool unhit = memo.first == Clock::time_point{};
    if (kill && (unhit || !ahead)) {
        return close_in(w, t);
    }
    // Ahead, or one attack on the way: on along the route, which leads to it.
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
                       m != nullptr && m->gave_up != nullptr && !guarded(guard, t)});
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
