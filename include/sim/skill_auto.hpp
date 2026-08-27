#pragma once

#include "game/skills.hpp"

#include <algorithm>
#include <chrono>
#include <cstdint>
#include <random>
#include <string>
#include <string_view>
#include <unordered_map>
#include <utility>
#include <vector>

namespace poe {

// Per-skill policy. Add new modes at the end — saved ints must stay stable.
enum class SkillAutoMode : int {
    Off = 0,
    KeepUp = 1,
    OnInterval = 2,
};

inline constexpr const char* kSkillAutoModeCombo =
    "Off\0Keep up\0Every N seconds\0";

inline constexpr float kSkillAutoIntervalMin = 0.50f;
inline constexpr float kSkillAutoIntervalMax = 60.0f;
inline constexpr float kSkillAutoIntervalDefault = 4.0f;

[[nodiscard]] inline SkillAutoMode skill_auto_sanitize(int v) {
    if (v == static_cast<int>(SkillAutoMode::KeepUp)) {
        return SkillAutoMode::KeepUp;
    }
    if (v == static_cast<int>(SkillAutoMode::OnInterval)) {
        return SkillAutoMode::OnInterval;
    }
    return SkillAutoMode::Off;
}

[[nodiscard]] inline int skill_auto_combo_index(SkillAutoMode m) {
    switch (m) {
        case SkillAutoMode::KeepUp:
            return 1;
        case SkillAutoMode::OnInterval:
            return 2;
        default:
            return 0;
    }
}

[[nodiscard]] inline SkillAutoMode skill_auto_from_combo(int index) {
    switch (index) {
        case 1:
            return SkillAutoMode::KeepUp;
        case 2:
            return SkillAutoMode::OnInterval;
        default:
            return SkillAutoMode::Off;
    }
}

struct SkillAutoRule {
    SkillAutoMode mode = SkillAutoMode::Off;
    float interval_s = kSkillAutoIntervalDefault;
};

struct SkillAutoConfig {
    // Keyed by ActiveSkills Id (id_name). Missing keys are Off.
    std::unordered_map<std::string, SkillAutoRule> rules;

    [[nodiscard]] SkillAutoRule rule_for(std::string_view id) const {
        if (id.empty()) {
            return {};
        }
        const auto it = rules.find(std::string(id));
        if (it == rules.end()) {
            return {};
        }
        SkillAutoRule r = it->second;
        r.mode = skill_auto_sanitize(static_cast<int>(r.mode));
        r.interval_s = std::clamp(r.interval_s, kSkillAutoIntervalMin,
                                  kSkillAutoIntervalMax);
        return r;
    }

    void set_mode(std::string id, SkillAutoMode mode) {
        if (id.empty()) {
            return;
        }
        mode = skill_auto_sanitize(static_cast<int>(mode));
        if (mode == SkillAutoMode::Off) {
            auto it = rules.find(id);
            if (it == rules.end()) {
                return;
            }
            if (it->second.interval_s == kSkillAutoIntervalDefault) {
                rules.erase(it);
                return;
            }
            it->second.mode = SkillAutoMode::Off;
            return;
        }
        rules[std::move(id)].mode = mode;
    }

    void set_interval(std::string id, float interval_s) {
        if (id.empty()) {
            return;
        }
        interval_s = std::clamp(interval_s, kSkillAutoIntervalMin,
                                kSkillAutoIntervalMax);
        auto& r = rules[std::move(id)];
        r.interval_s = interval_s;
        r.mode = skill_auto_sanitize(static_cast<int>(r.mode));
    }
};

struct SkillUseIntent {
    std::uintptr_t skill = 0;
    std::uintptr_t control = 0;
    std::uint32_t action_index = 0;
};

class SkillAutomator {
   public:
    void reset();

    // KeepUp: recast when the associated buff/aura is down. Toggle auras
    // (reservation) only fire while off — using them while on would cancel.
    // Duration buffs (Blood Rage) recast around expiry with jitter. Warcries
    // also recast when remaining exerts (buff charges) hit 0.
    // OnInterval: fire every N seconds while near hostiles.
    // `require_activity` gates KeepUp (duration/warcry) and OnInterval.
    // Toggle auras ignore the activity gate so they stay up in hideout.
    [[nodiscard]] std::vector<SkillUseIntent> evaluate(
        const SkillAutoConfig& cfg, const SkillsSnapshot& skills,
        std::chrono::steady_clock::time_point now, bool near_hostiles,
        bool require_activity, float jitter_sigma_s);

   private:
    struct Watch {
        std::uintptr_t skill = 0;
        std::uintptr_t buff = 0;
        bool seen_effect = false;
        bool seen_charges = false;
        bool armed = false;
        bool fired = false;
        bool dropped = false;
        float delay_s = 0.0f;
        float last_remaining = 0.0f;
        std::chrono::steady_clock::time_point dropped_at{};
        std::chrono::steady_clock::time_point last_fire{};
    };

    float sample_delay(float sigma_s);

    std::unordered_map<std::string, Watch> watch_{};
    std::mt19937 rng_{std::random_device{}()};
};

}  // namespace poe
