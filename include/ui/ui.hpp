#pragma once

#include "sim/sim.hpp"
#include "sim/snapshot.hpp"

#include <optional>

// ImGui drawing, on the Present thread. It draws the Sim's snapshot and asks
// the Sim to act; it does not read the game.

namespace poe::ui {

// Which windows are up, saved with the settings.
struct View {
    bool panel = true;  // F10
    bool map = false;   // F11
    bool world = true;  // auto-play drawn into the game scene
    float map_opacity = 0.6f;
    bool map_camera = false;  // the map turns with the game camera
    bool cell_grid = false;   // location cells outlined around the player, to see their size
};

// The cell grid is this many cells to each side of the player's cell.
inline constexpr int kCellGridHalf = 5;

// The main window: flasks, skills, auto-play, settings, debug.
void draw_panel(const sim::FrameSnapshot& snap, sim::Sim& sim, View& view);

// The area map. Mouse input passes through to the game unless Ctrl is held,
// so it can stay up while playing. Ctrl+Shift+click sends auto-play there
// (Sim::go_to).
void draw_map(const sim::FrameSnapshot& snap, sim::Sim& sim, View& view);

// Auto-play state on the ground of the game scene, behind the other windows.
void draw_world(const sim::FrameSnapshot& snap, const View& view,
                const std::optional<sim::Sim::LiveView>& live);

// Loads and saves the Sim's config and the View in the ImGui ini
// (%APPDATA%\poe-re\imgui.ini). Call once after ImGui::CreateContext.
void install_settings(sim::Sim& sim, View& view);
void mark_settings_dirty();

}  // namespace poe::ui
