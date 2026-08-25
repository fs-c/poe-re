#pragma once

#include "poe/flask.hpp"

#include <array>
#include <chrono>
#include <cstdint>
#include <random>
#include <vector>

namespace poe {

// Per-slot flask policy. Add new modes at the end — the combo string must match.
enum class FlaskAutoMode : int {
    Off = 0,
    RecastExpired = 1, // after a timed buff from this item drops
    // RecastOnFullCharges,
    // RecastOnLowLife,
};

inline constexpr const char* kFlaskAutoModeCombo = "Off\0Recast when expired\0";

struct FlaskAutoConfig {
    std::array<FlaskAutoMode, 5> slot{};
    // Recast only while moving with enemies nearby. Default on; uncheck life
    // flasks (and anything else that should fire while standing).
    std::array<bool, 5> require_activity{true, true, true, true, true};
    // Stddev of N(0, σ) seconds around the expire instant. Negative draws
    // recast early (while remaining ≤ |δ|); positive draws wait after the drop.
    float jitter_sigma_s = 0.08f;
};

class FlaskAutomator {
public:
    void reset();

    // Slots that should be used now. RecastExpired fires after a timed flask
    // buff from that item has been seen and then dropped, offset by jitter.
    // `in_combat` is moving AND nearby hostiles; slots with require_activity
    // hold the pending recast until both are true.
    [[nodiscard]] std::vector<int> evaluate(const FlaskAutoConfig& cfg, const FlaskBarSnapshot& flasks,
                                            std::chrono::steady_clock::time_point now, bool in_combat);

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
