#pragma once

#include "game/activity.hpp"
#include "game/life.hpp"
#include "game/skills.hpp"

#include <algorithm>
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

// Per-skill policy. Add new modes at the end — saved ints must stay stable.
enum class SkillAutoMode : int {
    Off = 0,
    KeepUp = 1,
    OnInterval = 2,
    KeepUpOnRares = 3,
    OnDamageTaken = 4,
};

inline constexpr const char* kSkillAutoModeCombo =
    "Off\0Keep up\0Every N seconds\0On rare/unique\0On damage taken\0";

inline constexpr float kSkillAutoIntervalMin = 0.50f;
inline constexpr float kSkillAutoIntervalMax = 60.0f;
inline constexpr float kSkillAutoIntervalDefault = 4.0f;

inline constexpr float kSkillAutoMinManaMin = 0.05f;
inline constexpr float kSkillAutoMinManaMax = 0.90f;
inline constexpr float kSkillAutoMinManaDefault = 0.25f;

[[nodiscard]] inline SkillAutoMode skill_auto_sanitize(int v) {
    if (v == static_cast<int>(SkillAutoMode::KeepUp)) {
        return SkillAutoMode::KeepUp;
    }
    if (v == static_cast<int>(SkillAutoMode::OnInterval)) {
        return SkillAutoMode::OnInterval;
    }
    if (v == static_cast<int>(SkillAutoMode::KeepUpOnRares)) {
        return SkillAutoMode::KeepUpOnRares;
    }
    if (v == static_cast<int>(SkillAutoMode::OnDamageTaken)) {
        return SkillAutoMode::OnDamageTaken;
    }
    return SkillAutoMode::Off;
}

[[nodiscard]] inline int skill_auto_combo_index(SkillAutoMode m) {
    switch (m) {
        case SkillAutoMode::KeepUp:
            return 1;
        case SkillAutoMode::OnInterval:
            return 2;
        case SkillAutoMode::KeepUpOnRares:
            return 3;
        case SkillAutoMode::OnDamageTaken:
            return 4;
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
        case 3:
            return SkillAutoMode::KeepUpOnRares;
        case 4:
            return SkillAutoMode::OnDamageTaken;
        default:
            return SkillAutoMode::Off;
    }
}

[[nodiscard]] inline bool skill_auto_uses_interval(SkillAutoMode m) {
    return m == SkillAutoMode::OnInterval || m == SkillAutoMode::KeepUpOnRares;
}

[[nodiscard]] inline bool skill_auto_uses_enemies(SkillAutoMode m) {
    return m == SkillAutoMode::KeepUp || m == SkillAutoMode::OnInterval;
}

struct SkillAutoRule {
    SkillAutoMode mode = SkillAutoMode::Off;
    float interval_s = kSkillAutoIntervalDefault;
    // Cooldown keep-up only. Buffs, warcries, and other modes use
    // SkillAutoConfig::wait_for_animation.
    bool wait_for_animation = true;
    // Keep-up (except toggle auras) and OnInterval. Rare curses always wait
    // for rares. On-damage-taken ignores this.
    bool near_enemies = true;
};

struct SkillIdHash {
    using is_transparent = void;

    std::size_t operator()(std::string_view text) const noexcept {
        return std::hash<std::string_view>{}(text);
    }
};

struct SkillAutoConfig {
    // Keyed by ActiveSkills Id (id_name). Missing keys are Off.
    std::unordered_map<std::string, SkillAutoRule, SkillIdHash, std::equal_to<>>
        rules;
    // Buff keep-up, warcries, OnInterval, and KeepUpOnRares wait until Actor
    // is not mid-skill (Move excluded). Cooldown keep-up uses the rule flag.
    bool wait_for_animation = true;
    // Hold auto recasts while unreserved mana is below this fraction so a
    // cheaper support skill cannot keep the pool below the main attack cost.
    bool require_min_mana = false;
    float min_mana = kSkillAutoMinManaDefault;
    // Press the detonate-mines button (above the skill bar) whenever it is
    // up. That button is the granted skill, not a bound slot.
    bool detonate_mines = false;

