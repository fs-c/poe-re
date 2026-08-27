#include "sim/skill_auto.hpp"

#include "game/offsets.hpp"

#include <algorithm>

namespace poe {
namespace {

constexpr auto kRecastCooldown = std::chrono::milliseconds(250);
constexpr auto kKeepUpConfirm = std::chrono::milliseconds(750);

bool can_use(const SkillSnapshot& skill) {
    if (skill.address == 0 || skill.control == 0) {
        return false;
    }
    if (!skill.usable) {
        return false;
    }
    if (skill.on_cooldown || skill.cooldown_remaining > 0.05f) {
        return false;
    }
    if (skill.id == off::kSkillIdMove) {
        return false;
    }
    return true;
}

std::chrono::milliseconds delay_after_drop(float delay_s) {
    if (delay_s <= 0.0f) {
        return std::chrono::milliseconds{0};
    }
    return std::chrono::milliseconds{static_cast<int>(delay_s * 1000.0f + 0.5f)};
}

// Toggle auras stay on until cancelled; recasting while up turns them off.
bool is_toggle_aura(const SkillSnapshot& skill) {
    return skill.aura && !skill.warcry;
}

bool keep_up_active(const SkillSnapshot& skill, bool seen_charges) {
    if (is_toggle_aura(skill)) {
        return skill.aura_active || skill.in_use;
    }
    if (skill.warcry && seen_charges) {
        return skill.effect_active && skill.effect_charges > 0;
    }
    return skill.effect_active || skill.aura_active;
}

}  // namespace

void SkillAutomator::reset() {
    watch_.clear();
}

float SkillAutomator::sample_delay(float sigma_s) {
    if (!(sigma_s > 0.0005f)) {
        return 0.0f;
    }
    std::normal_distribution<float> dist(0.0f, sigma_s);
    const float cap = 3.0f * sigma_s;
    return std::clamp(dist(rng_), -cap, cap);
}

std::vector<SkillUseIntent> SkillAutomator::evaluate(
    const SkillAutoConfig& cfg, const SkillsSnapshot& skills,
    std::chrono::steady_clock::time_point now, bool near_hostiles,
    bool require_activity, float jitter_sigma_s) {
    std::vector<SkillUseIntent> fire;
    std::unordered_map<std::string, bool> seen;
    seen.reserve(skills.skills.size());

    for (const auto& skill : skills.skills) {
        if (skill.id_name.empty() || skill.id == off::kSkillIdMove) {
            continue;
        }
        seen[skill.id_name] = true;
        const auto rule = cfg.rule_for(skill.id_name);
        Watch& w = watch_[skill.id_name];
        if (skill.address != w.skill) {
            w = {};
            w.skill = skill.address;
        }

        if (rule.mode == SkillAutoMode::Off) {
            w = {};
            w.skill = skill.address;
            continue;
        }

        const bool cooling = now - w.last_fire < kRecastCooldown;
        const bool gated = require_activity && !near_hostiles;

        if (rule.mode == SkillAutoMode::OnInterval) {
            if (!can_use(skill) || cooling || gated) {
                continue;
            }
            const auto wait =
                std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                    std::chrono::duration<float>(rule.interval_s));
            if (w.last_fire != std::chrono::steady_clock::time_point{} &&
                now - w.last_fire < wait) {
                continue;
            }
            w.last_fire = now;
            w.fired = true;
            fire.push_back(
                SkillUseIntent{skill.address, skill.control, skill.action_index});
            continue;
        }

        // KeepUp.
        if (skill.effect_charges > 0) {
            w.seen_charges = true;
        }
        const bool active = keep_up_active(skill, w.seen_charges);

        if (is_toggle_aura(skill)) {
            if (active) {
                w.fired = false;
                w.seen_effect = true;
                continue;
            }
            if (w.fired && now - w.last_fire < kKeepUpConfirm) {
                continue;
            }
            w.fired = false;
            if (!can_use(skill) || cooling) {
                continue;
            }
            w.last_fire = now;
            w.fired = true;
            fire.push_back(
                SkillUseIntent{skill.address, skill.control, skill.action_index});
            continue;
        }

        if (active) {
            if (w.buff != 0 && skill.effect_buff != 0 &&
                skill.effect_buff != w.buff) {
                w.fired = false;
                w.armed = false;
                w.dropped = false;
            } else if (w.fired &&
                       skill.effect_remaining > w.last_remaining + 0.25f) {
                w.fired = false;
                w.armed = false;
                w.dropped = false;
            }
            w.buff = skill.effect_buff;
            w.seen_effect = true;
            w.last_remaining = skill.effect_remaining;
            if (w.fired) {
                continue;
            }
            if (!w.armed) {
                w.delay_s = sample_delay(jitter_sigma_s);
                w.armed = true;
            }
            if (w.delay_s < 0.0f && skill.effect_remaining <= -w.delay_s &&
                can_use(skill) && !cooling && !gated) {
                w.last_fire = now;
                w.fired = true;
                fire.push_back(SkillUseIntent{skill.address, skill.control,
                                              skill.action_index});
            }
            continue;
        }

        w.last_remaining = 0.0f;
        w.buff = 0;
        if (w.fired) {
            if (now - w.last_fire < kKeepUpConfirm) {
                continue;
            }
            w.seen_effect = false;
            w.armed = false;
            w.dropped = false;
            w.fired = false;
            continue;
        }
        if (!can_use(skill)) {
            continue;
        }
        if (!w.seen_effect) {
            if (cooling || gated) {
                continue;
            }
            w.last_fire = now;
            w.fired = true;
            fire.push_back(
                SkillUseIntent{skill.address, skill.control, skill.action_index});
            continue;
        }
        if (!w.dropped) {
            w.dropped = true;
            w.dropped_at = now;
        }
        if (now < w.dropped_at + delay_after_drop(w.delay_s) || cooling ||
            gated) {
            continue;
        }
        w.last_fire = now;
        w.fired = true;
        w.seen_effect = false;
        fire.push_back(
            SkillUseIntent{skill.address, skill.control, skill.action_index});
    }

    for (auto it = watch_.begin(); it != watch_.end();) {
        if (seen.find(it->first) == seen.end()) {
            it = watch_.erase(it);
        } else {
            ++it;
        }
    }
    return fire;
}

}  // namespace poe
