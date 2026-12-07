#pragma once

#include "model/activity.hpp"
#include "model/flask.hpp"
#include "model/item.hpp"

#include <array>
#include <type_traits>
#include <string>
#include <string_view>
#include <vector>

// Everything the user sets. Saved to the ini (ui/settings.cpp): enums as their
// int values, so new values go at the end.

namespace poe::sim {

template <typename T>
struct Limits {
    T min;
    T max;
};

// ---- Flasks ------------------------------------------------------------

enum class FlaskMode : int {
    Off = 0,
    KeepUp,     // flasks recast around expiry; tinctures while off
    OnLowLife,  // unreserved life at or below the threshold
    OnLowMana,
};
inline constexpr const char* kFlaskModeNames =
    "Off\0Keep up\0On low life\0On low mana\0";

inline constexpr Limits<float> kFlaskThreshold{0.05f, 0.95f};
inline constexpr Limits<float> kFlaskRetrigger{0.25f, 8.0f};

// The rule of one flask, by its key (same_flask).
struct FlaskRule {
    std::string key;
    FlaskMode mode = FlaskMode::Off;
    float threshold = 0.5f;    // OnLowLife / OnLowMana
    float retrigger_s = 1.0f;  // OnLowLife / OnLowMana: least time between uses
    bool near_enemies = true;  // KeepUp: only while enemies are near
};

// Until edited: life and hybrid flasks on low life, mana flasks on low mana,
// everything else (utility flasks, tinctures) kept up. By English base names;
// none for a flask whose mods are unreadable.
[[nodiscard]] FlaskRule default_flask_rule(const FlaskSlotSnapshot& slot);

// ---- Skills ------------------------------------------------------------

enum class SkillMode : int {
    Off = 0,
    KeepUp,      // its buff, aura, or warcry exerts; else on its cooldown
    OnInterval,  // every interval_s
    OnRares,     // a curse kept up on near rare and unique monsters
    OnDamage,    // when life or energy shield drops
};
inline constexpr const char* kSkillModeNames =
    "Off\0Keep up\0Every N seconds\0On rare/unique\0On damage taken\0";

inline constexpr Limits<float> kSkillInterval{0.5f, 60.0f};

// The rule of one bound skill, by ActiveSkills id.
struct SkillRule {
    std::string id;
    SkillMode mode = SkillMode::Off;
    float interval_s = 4.0f;  // OnInterval; OnRares when the curse is unseen
    bool near_enemies = true;  // KeepUp (not toggle auras) and OnInterval
    bool wait_for_animation = true;  // not while another skill is in use
};

inline constexpr Limits<float> kMinMana{0.05f, 0.9f};

// ---- Auto-play ---------------------------------------------------------

// Worth is in points, where a second of exploring is worth 1 (see
// sim/decide.hpp): something worth 10 is gone out of the way for when that
// takes less than 10 seconds, and is not worth taking 10 seconds over.
inline constexpr Limits<float> kWorth{0.0f, 100.0f};

// What auto-play does about a monster of one rarity.
enum class TargetPolicy : int {
    Ignore = 0,
    OnTheWay,  // attacked when in range, never stopped for
    Kill,      // stayed for until dead or it takes longer than it is worth
};
inline constexpr const char* kTargetPolicyNames = "Ignore\0On the way\0Kill\0";

struct RarityRule {
    TargetPolicy policy = TargetPolicy::Ignore;
    // Kill: its worth, which is also the longest it may take; 0 for no limit.
    float worth = 0.0f;
};

// A ground item is wanted when a row matches it: its base name and metadata
// path both match their glob (empty matches anything) and its rarity reaches
// `min_rarity`. It is worth the most any matching row says.
struct LootRule {
    std::string name;  // "*Chaos Orb*"
    std::string path;  // "*Currency*"
    int min_rarity = kRarityRare;
    float worth = 10.0f;
};

// What auto-play does about the POIs of one activatable kind (MapPoiKind):
// On, each is gone to and clicked when its worth over the detour (walking
// there and back onto the route) beats exploring, never during a fight
// (Activator).
enum class ActivatePolicy : int {
    Off = 0,
    On,
};
inline constexpr const char* kActivatePolicyNames = "Off\0On\0";

struct ActivateRule {
    ActivatePolicy policy = ActivatePolicy::Off;
    float worth = 0.0f;
    // After a click, stay by the POI, fighting what comes at it, until it is
    // over or this long has passed. 0: click and move on.
    int stay_s = 0;
};
inline constexpr Limits<int> kActivateStay{0, 120};

inline constexpr Limits<float> kManualPause{0.5f, 30.0f};
inline constexpr Limits<int> kAttackRange{8, 148};
inline constexpr Limits<int> kPackRadius{0, 120};
inline constexpr Limits<float> kGlide{0.0f, 2.0f};
inline constexpr Limits<float> kDpsWindow{0.5f, 15.0f};
// Incoming damage, as a fraction of health max per second.
inline constexpr Limits<float> kDanger{0.02f, 1.0f};
// Of health max.
inline constexpr Limits<float> kHealth{0.1f, 0.95f};
inline constexpr std::size_t kMaxRules = 48;

// Everything Off; worth by kind, staying by the kinds that let monsters out.
[[nodiscard]] std::array<ActivateRule, kMapPoiKinds> default_activate_rules();

struct AutoPlayConfig {
    // How long it waits after the player's own input.
    float manual_pause_s = 1.0f;
    // ActiveSkills ids of the movement skills it uses; empty walks.
    std::string travel_id;
    std::string blink_id;
    // Combat. Attacks go out within `range`; after each one it moves for
    // `glide_s` before the next (Combat); kill times are estimated over the
    // DPS window.
    std::string attack_id;
    int range = 76;
    float glide_s = 0.35f;
    float dps_window_s = 3.0f;
    // By rarity: Normal, Magic, Rare, Unique.
    std::array<RarityRule, 4> targets{{{TargetPolicy::Ignore, 0.0f},
                                       {TargetPolicy::Kill, 3.0f},
                                       {TargetPolicy::Kill, 8.0f},
                                       {TargetPolicy::Kill, 0.0f}}};
    // The Kill monsters within `pack_radius` cells of one are its pack: going
    // out of the way for it is priced as going for them all, their worths
    // against the detour and all their kill times (Combat). 0: each alone.
    int pack_radius = 40;
    // Health left: flee below flee_health until back at recover_health; be
    // careful below careful_health, or from danger_space incoming damage (of
    // health max per second). See Combat.
    float flee_health = 0.4f;
    float recover_health = 0.7f;
    float careful_health = 0.7f;
    float danger_space = 0.08f;
    bool loot = false;
    std::vector<LootRule> loot_rules;
    // By MapPoiKind; only the activatable kinds are used.
    std::array<ActivateRule, kMapPoiKinds> activate = default_activate_rules();
};

// Every field of an AutoPlayConfig, said once, for each place that goes
// through all of them: the settings ini (ui/settings.cpp) by the first key,
// a frame's "cfg" (sim/frame_log.cpp) by the second, the frame's change
// print. `f(ini_key, json_key, field)` for each plain field (bool, int,
// float, std::string); then the rules: f.targets, f.loot_rules, f.activate.
template <typename C, typename F>
    requires std::is_same_v<std::remove_const_t<C>, AutoPlayConfig>
void visit_fields(C& c, F& f) {
    f("ManualPause", "manual_pause", c.manual_pause_s);
    f("TravelSkill", "travel", c.travel_id);
    f("BlinkSkill", "blink", c.blink_id);
    f("AttackSkill", "attack", c.attack_id);
    f("KeepRange", "range", c.range);
    f("Glide", "glide", c.glide_s);
    f("DpsWindow", "dps_window", c.dps_window_s);
    f("DangerSpace", "danger_space", c.danger_space);
    f("FleeHealth", "flee", c.flee_health);
    f("RecoverHealth", "recover", c.recover_health);
    f("CarefulHealth", "careful", c.careful_health);
    f("PackRadius", "pack_radius", c.pack_radius);
    f("LootEnabled", "loot", c.loot);
    f.targets(c.targets);
    f.loot_rules(c.loot_rules);
    f.activate(c.activate);
}

// ---- All ---------------------------------------------------------------

inline constexpr Limits<int> kNearRange{4, 80};
inline constexpr Limits<float> kJitter{0.0f, 0.4f};
inline constexpr Limits<float> kPauseThreshold{0.05f, 0.8f};
// Megabytes the event log's directory may hold.
inline constexpr Limits<int> kEventLogCap{64, 16384};

struct Config {
    std::vector<FlaskRule> flasks;
    std::vector<SkillRule> skills;
    // Hold automatic skills while unreserved mana is below `min_mana`, so a
    // cheap support skill cannot keep the pool below the main attack's cost.
    bool hold_at_low_mana = false;
    float min_mana = 0.25f;
    // Press the detonate-mines button whenever it is up.
    bool detonate_mines = false;
    // Open the escape menu when health falls to this fraction.
    bool pause_at_low_health = false;
    float pause_threshold = 0.35f;
    AutoPlayConfig auto_play;
    // See LifeSnapshot.
    bool es_counts_against_mana = false;
    // Location cells: enemies this close are "near" for flasks and skills.
    int near_range = 16;
    // Keep-up recasts land within N(0, jitter) seconds of the expiry.
    float jitter_s = 0.08f;
    // The event log (EventLog), always written: at most this much of it.
    int event_log_cap_mb = 1024;
};

// Every value into its limits; rules without a key are dropped.
void sanitize(Config& cfg);

[[nodiscard]] FlaskRule flask_rule(const Config& cfg, const FlaskSlotSnapshot& slot);
[[nodiscard]] SkillRule skill_rule(const Config& cfg, std::string_view id);
// The rule to edit, added (from the default) when there is none yet.
FlaskRule& edit_flask_rule(Config& cfg, const FlaskSlotSnapshot& slot);
SkillRule& edit_skill_rule(Config& cfg, std::string_view id);

}  // namespace poe::sim
