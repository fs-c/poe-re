#pragma once

#include "game/activity.hpp"
#include "game/offsets.hpp"
#include "game/skills.hpp"

#include <chrono>
#include <cmath>
#include <cstdint>
#include <string>

namespace poe::sim {

// How exploration fights. Add new values at the end — the saved int must stay
// stable. A tactic looks at the world and returns at most one action for this
// tick: a move and an attack both go through UseSkillAtTarget, and the second
// call cancels the first.
enum class Tactic : int {
    KeepRange = 0,
};

inline constexpr const char* kTacticCombo = "Keep range\0";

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

inline Tactic tactic_from_int(int v) {
    if (v == static_cast<int>(Tactic::KeepRange)) {
        return Tactic::KeepRange;
    }
    return Tactic::KeepRange;
}

struct CombatConfig {
    std::string attack_id;
    Tactic tactic = Tactic::KeepRange;
    // Location cells. How far to stand, and about how close a monster has to
    // be before an attack is fired.
    int range_cells = kKeepRangeCells;
    // After each attack, take one step toward the stand point before the
    // next attack. A move and an attack cannot share a tick.
    bool weave = false;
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
    std::uint16_t skill_key = 0;
    std::int32_t aim_x = 0;
    std::int32_t aim_y = 0;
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

class Combat {
   public:
    void reset();
    CombatAction evaluate(const CombatConfig& cfg,
                          const poe::ActivitySnapshot& activity,
                          const poe::SkillsSnapshot* skills,
                          bool exploring,
                          std::chrono::steady_clock::time_point now);

   private:
    CombatAction keep_range(const CombatConfig& cfg,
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
    std::chrono::steady_clock::time_point next_log_{};
    bool waiting_attack_ = false;
    bool saw_attack_ = false;
    // CurrentAction outlived one swing. Ignore UsingAbility until it drops,
    // otherwise a channel that is never destroyed holds combat forever.
    bool ignore_live_ = false;
    bool step_due_ = false;
    int log_key_ = -1;
};

}  // namespace poe::sim
