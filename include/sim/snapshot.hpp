#pragma once

#include "game/activity.hpp"
#include "game/buffs.hpp"
#include "game/flask.hpp"
#include "game/player.hpp"
#include "game/skills.hpp"
#include "sim/explore.hpp"
#include "sim/pilot.hpp"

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
    PilotSnapshot pilot;
    std::uintptr_t image_base = 0;
    std::optional<CameraSnapshot> camera;
    std::string status = "waiting for instance";
    std::string action_note;
    std::string skill_auto_note;
};

}  // namespace poe::sim
