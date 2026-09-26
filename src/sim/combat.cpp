#include "sim/combat.hpp"

#include "game/log.hpp"
#include "game/offsets.hpp"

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

struct Threat {
    std::int32_t x = 0;
    std::int32_t y = 0;
    int dist_sq = 0;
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
    switch (cfg.tactic) {
    case Tactic::KeepRange:
        return keep_range(cfg, activity, skills, now);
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

}  // namespace poe::sim
