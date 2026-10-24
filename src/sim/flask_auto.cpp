#include "sim/flask_auto.hpp"

#include "game/log.hpp"

#include <algorithm>
#include <chrono>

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

bool keep_up_mode(const FlaskAutoConfig& cfg, const FlaskSlotSnapshot& slot) {
    return cfg.rule_for_slot(slot).mode == FlaskAutoMode::KeepUp;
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
        if (!keep_up_mode(cfg, other) || other.tincture) {
            continue;
        }
        if (j != i && !same_keep_up_copy(slot, other)) {
            continue;
        }
        out[n++] = j;
    }
    return n;
}

void apply_default(FlaskAutoRule& rule, const FlaskSlotSnapshot& slot) {
    rule = {};
    rule.mode = flask_auto_default(slot);
}

} // namespace

bool FlaskAutomator::follow(FlaskAutoConfig& cfg, const FlaskBarSnapshot& bar) {
    std::array<std::int32_t, 5> now_id{};
    std::array<std::string, 5> now_base{};
    std::array<bool, 5> occupied{};
    for (const auto& slot : bar.slots) {
        if (slot.index < 0 || slot.index >= static_cast<int>(occupied.size())) {
            continue;
        }
        const auto i = static_cast<std::size_t>(slot.index);
        if (!slot.occupied) {
            continue;
        }
        const auto base = flask_item_base(slot);
        // Name missing means the slot is not ready. Id 0 is a real value:
        // Diamond Flask's game object keeps id 0, and bailing here dropped
        // the whole bar with no log.
        if (base.empty()) {
            static auto next_log = std::chrono::steady_clock::time_point{};
            const auto now = std::chrono::steady_clock::now();
            if (now >= next_log) {
                next_log = now + std::chrono::seconds(2);
                dbg("flask slot %d unreadable id %d", slot.index + 1,
                    slot.entity_id);
            }
            return false;
        }
        occupied[i] = true;
        now_id[i] = slot.entity_id;
        now_base[i] = base;
    }

    if (!seen_) {
        bool changed = false;
        for (std::size_t i = 0; i < occupied.size(); ++i) {
            if (!occupied[i] || cfg.known[i]) {
                continue;
            }
            apply_default(cfg.slot[i], bar.slots[i]);
            cfg.known[i] = true;
            changed = true;
            dbg("flask default slot %d base '%s' mode %d", static_cast<int>(i),
                now_base[i].c_str(), static_cast<int>(cfg.slot[i].mode));
        }
        track_id_ = now_id;
        track_base_ = std::move(now_base);
        seen_ = true;
        return changed;
    }

    auto next = cfg.slot;
    auto next_known = cfg.known;
    bool changed = false;
    for (std::size_t i = 0; i < occupied.size(); ++i) {
        if (!occupied[i]) {
            continue;
        }
        // Id 0 is shared by every unidentified flask, so it is not an identity.
        // A still-zero id only means "same item" when the base did not change.
        if (now_id[i] != 0 && now_id[i] == track_id_[i]) {
            continue;
        }
        if (now_id[i] == 0 && track_id_[i] == 0 &&
            now_base[i] == track_base_[i]) {
            continue;
        }
        int src = -1;
        for (std::size_t j = 0; j < track_id_.size(); ++j) {
            if (track_id_[j] != 0 && track_id_[j] == now_id[i]) {
                src = static_cast<int>(j);
                break;
            }
        }
        if (src >= 0) {
            next[i] = cfg.slot[static_cast<std::size_t>(src)];
            next_known[i] = cfg.known[static_cast<std::size_t>(src)];
            dbg("flask move %d -> %d mode %d", src, static_cast<int>(i),
                static_cast<int>(next[i].mode));
        } else if (now_base[i] != track_base_[i]) {
            apply_default(next[i], bar.slots[i]);
            next_known[i] = true;
            dbg("flask default slot %d base '%s' mode %d", static_cast<int>(i),
                now_base[i].c_str(), static_cast<int>(next[i].mode));
        } else {
            dbg("flask same base slot %d id %d -> %d", static_cast<int>(i), track_id_[i],
                now_id[i]);
            continue;
        }
        changed = true;
    }
    cfg.slot = next;
    cfg.known = next_known;
    track_id_ = now_id;
    track_base_ = std::move(now_base);
    return changed;
}

void FlaskAutomator::reset() {
    watch_ = {};
    low_pool_at_ = {};
    seen_ = false;
    track_id_ = {};
    track_base_ = {};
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

    for (std::size_t i = 0; i < flasks.slots.size(); ++i) {
        const auto& slot = flasks.slots[i];
        Watch& w = watch_[i];
        if (slot.item != w.item || slot.entity_id != w.entity_id) {
            w = {};
            w.item = slot.item;
            w.entity_id = slot.entity_id;
        }

        const auto rule = cfg.rule_for_slot(slot);
        const auto mode = rule.mode;
        const bool gated = rule.near_enemies && !near_hostiles;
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
            const float threshold = rule.threshold;
            if (pool.unreserved_ratio() > threshold) {
                continue;
            }
            const float retrigger = rule.retrigger_s;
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
