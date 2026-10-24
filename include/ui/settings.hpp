#pragma once

namespace poe::sim {
class Sim;
}

namespace poe::ui {

const char* imgui_ini_path();
void install_settings(sim::Sim& sim, bool* visible, bool* map_visible,
                      float* map_alpha, bool* map_camera, bool* world_overlay);
void mark_settings_dirty();

}  // namespace poe::ui
