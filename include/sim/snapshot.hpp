#pragma once

#include "game/activity.hpp"
#include "game/buffs.hpp"
#include "game/flask.hpp"
#include "game/player.hpp"
#include "game/skills.hpp"
#include "sim/combat.hpp"
#include "sim/explore.hpp"

#include <cstdint>
#include <optional>
#include <string>

namespace poe::sim {

struct FrameSnapshot {
    std::optional<PlayerSnapshot> player;
    std::optional<FlaskBarSnapshot> flasks;
    std::optional<BuffsSnapshot> buffs;
    std::optional<SkillsSnapshot> skills;
    ActivitySnapshot activity;
    ExploreSnapshot explore;
    CombatSnapshot combat;
    std::uintptr_t image_base = 0;
    // Gameplay camera yaw in radians. The built-in minimap treats
    // yaw + pi/4 as "up" (yaw 0 looks toward +X+Y).
    bool has_camera_yaw = false;
    float camera_yaw = 0.0f;
    std::string status = "waiting for instance";
    std::string action_note;
    std::string skill_auto_note;
};

}  // namespace poe::sim
