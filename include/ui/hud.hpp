#pragma once

#include "sim/sim.hpp"
#include "sim/snapshot.hpp"

#include <cstdint>
#include <functional>

namespace poe::ui {

struct SkillUseRequest {
    std::uintptr_t skill = 0;
    std::uintptr_t control = 0;
    std::uint32_t action_index = 0;
};

struct HudCallbacks {
    std::function<void(int)> use_flask;
    std::function<void(SkillUseRequest)> use_skill;
    std::function<void()> open_pause;
};

void draw(const sim::FrameSnapshot& snap, sim::Sim& sim, const HudCallbacks& cb);

// Standalone area map. Mouse input is ignored unless Ctrl is held, so the
// window can stay up while playing. The options popup captures clicks itself.
void draw_map(const sim::FrameSnapshot& snap, float* opacity,
              bool* align_camera);

}  // namespace poe::ui
