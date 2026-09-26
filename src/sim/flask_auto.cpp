#include "sim/flask_auto.hpp"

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

bool keep_up_mode(const FlaskAutoConfig& cfg, std::size_t i) {
    if (i >= cfg.slot.size()) {
        return false;
    }
    return flask_auto_sanitize(static_cast<int>(cfg.slot[i])) == FlaskAutoMode::KeepUp;
}

bool same_keep_up_copy(const FlaskSlotSnapshot& a, const FlaskSlotSnapshot& b) {
    return flask_equiv(a, b) != FlaskEquiv::None;
}

std::size_t keep_up_group(const FlaskAutoConfig& cfg, const FlaskBarSnapshot& flasks, std::size_t i,
                          std::array<std::size_t, 5>& out) {
    std::size_t n = 0;
    const auto& slot = flasks.slots[i];
    for (std::size_t j = 0; j < flasks.slots.size(); ++j) {
        const auto& other = flasks.slots[j];
        if (!keep_up_mode(cfg, j) || other.tincture) {
            continue;
        }
        if (j != i && !same_keep_up_copy(slot, other)) {
            continue;
        }
        out[n++] = j;
    }
    return n;
}

} // namespace

void FlaskAutomator::reset() {
    watch_ = {};
    low_pool_at_ = {};
}

float FlaskAutomator::sample_delay(float sigma_s) {
    if (!(sigma_s > 0.0005f)) {
        return 0.0f;
    }
    std::normal_distribution<float> dist(0.0f, sigma_s);
    const float cap = 3.0f * sigma_s;
    return std::clamp(dist(rng_), -cap, cap);
}

bool FlaskAutomator::keep_up_tick(Watch& w, bool effect_active, float remaining, std::uintptr_t buff,
                                  bool usable, bool gated, float jitter_sigma_s,
                                  std::chrono::steady_clock::time_point now) {
    const bool cooling = now - w.last_fire < kRecastCooldown;

    if (effect_active) {
        if (w.buff != 0 && buff != 0 && buff != w.buff) {
            w.fired = false;
            w.armed = false;
            w.dropped = false;
        } else if (w.fired && remaining > w.last_remaining + 0.25f) {
            w.fired = false;
            w.armed = false;
            w.dropped = false;
        }
        w.buff = buff;
        w.seen_effect = true;
        w.last_remaining = remaining;
        if (w.fired) {
            return false;
        }
        if (!w.armed) {
            w.delay_s = sample_delay(jitter_sigma_s);
            w.armed = true;
        }
        if (w.delay_s < 0.0f && remaining <= -w.delay_s && usable && !cooling && !gated) {
            w.last_fire = now;
            w.fired = true;
            return true;
        }
        return false;
    }

    w.last_remaining = 0.0f;
    w.buff = 0;
    if (w.fired) {
        if (now - w.last_fire < kKeepUpConfirm) {
            return false;
        }
        w.seen_effect = false;
        w.armed = false;
        w.dropped = false;
        w.fired = false;
        return false;
    }
    if (!w.seen_effect) {
        if (!usable || cooling || gated) {
            return false;
        }
        w.last_fire = now;
        w.fired = true;
        return true;
    }
    if (!w.dropped) {
        w.dropped = true;
        w.dropped_at = now;
    }
    if (!usable || now < w.dropped_at + delay_after_drop(w.delay_s) || cooling || gated) {
        return false;
    }
    w.last_fire = now;
    w.fired = true;
    w.seen_effect = false;
    return true;
}

std::vector<int> FlaskAutomator::evaluate(const FlaskAutoConfig& cfg, const FlaskBarSnapshot& flasks,
                                          std::chrono::steady_clock::time_point now, bool near_hostiles,
                                          const LifeSnapshot* life) {
    std::vector<int> fire;
    const bool gated = cfg.require_activity && !near_hostiles;

    for (std::size_t i = 0; i < flasks.slots.size(); ++i) {
        const auto& slot = flasks.slots[i];
        Watch& w = watch_[i];
        if (i >= cfg.slot.size()) {
            w = {};
            continue;
        }
        if (slot.item != w.item || slot.entity_id != w.entity_id) {
            w = {};
            w.item = slot.item;
            w.entity_id = slot.entity_id;
        }

        const auto mode = flask_auto_sanitize(static_cast<int>(cfg.slot[i]));
        if (mode == FlaskAutoMode::Off) {
            w = {};
            low_pool_at_[i] = {};
            continue;
        }

        if (mode == FlaskAutoMode::OnLowLife || mode == FlaskAutoMode::OnLowMana) {
            if (life == nullptr || !can_use(slot) || slot.effect_active) {
                continue;
            }
            const VitalPool& pool = mode == FlaskAutoMode::OnLowLife ? life->life : life->mana;
            const std::int32_t cap = pool.unreserved_max();
            if (cap <= 0) {
                continue;
            }
            float threshold = kFlaskAutoThresholdDefault;
            if (i < cfg.threshold.size()) {
                threshold = std::clamp(cfg.threshold[i], kFlaskAutoThresholdMin, kFlaskAutoThresholdMax);
            }
            if (pool.unreserved_ratio() > threshold) {
                continue;
            }
            float retrigger = kFlaskAutoRetriggerDefault;
            if (i < cfg.retrigger_s.size()) {
                retrigger = std::clamp(cfg.retrigger_s[i], kFlaskAutoRetriggerMin,
                                       kFlaskAutoRetriggerMax);
            }
            const auto wait =
                std::chrono::duration_cast<std::chrono::steady_clock::duration>(
                    std::chrono::duration<float>(retrigger));
            auto& fired_at = low_pool_at_[i];
            if (fired_at != std::chrono::steady_clock::time_point{} &&
                now - fired_at < wait) {
                continue;
            }
            fired_at = now;
            fire.push_back(static_cast<int>(i));
            continue;
        }

        if (slot.tincture) {
            const bool cooling = now - w.last_fire < kRecastCooldown;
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

        bool effect_active = false;
        float remaining = 0.0f;
        std::uintptr_t buff = 0;
        int candidate = -1;
        int fallback = -1;
        std::array<std::size_t, 5> group{};
        const std::size_t n = keep_up_group(cfg, flasks, i, group);
        for (std::size_t k = 0; k < n; ++k) {
            const auto j = group[k];
            const auto& other = flasks.slots[j];
            if (other.effect_active && (!effect_active || other.effect_remaining >= remaining)) {
                effect_active = true;
                remaining = other.effect_remaining;
                buff = other.effect_buff;
            }
            if (watch_[j].last_fire > w.last_fire) {
                w.last_fire = watch_[j].last_fire;
                w.fired = watch_[j].fired;
            }
            if (watch_[j].seen_effect) {
                w.seen_effect = true;
            }
            if (!can_use(other)) {
                continue;
            }
            if (fallback < 0) {
                fallback = static_cast<int>(j);
            }
            if (other.effect_active && candidate < 0) {
                candidate = static_cast<int>(j);
            }
        }
        if (candidate < 0) {
            candidate = fallback;
        }

        const bool usable = candidate == static_cast<int>(i);
        if (keep_up_tick(w, effect_active, remaining, buff, usable, gated, cfg.jitter_sigma_s, now) &&
            usable) {
            fire.push_back(static_cast<int>(i));
        }
        for (std::size_t k = 0; k < n; ++k) {
            Watch& dst = watch_[group[k]];
            if (w.last_fire > dst.last_fire) {
                dst.last_fire = w.last_fire;
                dst.fired = w.fired;
            }
            if (w.seen_effect) {
                dst.seen_effect = true;
            }
        }
    }
    return fire;
}

} // namespace poe
