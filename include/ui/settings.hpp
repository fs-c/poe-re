#pragma once

namespace poe::sim {
class Sim;
}

namespace poe::ui {

const char* imgui_ini_path();
void install_settings(sim::Sim& sim, bool* visible);
void mark_settings_dirty();

}  // namespace poe::ui
