#pragma once

#include "model/activity.hpp"
#include "model/buffs.hpp"
#include "model/flask.hpp"
#include "model/game_ui.hpp"
#include "model/player.hpp"
#include "model/skills.hpp"
#include "sim/explore.hpp"
#include "sim/pilot.hpp"
#include "sim/skill_auto.hpp"

#include <array>
#include <optional>
#include <string>
#include <vector>

namespace poe::sim {

// Milliseconds one tick spent, by part. The game waits for the tick, so a
// slow one is a frame dip.
struct TickTimes {
    float player = 0.0f;    // player, buffs, flasks, skills and their automation
    float activity = 0.0f;  // monsters, items, POIs, doors, walk grid
    float explore = 0.0f;
    float pilot = 0.0f;
    float publish = 0.0f;  // the route's snapshot and the event log
    float total = 0.0f;
    // The slowest total lately.
    float peak = 0.0f;
};

// What one tick read and decided, for the HUD.
struct FrameSnapshot {
    std::string status = "waiting for the game";
    // The player as read (its `life` is moved to `life`).
    std::optional<PlayerSnapshot> player;
    // Life, mana and ES, with the setting es_counts_against_mana applied.
    std::optional<LifeSnapshot> life;
    std::optional<CameraSnapshot> camera;
    // The game's own menus; unknown when unreadable.
    std::optional<GameUiSnapshot> game_ui;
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
    // The event log file being written, empty when none.
    std::string event_log;
    TickTimes times;
};

}  // namespace poe::sim
