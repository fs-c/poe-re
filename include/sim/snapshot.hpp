#pragma once

#include "game/activity.hpp"
#include "game/buffs.hpp"
#include "game/flask.hpp"
#include "game/player.hpp"
#include "game/skills.hpp"
#include "sim/explore.hpp"
#include "sim/pilot.hpp"
#include "sim/skill_auto.hpp"

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace poe::sim {

// What one tick read and decided, for the HUD.
struct FrameSnapshot {
    std::string status = "waiting for the game";
    std::optional<PlayerSnapshot> player;
    std::optional<CameraSnapshot> camera;
    std::optional<BuffsSnapshot> buffs;
    std::optional<FlaskBarSnapshot> flasks;
    std::optional<SkillsSnapshot> skills;
    ActivitySnapshot activity;
    ExploreSnapshot explore;
    PilotSnapshot pilot;
    // What each flask slot's and bound skill's automation is doing.
    std::array<const char*, kFlaskSlots> flask_status{};
    std::vector<SkillStatus> skill_status;
    bool paused = false;
    std::string action_note;
    // The auto-play recording being written (Recorder), empty when none.
    std::string recording;
};

}  // namespace poe::sim
