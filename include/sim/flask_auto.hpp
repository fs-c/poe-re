#pragma once

#include "game/flask.hpp"
#include "game/life.hpp"

#include <algorithm>
#include <array>
#include <chrono>
#include <cstdint>
#include <random>
#include <string>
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

[[nodiscard]] inline std::string flask_item_base(const FlaskSlotSnapshot& slot) {
    if (!slot.base_name.empty()) {
        return slot.base_name;
    }
    return slot.name;
}

// Life and hybrid flasks drink on low life, mana flasks on low mana, and
// everything else (utility flasks, tinctures) is kept up. English base-type
// suffixes; a magic/rare label is not used.
[[nodiscard]] inline FlaskAutoMode flask_auto_default(const FlaskSlotSnapshot& slot) {
    if (slot.tincture) {
        return FlaskAutoMode::KeepUp;
    }
    const auto base = flask_item_base(slot);
    if (base.find("Mana Flask") != std::string::npos) {
        return FlaskAutoMode::OnLowMana;
    }
    if (base.find("Life Flask") != std::string::npos ||
        base.find("Hybrid Flask") != std::string::npos) {
        return FlaskAutoMode::OnLowLife;
    }
    return FlaskAutoMode::KeepUp;
}

struct FlaskAutoRule {
    FlaskAutoMode mode = FlaskAutoMode::Off;
    float threshold = kFlaskAutoThresholdDefault;
    // Min seconds between OnLowLife / OnLowMana uses.
    float retrigger_s = kFlaskAutoRetriggerDefault;
    // Keep-up only. Low life/mana ignore this.
    bool near_enemies = true;
};

struct FlaskAutoConfig {
    // One rule per flask slot. Two flasks never share a rule. follow() moves
    // a rule when that item changes slots, and fills a new item from
    // flask_auto_default.
    std::array<FlaskAutoRule, 5> slot{};
    // False until this slot has a saved rule or the user edits it. A fresh
    // slot shows and then stores the type default.
    std::array<bool, 5> known{};
    // Stddev of N(0, σ) seconds around the expire instant. Negative draws
    // recast early (while remaining ≤ |δ|); positive draws wait after the drop.
    float jitter_sigma_s = 0.08f;

    [[nodiscard]] FlaskAutoRule rule_for_slot(const FlaskSlotSnapshot& item) const {
        if (item.index < 0 || item.index >= static_cast<int>(slot.size())) {
            return {};
        }
        const auto i = static_cast<std::size_t>(item.index);
        if (!known[i]) {
            FlaskAutoRule r;
            r.mode = flask_auto_default(item);
            return r;
        }
        FlaskAutoRule r = slot[i];
        r.mode = flask_auto_sanitize(static_cast<int>(r.mode));
        r.threshold = std::clamp(r.threshold, kFlaskAutoThresholdMin, kFlaskAutoThresholdMax);
        r.retrigger_s = std::clamp(r.retrigger_s, kFlaskAutoRetriggerMin, kFlaskAutoRetriggerMax);
        return r;
    }

    void set_mode(const FlaskSlotSnapshot& item, FlaskAutoMode mode) {
        if (item.index < 0 || item.index >= static_cast<int>(slot.size())) {
            return;
        }
        const auto i = static_cast<std::size_t>(item.index);
        if (!known[i]) {
            slot[i].mode = flask_auto_default(item);
        }
        slot[i].mode = flask_auto_sanitize(static_cast<int>(mode));
        known[i] = true;
    }

    void set_threshold(const FlaskSlotSnapshot& item, float threshold) {
        if (item.index < 0 || item.index >= static_cast<int>(slot.size())) {
            return;
        }
        const auto i = static_cast<std::size_t>(item.index);
        if (!known[i]) {
            slot[i].mode = flask_auto_default(item);
        }
        slot[i].threshold = std::clamp(threshold, kFlaskAutoThresholdMin, kFlaskAutoThresholdMax);
        slot[i].mode = flask_auto_sanitize(static_cast<int>(slot[i].mode));
        known[i] = true;
    }

    void set_retrigger(const FlaskSlotSnapshot& item, float retrigger_s) {
        if (item.index < 0 || item.index >= static_cast<int>(slot.size())) {
            return;
        }
        const auto i = static_cast<std::size_t>(item.index);
        if (!known[i]) {
            slot[i].mode = flask_auto_default(item);
        }
        slot[i].retrigger_s =
            std::clamp(retrigger_s, kFlaskAutoRetriggerMin, kFlaskAutoRetriggerMax);
        slot[i].mode = flask_auto_sanitize(static_cast<int>(slot[i].mode));
        known[i] = true;
    }

    void set_near_enemies(const FlaskSlotSnapshot& item, bool only_near) {
        if (item.index < 0 || item.index >= static_cast<int>(slot.size())) {
            return;
        }
        const auto i = static_cast<std::size_t>(item.index);
        if (!known[i]) {
            slot[i].mode = flask_auto_default(item);
        }
        slot[i].near_enemies = only_near;
        slot[i].mode = flask_auto_sanitize(static_cast<int>(slot[i].mode));
        known[i] = true;
    }
};

class FlaskAutomator {
public:
    void reset();

    // Remember which item is in each slot. A later sample moves that slot's
    // rule when the item moves, or replaces it with flask_auto_default when
    // a different base shows up. Returns true when a rule changed.
    bool follow(FlaskAutoConfig& cfg, const FlaskBarSnapshot& bar);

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
    bool seen_ = false;
    std::array<std::int32_t, 5> track_id_{};
    std::array<std::string, 5> track_base_{};
    // OnLowLife / OnLowMana gap, per slot. Not on Watch: that struct is cleared
    // when the item pointer or entity id changes, which drops the interval and
    // lets the next tick fire again.
    std::array<std::chrono::steady_clock::time_point, 5> low_pool_at_{};
    std::mt19937 rng_{std::random_device{}()};
};

} // namespace poe
