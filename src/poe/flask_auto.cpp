#include "poe/flask_auto.hpp"

#include <algorithm>

namespace poe {
namespace {

constexpr auto kRecastCooldown = std::chrono::milliseconds(250);
constexpr auto kKeepUpConfirm = std::chrono::milliseconds(750);

bool can_use(const FlaskSlotSnapshot& slot) {
    if (!slot.occupied) {
        return false;
    }
    if (slot.per_use > 0) {
        return slot.current >= slot.per_use;
    }
    if (slot.tincture) {
        return true;
    }
    return slot.current > 0;
}

std::chrono::milliseconds delay_after_drop(float delay_s) {
    if (delay_s <= 0.0f) {
        return std::chrono::milliseconds{0};
    }
    return std::chrono::milliseconds{static_cast<int>(delay_s * 1000.0f + 0.5f)};
}

} // namespace

void FlaskAutomator::reset() {
    watch_ = {};
}

float FlaskAutomator::sample_delay(float sigma_s) {
    if (!(sigma_s > 0.0005f)) {
        return 0.0f;
    }
    std::normal_distribution<float> dist(0.0f, sigma_s);
    const float cap = 3.0f * sigma_s;
    return std::clamp(dist(rng_), -cap, cap);
}

std::vector<int> FlaskAutomator::evaluate(const FlaskAutoConfig& cfg, const FlaskBarSnapshot& flasks,
                                          std::chrono::steady_clock::time_point now, bool near_hostiles,
                                          const LifeSnapshot* life) {
    std::vector<int> fire;
    for (std::size_t i = 0; i < flasks.slots.size(); ++i) {
        const auto& slot = flasks.slots[i];
        Watch& w = watch_[i];
        if (i >= cfg.slot.size()) {
            w = {};
            continue;
        }
        const auto mode = flask_auto_sanitize(static_cast<int>(cfg.slot[i]));
        if (mode == FlaskAutoMode::Off) {
            w = {};
            continue;
        }
        if (slot.item != w.item || slot.entity_id != w.entity_id) {
            w = {};
            w.item = slot.item;
            w.entity_id = slot.entity_id;
        }

        const bool cooling = now - w.last_fire < kRecastCooldown;
        const bool gated = cfg.require_activity && !near_hostiles;

        if (mode == FlaskAutoMode::OnLowLife || mode == FlaskAutoMode::OnLowMana) {
            if (life == nullptr || cooling || !can_use(slot)) {
                continue;
            }
            const VitalPool& pool =
                mode == FlaskAutoMode::OnLowLife ? life->life : life->mana;
            const std::int32_t cap = pool.unreserved_max();
            if (cap <= 0) {
                continue;
            }
            float threshold = kFlaskAutoThresholdDefault;
            if (i < cfg.threshold.size()) {
                threshold = std::clamp(cfg.threshold[i], kFlaskAutoThresholdMin,
                                       kFlaskAutoThresholdMax);
            }
            if (pool.unreserved_ratio() > threshold) {
                continue;
            }
            w.last_fire = now;
            w.fired = true;
            fire.push_back(static_cast<int>(i));
            continue;
        }

        // KeepUp. Tinctures toggle off if used while the buff is up.
        if (slot.tincture) {
            if (slot.effect_active) {
                w.fired = false;
                w.seen_effect = true;
                continue;
            }
            if (w.fired && now - w.last_fire < kKeepUpConfirm) {
                continue;
            }
            w.fired = false;
            if (!can_use(slot) || cooling || gated) {
                continue;
            }
            w.last_fire = now;
            w.fired = true;
            fire.push_back(static_cast<int>(i));
            continue;
        }

        if (slot.effect_active) {
            if (w.buff != 0 && slot.effect_buff != 0 && slot.effect_buff != w.buff) {
                w.fired = false;
                w.armed = false;
                w.dropped = false;
            } else if (w.fired && slot.effect_remaining > w.last_remaining + 0.25f) {
                w.fired = false;
                w.armed = false;
                w.dropped = false;
            }
            w.buff = slot.effect_buff;
            w.seen_effect = true;
            w.last_remaining = slot.effect_remaining;
            if (w.fired) {
                continue;
            }
            if (!w.armed) {
                w.delay_s = sample_delay(cfg.jitter_sigma_s);
                w.armed = true;
            }
            if (w.delay_s < 0.0f && slot.effect_remaining <= -w.delay_s && can_use(slot) && !cooling &&
                !gated) {
                w.last_fire = now;
                w.fired = true;
                fire.push_back(static_cast<int>(i));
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
        if (!can_use(slot)) {
            continue;
        }
        if (!w.seen_effect) {
            if (cooling || gated) {
                continue;
            }
            w.last_fire = now;
            w.fired = true;
            fire.push_back(static_cast<int>(i));
            continue;
        }
        if (!w.dropped) {
            w.dropped = true;
            w.dropped_at = now;
        }
        if (now < w.dropped_at + delay_after_drop(w.delay_s) || cooling || gated) {
            continue;
        }
        w.last_fire = now;
        w.fired = true;
        w.seen_effect = false;
        fire.push_back(static_cast<int>(i));
    }
    return fire;
}

} // namespace poe
