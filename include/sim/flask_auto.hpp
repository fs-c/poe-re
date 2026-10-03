#pragma once

#include "game/flask.hpp"
#include "game/life.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <functional>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace poe {

// Per-slot flask policy. Add new modes at the end — saved ints must stay stable.
// KeepUp is 2: 1 was "recast when expired" and is still accepted as KeepUp.
enum class FlaskAutoMode : int {
    Off = 0,
    KeepUp = 2,
    OnLowLife = 3,
    OnLowMana = 4,
};

inline constexpr const char* kFlaskAutoModeCombo =
    "Off\0Keep up\0On low life\0On low mana\0";

inline constexpr float kFlaskAutoThresholdMin = 0.05f;
inline constexpr float kFlaskAutoThresholdMax = 0.95f;
inline constexpr float kFlaskAutoThresholdDefault = 0.50f;
inline constexpr float kFlaskAutoRetriggerMin = 0.25f;
inline constexpr float kFlaskAutoRetriggerMax = 8.00f;
inline constexpr float kFlaskAutoRetriggerDefault = 1.00f;

[[nodiscard]] inline FlaskAutoMode flask_auto_sanitize(int v) {
    // Saved int 1 was a removed mode; treat as KeepUp so old inis stay on.
    if (v == 1 || v == static_cast<int>(FlaskAutoMode::KeepUp)) {
        return FlaskAutoMode::KeepUp;
    }
    if (v == static_cast<int>(FlaskAutoMode::OnLowLife)) {
        return FlaskAutoMode::OnLowLife;
    }
    if (v == static_cast<int>(FlaskAutoMode::OnLowMana)) {
        return FlaskAutoMode::OnLowMana;
    }
    return FlaskAutoMode::Off;
}

[[nodiscard]] inline int flask_auto_combo_index(FlaskAutoMode m) {
    switch (m) {
        case FlaskAutoMode::KeepUp:
            return 1;
        case FlaskAutoMode::OnLowLife:
            return 2;
        case FlaskAutoMode::OnLowMana:
            return 3;
        default:
            return 0;
    }
}

[[nodiscard]] inline FlaskAutoMode flask_auto_from_combo(int index) {
    switch (index) {
        case 1:
            return FlaskAutoMode::KeepUp;
        case 2:
            return FlaskAutoMode::OnLowLife;
        case 3:
            return FlaskAutoMode::OnLowMana;
        default:
            return FlaskAutoMode::Off;
    }
}

[[nodiscard]] inline bool flask_auto_uses_threshold(FlaskAutoMode m) {
    return m == FlaskAutoMode::OnLowLife || m == FlaskAutoMode::OnLowMana;
}

// Keep-up waits for nearby attackable hostiles when the flask asks for it.
[[nodiscard]] inline bool flask_auto_uses_enemies(FlaskAutoMode m) {
    return m == FlaskAutoMode::KeepUp;
}

// Stable identity, like a skill's ActiveSkills id. Affixed HUD names are not
// used: two copies of one base share a rule and follow the flask across slots.
[[nodiscard]] inline std::string flask_auto_key(const FlaskSlotSnapshot& slot) {
    if (!slot.base_name.empty()) {
        return slot.base_name;
    }
    return slot.name;
}

struct FlaskIdHash {
    using is_transparent = void;

    std::size_t operator()(std::string_view text) const noexcept {
        return std::hash<std::string_view>{}(text);
    }
};

struct FlaskAutoRule {
    FlaskAutoMode mode = FlaskAutoMode::Off;
    float threshold = kFlaskAutoThresholdDefault;
    // Min seconds between OnLowLife / OnLowMana uses.
    float retrigger_s = kFlaskAutoRetriggerDefault;
    // Keep-up only. Low life/mana ignore this.
    bool near_enemies = true;
};

struct FlaskAutoConfig {
    // Keyed by flask base name. Missing keys are Off.
    std::unordered_map<std::string, FlaskAutoRule, FlaskIdHash, std::equal_to<>>
        rules;
    // Stddev of N(0, σ) seconds around the expire instant. Negative draws
    // recast early (while remaining ≤ |δ|); positive draws wait after the drop.
    float jitter_sigma_s = 0.08f;

    // Slot-indexed ini from before rules were keyed by flask. Applied once,
    // when each occupied flask has a readable name.
    bool legacy_pending = false;
    bool legacy_near_enemies = true;
    std::array<FlaskAutoMode, 5> legacy_slot{};
    std::array<float, 5> legacy_threshold{
        kFlaskAutoThresholdDefault, kFlaskAutoThresholdDefault, kFlaskAutoThresholdDefault,
        kFlaskAutoThresholdDefault, kFlaskAutoThresholdDefault};
    std::array<float, 5> legacy_retrigger{
        kFlaskAutoRetriggerDefault, kFlaskAutoRetriggerDefault, kFlaskAutoRetriggerDefault,
        kFlaskAutoRetriggerDefault, kFlaskAutoRetriggerDefault};

