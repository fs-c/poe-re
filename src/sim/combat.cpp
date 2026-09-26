#include "sim/combat.hpp"

#include "game/log.hpp"
#include "game/offsets.hpp"
#include "sim/rf_stand.hpp"

#include <cmath>
#include <cstdio>
#include <vector>

namespace poe::sim {
namespace {

constexpr float kTooCloseFrac = 0.80f;
constexpr float kShootFrac = 1.10f;
constexpr float kOrbitStep = 0.50f;
constexpr float kCrowdFrac = 0.55f;
constexpr int kFocusSwitch = 40;
constexpr auto kAttackInterval = std::chrono::milliseconds(400);
constexpr auto kMoveInterval = std::chrono::milliseconds(320);
constexpr auto kFleeInterval = std::chrono::milliseconds(200);
// UseSkillAtTarget returns before the actor's current action exists.
constexpr auto kAttackStartGrace = std::chrono::milliseconds(250);
// A live CurrentAction is one swing. Past this, stop waiting so a channel
// that is never destroyed cannot hold combat open.
constexpr auto kAttackHoldMax = std::chrono::milliseconds(2000);
// Close enough to a chosen cell to stop clicking. About one tile, on a
// monster's body.
constexpr int kRfOnTopCells = 18;
constexpr int kRfStuckProgress = 8;
constexpr int kRfSameGoal = 16;
constexpr int kRfGoalFresh = 0x7fffffff;
constexpr auto kRfStuck = std::chrono::milliseconds(2000);
constexpr auto kRfYield = std::chrono::milliseconds(2000);

struct Threat {
    std::int32_t x = 0;
    std::int32_t y = 0;
    int dist_sq = 0;
    std::int32_t life_max = 0;
};

int dist_sq(int ax, int ay, int bx, int by) {
    const long long dx = static_cast<long long>(ax) - bx;
    const long long dy = static_cast<long long>(ay) - by;
    const long long s = dx * dx + dy * dy;
    if (s > 0x7fffffffLL) {
        return 0x7fffffff;
    }
    return static_cast<int>(s);
}

bool cell_open(const poe::WalkMap* walk, int x, int y) {
    if (walk == nullptr || !walk->valid) {
        return true;
    }
    if (x < 0 || y < 0 || x >= walk->width || y >= walk->height) {
        return false;
    }
    return walk->nibble(x, y) != 0;
}

const poe::SkillSnapshot* find_attack(const poe::SkillsSnapshot* skills,
                                      const std::string& id) {
    if (skills == nullptr || id.empty()) {
        return nullptr;
    }
    for (const auto& skill : skills->skills) {
        if (skill.id == poe::off::kSkillIdMove || skill.id_name != id) {
            continue;
        }
        return &skill;
    }
    return nullptr;
}

std::uint16_t find_move_key(const poe::SkillsSnapshot* skills) {
    if (skills == nullptr) {
        return 0;
    }
    for (const auto& skill : skills->skills) {
        if (skill.id == poe::off::kSkillIdMove && skill.flags != 0) {
            return skill.flags;
        }
    }
    return 0;
}

void append_casting(CombatAction& action, const poe::SkillsSnapshot* skills) {
    action.note += " · casting";
    if (skills != nullptr && skills->anim_duration > 0.0f) {
        char buf[48];
        std::snprintf(buf, sizeof(buf), " %.2f/%.2fs", skills->anim_elapsed,
                      skills->anim_duration);
        action.note += buf;
    }
}

void append_pool(std::string& note, std::int32_t life) {
    char buf[32];
    if (life >= 1000000) {
        std::snprintf(buf, sizeof(buf), " · %.1fM",
                      static_cast<double>(life) / 1000000.0);
    } else if (life >= 1000) {
        std::snprintf(buf, sizeof(buf), " · %dk", life / 1000);
    } else {
        std::snprintf(buf, sizeof(buf), " · %d", life);
    }
    note += buf;
}

// Open cell to walk to. False when the player is already inside `arrive` of
// the target, or already on the closest open cell.
bool approach_cell(const poe::WalkMap* walk, int tx, int ty, int px, int py,
                   int arrive, int* out_x, int* out_y) {
    if (dist_sq(px, py, tx, ty) <= arrive * arrive) {
        return false;
    }
    const int arrive_sq = arrive * arrive;
    const int here_sq = 18 * 18;
    bool found = false;
    int best_player = 0x7fffffff;
    int best_x = tx;
    int best_y = ty;
    for (int dy = -arrive; dy <= arrive; ++dy) {
        for (int dx = -arrive; dx <= arrive; ++dx) {
            if (dist_sq(dx, dy, 0, 0) > arrive_sq) {
                continue;
            }
            const int x = tx + dx;
            const int y = ty + dy;
            if (!cell_open(walk, x, y)) {
                continue;
            }
            const int to_player = dist_sq(x, y, px, py);
            if (!found || to_player < best_player) {
                found = true;
                best_player = to_player;
                best_x = x;
                best_y = y;
            }
        }
    }
    if (!found) {
        const int wide = arrive + 48;
        int best_target = 0x7fffffff;
        for (int dy = -wide; dy <= wide; ++dy) {
            for (int dx = -wide; dx <= wide; ++dx) {
                const int x = tx + dx;
                const int y = ty + dy;
                if (!cell_open(walk, x, y)) {
                    continue;
                }
                const int to_target = dist_sq(x, y, tx, ty);
                if (to_target < best_target) {
                    found = true;
                    best_target = to_target;
                    best_x = x;
                    best_y = y;
                }
            }
        }
    }
    if (!found || dist_sq(px, py, best_x, best_y) <= here_sq) {
        return false;
    }
    *out_x = best_x;
    *out_y = best_y;
    return true;
}

bool rf_open(const void* ctx, int x, int y) {
    return cell_open(static_cast<const poe::WalkMap*>(ctx), x, y);
}

int dist_cells(int sq) {
    if (sq <= 0) {
        return 0;
    }
    return static_cast<int>(std::lround(std::sqrt(static_cast<double>(sq))));
}

bool crowded(const std::vector<Threat>& threats, int x, int y, int close_sq) {
    for (const auto& threat : threats) {
        if (dist_sq(x, y, threat.x, threat.y) < close_sq) {
            return true;
        }
    }
    return false;
}

}  // namespace

void Combat::reset() {
    side_ = 1;
    orbit_angle_ = 0.0f;
    orbit_set_ = false;
    focus_x_ = 0;
    focus_y_ = 0;
    next_attack_ = {};
    next_move_ = {};
    attack_issued_ = {};
    next_log_ = {};
    waiting_attack_ = false;
    saw_attack_ = false;
    ignore_live_ = false;
    step_due_ = false;
    log_key_ = -1;
    rf_goal_x_ = 0;
    rf_goal_y_ = 0;
    rf_goal_dist_ = kRfGoalFresh;
    rf_goal_at_ = {};
    rf_yield_until_ = {};
}

bool Combat::attack_busy(const poe::SkillsSnapshot* skills,
                         std::chrono::steady_clock::time_point now) {
    const bool live = skills != nullptr && skills->using_skill &&
                      skills->current_action != 0;
    if (!live) {
        ignore_live_ = false;
    } else if (ignore_live_) {
        return false;
    }
    const bool anim_done = skills != nullptr && skills->anim_duration > 0.05f &&
                           skills->anim_elapsed + 0.05f >= skills->anim_duration;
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

CombatAction Combat::evaluate(const CombatConfig& cfg,
                              const poe::ActivitySnapshot& activity,
                              const poe::SkillsSnapshot* skills,
                              bool exploring,
                              std::chrono::steady_clock::time_point now) {
    if (!exploring) {
        orbit_set_ = false;
        waiting_attack_ = false;
        saw_attack_ = false;
        ignore_live_ = false;
        step_due_ = false;
        return {};
    }
    switch (cfg.style) {
    case PlayStyle::KeepRange:
        rf_yield_until_ = {};
        rf_goal_dist_ = kRfGoalFresh;
        return keep_range(cfg, activity, skills, now);
    case PlayStyle::RighteousFire:
        return righteous_fire(cfg, activity, skills, now);
    }
    return {};
}

CombatAction Combat::keep_range(const CombatConfig& cfg,
                                const poe::ActivitySnapshot& activity,
                                const poe::SkillsSnapshot* skills,
                                std::chrono::steady_clock::time_point now) {
    CombatAction action;
    const int range_cells = clamp_keep_range(cfg.range_cells);
    int engage_cells = range_cells + range_cells / 2;
    if (engage_cells < range_cells + 16) {
        engage_cells = range_cells + 16;
    }
    if (!cfg.weave) {
        step_due_ = false;
    }
    if (!activity.valid) {
        return action;
    }

    const int px = activity.grid_x;
    const int py = activity.grid_y;
    const int engage_sq = engage_cells * engage_cells;
    std::vector<Threat> threats;
    Threat focus;
    bool have_focus = false;
    for (const auto& hostile : activity.map_hostiles) {
        const int d = dist_sq(px, py, hostile.grid_x, hostile.grid_y);
        if (d > engage_sq) {
            continue;
        }
        Threat threat;
        threat.x = hostile.grid_x;
        threat.y = hostile.grid_y;
        threat.dist_sq = d;
        if (!have_focus || d < focus.dist_sq) {
            focus = threat;
            have_focus = true;
        }
        threats.push_back(threat);
    }
    const auto trace = [&](bool busy) {
        if (action.engaged) {
            char count[24];
            std::snprintf(count, sizeof(count), " · %d",
                          static_cast<int>(threats.size()));
            action.note += count;
        }
        const int dist =
            have_focus ? static_cast<int>(std::lround(std::sqrt(
                             static_cast<float>(focus.dist_sq))))
                       : -1;
        const int key = (action.engaged ? 1 : 0) | (action.attack ? 2 : 0) |
                        (action.move ? 4 : 0) | (busy ? 8 : 0) |
                        (static_cast<int>(threats.size()) << 4);
        if (key == log_key_ && !(action.engaged && now >= next_log_)) {
            return;
        }
        log_key_ = key;
        next_log_ = now + std::chrono::seconds(1);
        poe::dbg(
            "combat %s hostiles=%d dist=%d attack=%d move=%d busy=%d "
            "ignore=%d using=%d sid=%d anim=%.2f/%.2f aim=%d,%d at=%d,%d",
            action.engaged ? "engage" : "idle",
            static_cast<int>(threats.size()), dist, action.attack ? 1 : 0,
            action.move ? 1 : 0, busy ? 1 : 0, ignore_live_ ? 1 : 0,
            skills != nullptr && skills->using_skill ? 1 : 0,
            skills != nullptr ? static_cast<int>(skills->current_skill_id) : 0,
            skills != nullptr ? skills->anim_elapsed : 0.0f,
            skills != nullptr ? skills->anim_duration : 0.0f, action.aim_x,
            action.aim_y, have_focus ? focus.x : 0, have_focus ? focus.y : 0);
    };
    if (!have_focus) {
        orbit_set_ = false;
        const bool busy = attack_busy(skills, now);
        if (busy) {
            action.engaged = true;
            action.note = "keep range";
            append_casting(action, skills);
        }
        trace(busy);
        return action;
    }

    action.engaged = true;
    action.note = "keep range";
    action.aim_x = focus.x;
    action.aim_y = focus.y;
    action.move_key = find_move_key(skills);

    const float dist = std::sqrt(static_cast<float>(focus.dist_sq));
    const float away_x = static_cast<float>(px - focus.x);
    const float away_y = static_cast<float>(py - focus.y);
    const float away = std::atan2(away_y, away_x);
    if (!orbit_set_ ||
        dist_sq(focus_x_, focus_y_, focus.x, focus.y) > kFocusSwitch * kFocusSwitch) {
        orbit_angle_ = away;
        orbit_set_ = true;
    }
    focus_x_ = focus.x;
    focus_y_ = focus.y;

    const auto* walk = activity.walk.get();
    const float range = static_cast<float>(range_cells);
    const int close_sq = static_cast<int>((range * kCrowdFrac) * (range * kCrowdFrac));
    const bool too_close = dist < range * kTooCloseFrac;
    const auto ring_at = [&](float ang, int* x, int* y) {
        *x = focus.x + static_cast<int>(std::lround(std::cos(ang) * range));
        *y = focus.y + static_cast<int>(std::lround(std::sin(ang) * range));
    };
    const float step = kOrbitStep * static_cast<float>(side_);
    int stand_x = px;
    int stand_y = py;
    float chosen_angle = orbit_angle_;
    int chosen_side = side_;
    bool found = false;
    ring_at(orbit_angle_, &stand_x, &stand_y);
    const bool at_ring = dist_sq(px, py, stand_x, stand_y) <= 18 * 18;
    if (!too_close && !at_ring && cell_open(walk, stand_x, stand_y) &&
        !crowded(threats, stand_x, stand_y, close_sq)) {
        found = true;
    } else {
        bool found_crowded = false;
        int crowded_x = px;
        int crowded_y = py;
        float crowded_angle = orbit_angle_;
        const float prefer = too_close ? away : orbit_angle_ + step;
        for (int i = 0; i < 8; ++i) {
            const float use = prefer + step * static_cast<float>(i);
            int x = 0;
            int y = 0;
            ring_at(use, &x, &y);
            if (!cell_open(walk, x, y)) {
                continue;
            }
            if (crowded(threats, x, y, close_sq)) {
                if (!found_crowded) {
                    crowded_x = x;
                    crowded_y = y;
                    crowded_angle = use;
                    found_crowded = true;
                }
                continue;
            }
            stand_x = x;
            stand_y = y;
            chosen_angle = use;
            if (i >= 4) {
                chosen_side = -side_;
            }
            found = true;
            break;
        }
        if (!found && found_crowded) {
            stand_x = crowded_x;
            stand_y = crowded_y;
            chosen_angle = crowded_angle;
            chosen_side = -side_;
            found = true;
        }
        if (!found) {
            side_ = -side_;
        }
    }

    action.has_move = found;
    action.move_x = stand_x;
    action.move_y = stand_y;

    const bool in_shoot = dist <= range * kShootFrac;
    const auto* attack = find_attack(skills, cfg.attack_id);
    const bool attack_ready =
        attack != nullptr && attack->flags != 0 && attack->usable &&
        !attack->on_cooldown && now >= next_attack_ && in_shoot && !too_close;

    if (attack == nullptr) {
        action.note += " · no attack skill";
    }
    if (action.move_key == 0) {
        action.note += " · no Move skill";
    }

    const auto move_wait = too_close ? kFleeInterval : kMoveInterval;
    const bool move_ready = found && action.move_key != 0 && now >= next_move_;

    if (attack_busy(skills, now)) {
        append_casting(action, skills);
        trace(true);
        return action;
    }

    if (too_close && move_ready) {
        action.move = true;
        orbit_angle_ = chosen_angle;
        side_ = chosen_side;
        next_move_ = now + move_wait;
        step_due_ = false;
        trace(false);
        return action;
    }
    if (step_due_) {
        if (move_ready) {
            action.move = true;
            orbit_angle_ = chosen_angle;
            side_ = chosen_side;
            next_move_ = now + move_wait;
            step_due_ = false;
            action.note += " · step";
            trace(false);
            return action;
        }
        if (found && action.move_key != 0) {
            action.note += " · step";
            trace(false);
            return action;
        }
        step_due_ = false;
    }
    if (attack_ready) {
        action.attack = true;
        action.skill_key = attack->flags;
        next_attack_ = now + kAttackInterval;
        waiting_attack_ = true;
        saw_attack_ = false;
        ignore_live_ = false;
        attack_issued_ = now;
        step_due_ = cfg.weave;
        action.note += " · attack";
        trace(false);
        return action;
    }
    if (move_ready) {
        action.move = true;
        orbit_angle_ = chosen_angle;
        side_ = chosen_side;
        next_move_ = now + move_wait;
    }
    trace(false);
    return action;
}

CombatAction Combat::righteous_fire(const CombatConfig& cfg,
                                    const poe::ActivitySnapshot& activity,
                                    const poe::SkillsSnapshot* skills,
                                    std::chrono::steady_clock::time_point now) {
    CombatAction action;
    action.move_label = "close";
    step_due_ = false;
    if (!activity.valid) {
        return action;
    }

    const int px = activity.grid_x;
    const int py = activity.grid_y;
    const auto trace = [&](bool busy, int hostiles, int covered, int dist,
                           std::int32_t peak, bool heavy) {
        const int key = (action.engaged ? 1 : 0) | (action.attack ? 2 : 0) |
                        (action.move ? 4 : 0) | (busy ? 8 : 0) |
                        (heavy ? 16 : 0) | (covered << 5);
        if (key == log_key_ && !(action.engaged && now >= next_log_)) {
            return;
        }
        log_key_ = key;
        next_log_ = now + std::chrono::seconds(1);
        poe::dbg(
            "combat rf %s hostiles=%d covered=%d dist=%d peak=%d heavy=%d "
            "attack=%d move=%d busy=%d aim=%d,%d",
            action.engaged ? "engage" : "idle", hostiles, covered, dist, peak,
            heavy ? 1 : 0, action.attack ? 1 : 0, action.move ? 1 : 0,
            busy ? 1 : 0, action.aim_x, action.aim_y);
    };
    const auto hold_cast = [&](int hostiles) {
        const bool busy = attack_busy(skills, now);
        if (busy) {
            action.engaged = true;
            action.note = "righteous fire";
            append_casting(action, skills);
        }
        trace(busy, hostiles, 0, -1, 0, false);
        return action;
    };

    // A wall we cannot close on. The coverage walk routes around it.
    if (now < rf_yield_until_) {
        return hold_cast(0);
    }

    const int engage_sq = kRfEngageCells * kRfEngageCells;
    const int aura = clamp_rf_aura(cfg.aura_cells);
    const int aura_sq = aura * aura;
    std::vector<RfMob> mobs;
    mobs.reserve(activity.map_hostiles.size());
    std::int32_t peak_life = 0;
    for (const auto& hostile : activity.map_hostiles) {
        const int d = dist_sq(px, py, hostile.grid_x, hostile.grid_y);
        if (d > engage_sq) {
            continue;
        }
        if (hostile.life_max > peak_life) {
            peak_life = hostile.life_max;
        }
        mobs.push_back(RfMob{hostile.grid_x, hostile.grid_y, hostile.life_max});
    }
    const int hostiles = static_cast<int>(mobs.size());
    const RfStand stand =
        pick_rf_stand(rf_open, activity.walk.get(), px, py, mobs.data(),
                      hostiles, aura);
    if (!stand.found) {
        rf_goal_dist_ = kRfGoalFresh;
        return hold_cast(hostiles);
    }

    const int stand_sq = dist_sq(px, py, stand.x, stand.y);
    const int stand_cells = dist_cells(stand_sq);
    bool on_spot = stand_sq <= kRfOnTopCells * kRfOnTopCells;
    // Hull stopped us inside the burn. Leave the stuck timer expired so we
    // do not click into the monster every tick.
    bool hull_hold = false;
    if (!on_spot) {
        const bool fresh = rf_goal_dist_ == kRfGoalFresh;
        const bool same =
            !fresh && dist_sq(stand.x, stand.y, rf_goal_x_, rf_goal_y_) <=
                          kRfSameGoal * kRfSameGoal;
        const bool closer =
            !fresh && stand_cells + kRfStuckProgress < rf_goal_dist_;
        if (fresh || !same || closer) {
            rf_goal_x_ = stand.x;
            rf_goal_y_ = stand.y;
            rf_goal_dist_ = stand_cells;
            rf_goal_at_ = now;
        } else if (now - rf_goal_at_ >= kRfStuck) {
            // Hull collision stops us short of the cell. Stay if the burn
            // already reaches the monster; otherwise let explore path around.
            const bool burning =
                dist_sq(px, py, stand.anchor_x, stand.anchor_y) <= aura_sq;
            if (burning) {
                on_spot = true;
                hull_hold = true;
            } else {
                rf_yield_until_ = now + kRfYield;
                rf_goal_dist_ = kRfGoalFresh;
                action.note = "righteous fire · blocked";
                trace(false, hostiles, stand.covered, stand_cells, peak_life,
                      stand.life >= kHeavyLife);
                return action;
            }
        }
    }
    if (on_spot && !hull_hold) {
        rf_goal_x_ = stand.x;
        rf_goal_y_ = stand.y;
        rf_goal_dist_ = stand_cells;
        rf_goal_at_ = now;
    }

    const RfMob* heavy = nullptr;
    for (const RfMob& mob : mobs) {
        if (mob.life < kHeavyLife) {
            continue;
        }
        if (dist_sq(px, py, mob.x, mob.y) > aura_sq) {
            continue;
        }
        if (heavy == nullptr || mob.life > heavy->life) {
            heavy = &mob;
        }
    }

    const bool have_heavy = stand.life >= kHeavyLife;
    action.engaged = true;
    action.note = have_heavy ? "righteous fire · heavy" : "righteous fire · pack";
    append_pool(action.note, stand.life);
    {
        char buf[24];
        std::snprintf(buf, sizeof(buf), " · %d", stand.covered);
        action.note += buf;
    }
    action.aim_x = stand.anchor_x;
    action.aim_y = stand.anchor_y;

    if (attack_busy(skills, now)) {
        append_casting(action, skills);
        trace(true, hostiles, stand.covered, stand_cells, peak_life, have_heavy);
        return action;
    }

    if (on_spot && heavy != nullptr) {
        const auto* attack = find_attack(skills, cfg.heavy_skill_id);
        const bool attack_ready =
            attack != nullptr && attack->flags != 0 && attack->usable &&
            !attack->on_cooldown && now >= next_attack_;
        if (attack == nullptr) {
            action.note += " · no skill";
        } else if (attack->flags == 0) {
            action.note += " · unbound";
        }
        if (attack_ready) {
            action.attack = true;
            action.skill_key = attack->flags;
            action.aim_x = heavy->x;
            action.aim_y = heavy->y;
            next_attack_ = now + kAttackInterval;
            waiting_attack_ = true;
            saw_attack_ = false;
            ignore_live_ = false;
            attack_issued_ = now;
            action.note += " · attack";
            trace(false, hostiles, stand.covered, stand_cells, peak_life,
                  true);
            return action;
        }
    }

    if (!on_spot) {
        action.move_key = find_move_key(skills);
        if (action.move_key == 0) {
            action.engaged = false;
            action.note = "righteous fire · no Move skill";
            trace(false, hostiles, stand.covered, stand_cells, peak_life,
                  have_heavy);
            return action;
        }
        action.has_move = true;
        action.move_x = stand.x;
        action.move_y = stand.y;
        action.note += " · close";
        if (now >= next_move_) {
            action.move = true;
            next_move_ = now + kMoveInterval;
        }
    }
    trace(false, hostiles, stand.covered, stand_cells, peak_life, have_heavy);
    return action;
}

}  // namespace poe::sim
