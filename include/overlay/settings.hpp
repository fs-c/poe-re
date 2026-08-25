#pragma once

namespace poe::overlay {

class Hud;

const char* imgui_ini_path();
void install_settings(Hud& hud, bool* visible);
void mark_settings_dirty();

}  // namespace poe::overlay