    [[nodiscard]] SkillAutoRule rule_for(std::string_view id) const {
        if (id.empty()) {
            return {};
        }
        const auto it = rules.find(id);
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
            if (it->second.interval_s == kSkillAutoIntervalDefault &&
                it->second.near_enemies) {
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

    void set_wait_for_animation(std::string id, bool wait) {
        if (id.empty()) {
            return;
        }
        auto& r = rules[std::move(id)];
        r.wait_for_animation = wait;
        r.mode = skill_auto_sanitize(static_cast<int>(r.mode));
    }

    void set_near_enemies(std::string id, bool only_near) {
        if (id.empty()) {
            return;
        }
        auto& r = rules[std::move(id)];
        r.near_enemies = only_near;
        r.mode = skill_auto_sanitize(static_cast<int>(r.mode));
    }
};

struct SkillUseIntent {
    std::uintptr_t skill = 0;
    std::uintptr_t control = 0;
    std::uint32_t action_index = 0;
    std::uint16_t skill_id = 0;
    std::int32_t target_id = 0;
    std::int32_t grid_x = 0;
    std::int32_t grid_y = 0;
    float world_x = 0.0f;
    float world_y = 0.0f;
    bool targeted = false;
};

class SkillAutomator {
   public:
    void reset();

    // KeepUp: recast when the associated buff/aura is down. Toggle auras
    // (reservation) only fire while off — using them while on would cancel.
    // Duration buffs (Blood Rage) recast around expiry with jitter. Warcries
    // recast when remaining exerts (exerted_attack_display charges) hit 0,
    // not when the duration timer or the warcry cooldown expires.
    // A skill that never shows an effect recasts when its cooldown ends.
    // If a cast produces neither a buff nor a cooldown, it is not repeated.
    // OnInterval: fire every N seconds while near hostiles.
    // KeepUpOnRares: targeted area debuffs (Vulnerability). Recast when the
    // curse on nearby rares is about to expire — not when a new rare appears.
    // Aims by writing the rare's world position into skill hover, then
    // QueueSkill. If the enemy buff cannot be matched, `interval_s` is the
    // fallback recast period.
    // OnDamageTaken: cast when life or energy shield current falls while max
    // and reservation stay the same. The hit stays armed briefly so a cast
    // that is on cooldown or mid-animation still goes out once it is usable.
    // Drops in the short window after our own cast are ignored so a life cost
    // does not retrigger. Skips while this skill's buff is already up.
    // `rule.near_enemies` gates KeepUp (duration/warcry/cooldown) and OnInterval.
    // KeepUpOnRares always requires nearby rares. OnDamageTaken ignores it.
    // Toggle auras ignore the gate so they stay up in hideout.
    // `cfg.wait_for_animation` gates every fire except cooldown keep-up, which
    // uses `rule.wait_for_animation`.
    // `cfg.require_min_mana` also gates every fire while unreserved mana is
    // below `min_mana`. Blood Magic (no unreserved mana pool) is not gated.
    // `cfg.detonate_mines` presses the granted detonate-mines skill while
    // Actor+0x219 bit 0x8 is set and the skill is usable. It does not wait
    // on animation, mana, or hostiles.
    [[nodiscard]] std::vector<SkillUseIntent> evaluate(
        const SkillAutoConfig& cfg, const SkillsSnapshot& skills,
        std::chrono::steady_clock::time_point now,
        const ActivitySnapshot& activity, float jitter_sigma_s,
        const LifeSnapshot* life);

    [[nodiscard]] const std::string& debug_note() const { return debug_note_; }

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
        float last_duration = 0.0f;
        std::uint16_t last_charges = 0;
        std::chrono::steady_clock::time_point dropped_at{};
        std::chrono::steady_clock::time_point last_fire{};
        // Last life/ES drop this skill should answer. Cleared once cast.
        std::chrono::steady_clock::time_point hit_at{};
    };

    struct Vitals {
        std::uintptr_t address = 0;
        std::int32_t life = 0;
        std::int32_t es = 0;
        std::int32_t life_max = 0;
        std::int32_t es_max = 0;
        std::int32_t life_reserved = 0;
        std::int32_t es_reserved = 0;
        bool valid = false;
    };

    float sample_delay(float sigma_s);

    std::unordered_map<std::string, Watch> watch_{};
    Vitals vitals_{};
    std::chrono::steady_clock::time_point last_detonate_{};
    // Drops before this instant are not new hits (our own life cost).
    std::chrono::steady_clock::time_point damage_ignore_until_{};
    std::mt19937 rng_{std::random_device{}()};
    std::string debug_note_;
};

}  // namespace poe
