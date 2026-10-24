#pragma once

#include "game/actions.hpp"
#include "game/activity.hpp"
#include "game/offsets.hpp"
#include "game/skills.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>

namespace poe::sim {

// How auto-play fights. Add new values at the end — the saved int must stay
// stable. A style looks at the world and returns at most one action for this
// tick. Moves go through UseSkillAtTarget, which keeps repeating the skill
// until the next call replaces it, so attacks do not: they are one cast
// through QueueSkill with the hover aimed at the target.
enum class PlayStyle : int {
    KeepRange = 0,
    RighteousFire = 1,
};

inline constexpr const char* kPlayStyleCombo = "Keep range\0Righteous fire\0";

// World units, the same scale as a skill's range. 36 is about 3 tiles;
// the old fixed stand-off was ~57 and attacks started before they connected.
inline constexpr float kKeepRangeWorldMin = 15.0f;
inline constexpr float kKeepRangeWorldMax = 70.0f;
inline constexpr float kKeepRangeWorld = 36.0f;
inline constexpr int kKeepRangeCellsMin = 32;
inline constexpr int kKeepRangeCellsMax = 148;
inline constexpr int kKeepRangeCells = 76;

inline int clamp_keep_range(int cells) {
    if (cells < kKeepRangeCellsMin) {
        return kKeepRangeCellsMin;
    }
    if (cells > kKeepRangeCellsMax) {
        return kKeepRangeCellsMax;
    }
    return cells;
}

inline float keep_range_world(int cells) {
    return static_cast<float>(cells) * poe::kTileWorld /
           static_cast<float>(poe::off::kLocationCellsPerTile);
}

inline int keep_range_cells(float world) {
    if (world < kKeepRangeWorldMin) {
        world = kKeepRangeWorldMin;
    } else if (world > kKeepRangeWorldMax) {
        world = kKeepRangeWorldMax;
    }
    const float cells =
        world * static_cast<float>(poe::off::kLocationCellsPerTile) /
        poe::kTileWorld;
    return clamp_keep_range(static_cast<int>(std::lround(cells)));
}

// Life max + energy shield max. Once righteous fire is standing on the pack,
// a monster at or above this inside the burn is the heavy target and the
// bound skill is cast. The combat note prints the pool being stood on.
inline constexpr std::int32_t kHeavyLife = 2000000;

// Righteous Fire radius, in the same world units as a skill's range.
// Base gem radius is 18. The computed radius is not on the buff or the skill
// fields we read, so the play style uses this value.
inline constexpr float kRfAuraWorldMin = 10.0f;
inline constexpr float kRfAuraWorldMax = 80.0f;
inline constexpr float kRfAuraWorld = 18.0f;

inline constexpr int kRfAuraCellsMin = static_cast<int>(
    kRfAuraWorldMin * static_cast<float>(poe::off::kLocationCellsPerTile) /
        poe::kTileWorld +
    0.5f);
inline constexpr int kRfAuraCellsMax = static_cast<int>(
    kRfAuraWorldMax * static_cast<float>(poe::off::kLocationCellsPerTile) /
        poe::kTileWorld +
    0.5f);
inline constexpr int kRfAuraCells = static_cast<int>(
    kRfAuraWorld * static_cast<float>(poe::off::kLocationCellsPerTile) /
        poe::kTileWorld +
    0.5f);

inline int clamp_rf_aura(int cells) {
    if (cells < kRfAuraCellsMin) {
        return kRfAuraCellsMin;
    }
    if (cells > kRfAuraCellsMax) {
        return kRfAuraCellsMax;
    }
    return cells;
}

inline float rf_aura_world(int cells) {
    return static_cast<float>(clamp_rf_aura(cells)) * poe::kTileWorld /
           static_cast<float>(poe::off::kLocationCellsPerTile);
}

inline int rf_aura_cells(float world) {
    if (world < kRfAuraWorldMin) {
        world = kRfAuraWorldMin;
    } else if (world > kRfAuraWorldMax) {
        world = kRfAuraWorldMax;
    }
    const float cells =
        world * static_cast<float>(poe::off::kLocationCellsPerTile) /
        poe::kTileWorld;
    return clamp_rf_aura(static_cast<int>(std::lround(cells)));
}

// How far a pack pulls the walk off the exploration route.
inline constexpr int kRfEngageCells = 10 * poe::off::kLocationCellsPerTile;

inline PlayStyle play_style_from_int(int v) {
    if (v == static_cast<int>(PlayStyle::RighteousFire)) {
        return PlayStyle::RighteousFire;
    }
    return PlayStyle::KeepRange;
}

// Seconds from one attack to the next, whatever the skill's own cooldown.
// A trigger skill (spellslinger) can be fired far faster than is useful.
inline constexpr float kAttackPauseMin = 0.1f;
inline constexpr float kAttackPauseMax = 10.0f;
inline constexpr float kAttackPauseDefault = 0.4f;

struct CombatConfig {
    PlayStyle style = PlayStyle::KeepRange;
    // Both styles: minimum pause between attacks. Moves still go out
    // meanwhile.
    float attack_pause_s = kAttackPauseDefault;
    // Keep range.
    std::string attack_id;
    // Location cells. How far to stand, and about how close a monster has to
    // be before an attack is fired.
    int range_cells = kKeepRangeCells;
    // After each attack, take one step toward the stand point before the
    // next attack. A move and an attack cannot share a tick.
    bool weave = false;
    // Righteous fire. Fired at a monster whose life pool is at least
    // kHeavyLife, once the character is standing on the pack. Empty means
    // packs are still walked, and heavy targets are not attacked.
    std::string heavy_skill_id;
    // Location cells. Disk used to stand on the highest life and cover as
    // many other monsters as possible.
    int aura_cells = kRfAuraCells;
};

struct CombatSnapshot {
    bool engaged = false;
    bool has_move = false;
    std::int32_t move_x = 0;
    std::int32_t move_y = 0;
    std::string note;
};

struct CombatAction {
    bool engaged = false;
    bool has_move = false;
    bool move = false;
    std::uint16_t move_key = 0;
    std::int32_t move_x = 0;
    std::int32_t move_y = 0;
    bool attack = false;
    SkillUse attack_use{};
    // Log label for a move.
    const char* move_label = "kite";
    std::string note;

