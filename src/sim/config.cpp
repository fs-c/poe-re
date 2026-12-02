#include "sim/config.hpp"

#include <algorithm>

namespace poe::sim {
namespace {

template <typename T>
void clamp(T& value, Limits<T> limits) {
    value = std::clamp(value, limits.min, limits.max);
}

template <typename E>
void clamp_enum(E& value, E last) {
    const int v = static_cast<int>(value);
    value = v < 0 || v > static_cast<int>(last) ? E{} : value;
}

template <typename Rule, typename Key>
void drop_keyless(std::vector<Rule>& rules, Key Rule::*key) {
    std::erase_if(rules, [&](const Rule& r) { return (r.*key).empty(); });
    if (rules.size() > kMaxRules) {
        rules.resize(kMaxRules);
    }
}

}  // namespace

FlaskRule default_flask_rule(const FlaskSlotSnapshot& slot) {
    FlaskRule rule;
    if (slot.name.empty()) {
        return rule;
    }
    rule.name = slot.name;
    const auto has = [&](const char* s) {
        return slot.base_name.find(s) != std::string::npos;
    };
    rule.mode = slot.tincture                    ? FlaskMode::KeepUp
                : has("Mana Flask")              ? FlaskMode::OnLowMana
                : has("Life Flask") || has("Hybrid Flask") ? FlaskMode::OnLowLife
                                                           : FlaskMode::KeepUp;
    return rule;
}

std::array<ActivateRule, kMapPoiKinds> default_activate_rules() {
    std::array<ActivateRule, kMapPoiKinds> rules{};
    const auto set = [&](MapPoiKind kind, float worth, int stay_s) {
        rules[static_cast<std::size_t>(kind)].worth = worth;
        rules[static_cast<std::size_t>(kind)].stay_s = stay_s;
    };
    set(MapPoiKind::Chest, 1.0f, 0);
    set(MapPoiKind::Shrine, 5.0f, 0);
    set(MapPoiKind::Strongbox, 30.0f, 60);
    set(MapPoiKind::Deepwater, 20.0f, 60);
    set(MapPoiKind::Heist, 20.0f, 60);
    set(MapPoiKind::Essence, 30.0f, 60);
    return rules;
}

void sanitize(Config& cfg) {
    drop_keyless(cfg.flasks, &FlaskRule::name);
    for (auto& r : cfg.flasks) {
        clamp_enum(r.mode, FlaskMode::OnLowMana);
        clamp(r.threshold, kFlaskThreshold);
        clamp(r.retrigger_s, kFlaskRetrigger);
    }
    drop_keyless(cfg.skills, &SkillRule::id);
    for (auto& r : cfg.skills) {
        clamp_enum(r.mode, SkillMode::OnDamage);
        clamp(r.interval_s, kSkillInterval);
    }
    clamp(cfg.min_mana, kMinMana);
    clamp(cfg.pause_threshold, kPauseThreshold);
    clamp(cfg.event_log_cap_mb, kEventLogCap);
    clamp(cfg.near_range, kNearRange);
    clamp(cfg.jitter_s, kJitter);

    auto& a = cfg.auto_play;
    clamp(a.radius, kExploreRadius);
    clamp(a.manual_pause_s, kManualPause);
    clamp(a.range, kAttackRange);
    clamp(a.glide_s, kGlide);
    clamp(a.dps_window_s, kDpsWindow);
    for (auto& t : a.targets) {
        clamp_enum(t.policy, TargetPolicy::Kill);
        clamp(t.worth, kWorth);
    }
    clamp(a.pack_radius, kPackRadius);
    clamp(a.danger_space, kDanger);
    clamp(a.flee_health, kHealth);
    a.recover_health = std::clamp(a.recover_health, a.flee_health, kHealth.max);
    a.careful_health = std::clamp(a.careful_health, a.flee_health, kHealth.max);
    for (auto& r : a.loot_rules) {
        r.min_rarity = std::clamp(r.min_rarity, 0, 3);
        clamp(r.worth, kWorth);
    }
    if (a.loot_rules.size() > kMaxRules) {
        a.loot_rules.resize(kMaxRules);
    }
    for (auto& r : a.activate) {
        // Files from before On replaced On the way (1) and Seek (2).
        r.policy = static_cast<int>(r.policy) > 0 ? ActivatePolicy::On : ActivatePolicy::Off;
        clamp(r.worth, kWorth);
        clamp(r.stay_s, kActivateStay);
    }
}

FlaskRule flask_rule(const Config& cfg, const FlaskSlotSnapshot& slot) {
    for (const auto& r : cfg.flasks) {
        if (!slot.name.empty() && r.name == slot.name) {
            return r;
        }
    }
    return default_flask_rule(slot);
}

SkillRule skill_rule(const Config& cfg, std::string_view id) {
    for (const auto& r : cfg.skills) {
        if (r.id == id) {
            return r;
        }
    }
    return {std::string(id)};
}

FlaskRule& edit_flask_rule(Config& cfg, const FlaskSlotSnapshot& slot) {
    for (auto& r : cfg.flasks) {
        if (r.name == slot.name) {
            return r;
        }
    }
    return cfg.flasks.emplace_back(default_flask_rule(slot));
}

SkillRule& edit_skill_rule(Config& cfg, std::string_view id) {
    for (auto& r : cfg.skills) {
        if (r.id == id) {
            return r;
        }
    }
    return cfg.skills.emplace_back(SkillRule{std::string(id)});
}

}  // namespace poe::sim
