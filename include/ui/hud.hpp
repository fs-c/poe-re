#pragma once

#include "sim/sim.hpp"
#include "sim/snapshot.hpp"

#include <functional>

namespace poe::ui {

struct HudCallbacks {
    std::function<void(int)> use_flask;
    std::function<void(SkillUse)> use_skill;
    std::function<void()> open_pause;
    bool* world_overlay = nullptr;
};

void draw(const sim::FrameSnapshot& snap, sim::Sim& sim, const HudCallbacks& cb);

// Standalone area map. Mouse input is ignored unless Ctrl is held, so the
// window can stay up while playing. The options popup captures clicks itself.
void draw_map(const sim::FrameSnapshot& snap, float* opacity,
              bool* align_camera);

// Auto-play state drawn into the game scene (rings on the ground, marks on
// monsters), behind the other windows. Does nothing without a camera.
void draw_world(const sim::FrameSnapshot& snap,
                const std::optional<sim::Sim::LiveView>& live);

}  // namespace poe::ui
