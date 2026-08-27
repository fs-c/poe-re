#pragma once

#include "game/flask.hpp"
#include "game/life.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <random>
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

[[nodiscard]] inline FlaskAutoMode flask_auto_sanitize(int v) {
    // legacy: saved mode 1 was "recast when expired"; treat as KeepUp.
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

struct FlaskAutoConfig {
    std::array<FlaskAutoMode, 5> slot{};
    // Keep-up waits until hostiles are nearby. Low life/mana ignore this.
    bool require_activity = true;
    std::array<float, 5> threshold{kFlaskAutoThresholdDefault, kFlaskAutoThresholdDefault,
                                   kFlaskAutoThresholdDefault, kFlaskAutoThresholdDefault,
                                   kFlaskAutoThresholdDefault};
    // Stddev of N(0, σ) seconds around the expire instant. Negative draws
    // recast early (while remaining ≤ |δ|); positive draws wait after the drop.
    float jitter_sigma_s = 0.08f;
};

class FlaskAutomator {
public:
    void reset();

    // Slots that should be used now.
    // KeepUp (flask): recast around expiry with jitter; also pops if the effect
    // has never been seen. Tinctures only fire while the effect is down.
    // OnLowLife / OnLowMana: while the unreserved pool is at or below the slot
    // threshold.
    // `near_hostiles` gates KeepUp when require_activity is set.
    [[nodiscard]] std::vector<int> evaluate(const FlaskAutoConfig& cfg, const FlaskBarSnapshot& flasks,
                                            std::chrono::steady_clock::time_point now, bool near_hostiles,
                                            const LifeSnapshot* life);

private:
    struct Watch {
        std::uintptr_t item = 0;
        std::int32_t entity_id = 0;
        std::uintptr_t buff = 0;     // Buff instance this slot owns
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

    std::array<Watch, 5> watch_{};
    std::mt19937 rng_{std::random_device{}()};
};

} // namespace poe
