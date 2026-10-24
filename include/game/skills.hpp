#pragma once

#include "game/buffs.hpp"
#include "game/game.hpp"
#include "game/handle.hpp"

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace poe {

struct SkillSnapshot {
    std::uintptr_t address = 0;
    std::uintptr_t control = 0;
    std::int16_t id = 0;
    std::uint16_t flags = 0;
    std::string id_name;
    std::string name;
    int bound_slot = -1;  // 0..12 on the skill bar, else unbound
    std::uint32_t action_index = 0;
    bool usable = false;
    bool in_use = false;
    bool aura = false;
    bool aura_active = false;
    bool warcry = false;
    // Movement skills. Blink teleports (Frostblink); travel moves along the
    // ground (Shield Charge). A blink skill is not also travel.
    bool travel = false;
    bool blink = false;
    bool effect_active = false;
    bool effect_exerts = false;
    float effect_remaining = 0.0f;
    float effect_duration = 0.0f;
    std::uint16_t effect_charges = 0;
    std::uintptr_t effect_buff = 0;
    bool on_cooldown = false;
    // Seconds per use, from the cooldown record. 0 without one.
    float cooldown_base = 0.0f;
    float cooldown_remaining = 0.0f;
    float cooldown_duration = 0.0f;
};

struct SkillsSnapshot {
    std::uintptr_t actor = 0;
    std::uintptr_t bound_table = 0;
    // Actor CurrentAction: UsingAbility and not Move. Stays set until the
    // action is destroyed, which is the full attack, not one tick.
    bool using_skill = false;
    std::int16_t current_skill_id = 0;
    std::uintptr_t current_action = 0;
    std::uintptr_t current_skill = 0;
    // Animated clip while using_skill. Zero when the component has no clip.
    float anim_elapsed = 0.0f;
    float anim_duration = 0.0f;
    std::vector<SkillSnapshot> skills;
    // Skill+0x40 key of the bound Move skill, 0 when Move is not bound.
    [[nodiscard]] std::uint16_t move_key() const;
    // SkillId 0xC429 on the actor skill manager (not the bound bar).
    // `armed` is Actor+0x219 bit 0x8: mines are deployed. `button` is armed
    // and the skill is usable, which is when the game shows the icon.
    struct DetonateMines {
        bool granted = false;
        bool armed = false;
        bool button = false;
        std::uintptr_t skill = 0;
        std::uintptr_t control = 0;
        std::string name;
    } detonate;
};

std::optional<SkillsSnapshot> read_skills(const Game& game,
                                          const GameObjectHandle& player_handle,
                                          std::uintptr_t ingame_state,
                                          const BuffsSnapshot* buffs);

[[nodiscard]] bool skill_buff_names_related(std::string_view skill_id,
                                            std::string_view buff_name);

}  // namespace poe