    [[nodiscard]] FlaskAutoRule rule_for(std::string_view key) const {
        if (key.empty()) {
            return {};
        }
        const auto it = rules.find(key);
        if (it == rules.end()) {
            return {};
        }
        FlaskAutoRule r = it->second;
        r.mode = flask_auto_sanitize(static_cast<int>(r.mode));
        r.threshold = std::clamp(r.threshold, kFlaskAutoThresholdMin, kFlaskAutoThresholdMax);
        r.retrigger_s = std::clamp(r.retrigger_s, kFlaskAutoRetriggerMin, kFlaskAutoRetriggerMax);
        return r;
    }

    void set_mode(std::string key, FlaskAutoMode mode) {
        if (key.empty()) {
            return;
        }
        mode = flask_auto_sanitize(static_cast<int>(mode));
        if (mode == FlaskAutoMode::Off) {
            auto it = rules.find(key);
            if (it == rules.end()) {
                return;
            }
            if (it->second.threshold == kFlaskAutoThresholdDefault &&
                it->second.retrigger_s == kFlaskAutoRetriggerDefault &&
                it->second.near_enemies) {
                rules.erase(it);
                return;
            }
            it->second.mode = FlaskAutoMode::Off;
            return;
        }
        rules[std::move(key)].mode = mode;
    }

    void set_threshold(std::string key, float threshold) {
        if (key.empty()) {
            return;
        }
        auto& r = rules[std::move(key)];
        r.threshold = std::clamp(threshold, kFlaskAutoThresholdMin, kFlaskAutoThresholdMax);
        r.mode = flask_auto_sanitize(static_cast<int>(r.mode));
    }

    void set_retrigger(std::string key, float retrigger_s) {
        if (key.empty()) {
            return;
        }
        auto& r = rules[std::move(key)];
        r.retrigger_s = std::clamp(retrigger_s, kFlaskAutoRetriggerMin, kFlaskAutoRetriggerMax);
        r.mode = flask_auto_sanitize(static_cast<int>(r.mode));
    }

    void set_near_enemies(std::string key, bool only_near) {
        if (key.empty()) {
            return;
        }
        auto& r = rules[std::move(key)];
        r.near_enemies = only_near;
        r.mode = flask_auto_sanitize(static_cast<int>(r.mode));
    }

    // Copies legacy slot lines onto the flask now in that slot. A flask that
    // already has a rule is left alone, unless that rule is Off and the slot
    // line is not. Returns true when the config should be saved.
    bool adopt_legacy(const FlaskBarSnapshot& bar);
};

class FlaskAutomator {
public:
    void reset();

    // Slots that should be used now.
    // KeepUp (flask): recast around expiry with jitter; also pops if the effect
    // has never been seen. Equivalent bases (two Quicksilvers, affixes ignored)
    // share that up-state and recast from one slot, falling back when that slot
    // can't pay per-use.
    // Tinctures only fire while the effect is down.
    // OnLowLife / OnLowMana: while the unreserved pool is at or below the slot
    // threshold. Does not recast while that flask's effect is still up.
    // `retrigger_s` is the minimum gap between uses.
    // Keep-up is gated by that flask's `near_enemies` while hostiles are absent.
    // Low life/mana ignore it.
    [[nodiscard]] std::vector<int> evaluate(const FlaskAutoConfig& cfg, const FlaskBarSnapshot& flasks,
                                            std::chrono::steady_clock::time_point now, bool near_hostiles,
                                            const LifeSnapshot* life);

private:
    struct Watch {
        std::uintptr_t item = 0;
        std::int32_t entity_id = 0;
        std::uintptr_t buff = 0;     // Buff instance this watch tracks
        bool seen_effect = false;
        bool armed = false;          // delay sampled for this buff instance
        bool fired = false;          // already recast this instance
        bool dropped = false;        // buff has fallen this instance
        float delay_s = 0.0f;        // signed offset from expire
        float last_remaining = 0.0f;
        std::chrono::steady_clock::time_point dropped_at{};
        std::chrono::steady_clock::time_point last_fire{};
    };

    float sample_delay(float sigma_s);
    bool keep_up_tick(Watch& w, bool effect_active, float remaining, std::uintptr_t buff, bool usable,
                      bool gated, float jitter_sigma_s, std::chrono::steady_clock::time_point now);

    std::array<Watch, 5> watch_{};
    // OnLowLife / OnLowMana gap, per slot. Not on Watch: that struct is cleared
    // when the item pointer or entity id changes, which drops the interval and
    // lets the next tick fire again.
    std::array<std::chrono::steady_clock::time_point, 5> low_pool_at_{};
    std::mt19937 rng_{std::random_device{}()};
};

} // namespace poe
