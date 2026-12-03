#pragma once

#include "game/buffs.hpp"
#include "game/game.hpp"
#include "game/handle.hpp"
#include "game/stats.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace poe {

struct SkillSnapshot {
    std::uintptr_t address = 0;
    std::uintptr_t control = 0;  // shared_ptr control block
    std::int16_t id = 0;         // SkillId; 0x2909 is Move
    std::uint16_t key = 0;       // Skill+0x40, what UseSkillAtTarget takes
    std::string id_name;         // ActiveSkills Id
    std::string name;            // displayed name, else the Id
    int bound_slot = -1;         // 0..12 on the skill bar
    std::uint32_t action_index = 0;
    bool granted = false;
    bool suppressed = false;  // granted but switched off (weapon, stats)
    // ActiveSkillType classes. A blink teleports (Frostblink); travel moves
    // along the ground (Shield Charge). A blink skill is not also travel.
    bool aura = false;  // reserves; on until cancelled, a cast toggles it
    bool warcry = false;
    bool travel = false;
    bool blink = false;
    // The skill's buff on the player. For a warcry it is the exert count.
    bool effect_active = false;
    bool effect_exerts = false;
    float effect_remaining = 0.0f;
    float effect_duration = 0.0f;
    std::uint16_t effect_charges = 0;
    std::uintptr_t effect_buff = 0;
    // All uses spent, and the use recharging longest.
    bool on_cooldown = false;
    float cooldown_base = 0.0f;  // seconds per use, 0 without a cooldown
    float cooldown_remaining = 0.0f;
    float cooldown_duration = 0.0f;
    // Its stats, as the tooltip shows them; zero until the ids are known.
    StatValues stats;

    // The game would take it now.
    [[nodiscard]] bool ready() const {
        return granted && !suppressed && !on_cooldown && control != 0;
    }
};

struct SkillsSnapshot {
    // Actor CurrentAction: its SkillId, and whether it is a skill being used
    // (UsingAbility, not Move). That stays set until the action is destroyed,
    // which is the full attack, not one tick.
    std::uintptr_t current_action = 0;
    std::int16_t current_skill_id = 0;
    bool using_skill = false;
    // Animated clip while using_skill. Zero when the component has no clip.
    float anim_elapsed = 0.0f;
    float anim_duration = 0.0f;
    std::vector<SkillSnapshot> skills;  // the bound skill bar
    // The game's lockout after a movement skill ends (the player's buff
    // instant_movement_skill_delay, ~0.5s after a leap): seconds left, and its
    // full length. A movement skill cast meanwhile is held until it ends,
    // while the character walks on toward where it was aimed.
    float move_lockout = 0.0f;
    float move_lockout_max = 0.0f;
    // The player's stats (Stats component), which the skills and moving are
    // figured with; zero until the ids are known.
    StatValues player_stats;
    // The granted skill behind the detonate button above the skill bar
    // (SkillId 0xC429). `armed` is Actor+0x219 bit 0x8: mines are deployed.
    // `button` is armed and the skill ready, which is when the game shows it.
    struct DetonateMines {
        bool granted = false;
        bool armed = false;
        bool button = false;
        std::uintptr_t skill = 0;
        std::uintptr_t control = 0;
    } detonate;

    // Skill+0x40 key of the bound Move skill, 0 when Move is not bound.
    [[nodiscard]] std::uint16_t move_key() const;
    // The bound skill with this ActiveSkills Id (not Move), or null.
    [[nodiscard]] const SkillSnapshot* find(std::string_view id_name) const;
};

std::optional<SkillsSnapshot> read_skills(const Game& game,
                                          const GameObjectHandle& player,
                                          std::uintptr_t ingame_state,
                                          const BuffsSnapshot* buffs,
                                          const StatIds& stat_ids);

}  // namespace poe
