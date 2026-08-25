#include "poe/flask_auto.hpp"

#include <algorithm>

namespace poe {
namespace {

constexpr auto kRecastCooldown = std::chrono::milliseconds(250);

bool can_use(const FlaskSlotSnapshot& slot) {
    if (!slot.occupied || slot.tincture) {
        return false;
    }
    if (slot.per_use > 0) {
        return slot.current >= slot.per_use;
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
                                          std::chrono::steady_clock::time_point now, bool in_combat) {
    std::vector<int> fire;
    for (std::size_t i = 0; i < flasks.slots.size(); ++i) {
        const auto& slot = flasks.slots[i];
        Watch& w = watch_[i];
        if (i >= cfg.slot.size() || cfg.slot[i] == FlaskAutoMode::Off) {
            w = {};
            continue;
        }
        if (slot.item != w.item || slot.entity_id != w.entity_id) {
            w = {};
            w.item = slot.item;
            w.entity_id = slot.entity_id;
        }
        if (cfg.slot[i] != FlaskAutoMode::RecastExpired) {
            continue;
        }

        const bool cooling = now - w.last_fire < kRecastCooldown;
        const bool gated = i < cfg.require_activity.size() && cfg.require_activity[i] && !in_combat;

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
            w.seen_effect = false;
            w.armed = false;
            w.dropped = false;
            w.fired = false;
            continue;
        }
        if (!w.seen_effect || !can_use(slot)) {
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