    [[nodiscard]] CombatSnapshot snapshot() const {
        CombatSnapshot out;
        out.engaged = engaged;
        out.has_move = has_move;
        out.move_x = move_x;
        out.move_y = move_y;
        out.note = note;
        return out;
    }
};

// Fights while exploring runs. Otherwise it issues nothing. While engaged,
// exploring holds its own movement.
class Combat {
   public:
    void reset();
    CombatAction evaluate(const CombatConfig& cfg,
                          const poe::ActivitySnapshot& activity,
                          const poe::SkillsSnapshot* skills,
                          bool running,
                          std::chrono::steady_clock::time_point now);

   private:
    CombatAction keep_range(const CombatConfig& cfg,
                            const poe::ActivitySnapshot& activity,
                            const poe::SkillsSnapshot* skills,
                            std::chrono::steady_clock::time_point now);
    CombatAction righteous_fire(const CombatConfig& cfg,
                                const poe::ActivitySnapshot& activity,
                                const poe::SkillsSnapshot* skills,
                                std::chrono::steady_clock::time_point now);
    // True from the tick we fire until the actor's current action has been
    // seen and then destroyed. Covers the gap before UsingAbility is set.
    bool attack_busy(const poe::SkillsSnapshot* skills,
                     std::chrono::steady_clock::time_point now);

    int side_ = 1;
    float orbit_angle_ = 0.0f;
    bool orbit_set_ = false;
    std::int32_t focus_x_ = 0;
    std::int32_t focus_y_ = 0;
    std::chrono::steady_clock::time_point next_attack_{};
    std::chrono::steady_clock::time_point next_move_{};
    std::chrono::steady_clock::time_point attack_issued_{};
    bool waiting_attack_ = false;
    bool saw_attack_ = false;
    // CurrentAction outlived one swing. Ignore UsingAbility until it drops,
    // otherwise a channel that is never destroyed holds combat forever.
    bool ignore_live_ = false;
    bool step_due_ = false;
    // Righteous fire: last cell we tried to reach, and how far we were.
    // A goal we cannot close on yields to exploring for a moment so a wall
    // does not hold it. 0x7fffffff means there is no goal yet.
    std::int32_t rf_goal_x_ = 0;
    std::int32_t rf_goal_y_ = 0;
    int rf_goal_dist_ = 0x7fffffff;
    std::chrono::steady_clock::time_point rf_goal_at_{};
    std::chrono::steady_clock::time_point rf_yield_until_{};
};

}  // namespace poe::sim
