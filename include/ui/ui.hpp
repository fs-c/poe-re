#pragma once

#include "app/sim.hpp"
#include "sim/snapshot.hpp"

#include <optional>

// ImGui drawing, on the Present thread. It draws the Sim's snapshot and asks
// the Sim to act; it does not read the game.

namespace poe::ui {

// Where the map is drawn: a window to place, or the whole screen about the
// player, under the other windows and click-through, like the game's own.
enum class MapLayout : int { Window, Overlay };
inline constexpr int kMapLayouts = 2;

// Which way the map is up: the grid's +Y; the game camera's up, turning with
// it; or as the game draws the ground (the camera's projection, flattened).
enum class MapTurn : int { North, Camera, Perspective };

// MapLook::zoom: multiples of the zoom that fits the whole area.
inline constexpr sim::Limits<float> kZoomFit{0.25f, 64.0f};

// How one layout draws the map. Opacities are 0 to 1, 0 leaves the layer out.
struct MapLook {
    MapTurn turn = MapTurn::North;
    // A multiple of the zoom that fits the whole area in the layout's space.
    float zoom = 0.5f;
    float backdrop = 0.6f;  // the dark ground behind everything
    float fill = 0.35f;     // walkable terrain, filled
    float outline = 0.9f;   // walls, outlined
};

// What the map shows, saved with the settings.
struct MapOptions {
    MapLayout layout = MapLayout::Window;
    MapLook looks[kMapLayouts] = {
        {MapTurn::North, 0.5f, 0.6f, 0.35f, 0.9f},
        {MapTurn::Perspective, 1.5f, 0.0f, 0.0f, 0.8f},
    };
    int outline_rgb = 0xA0C8F0;
    float outline_width = 1.5f;
    float marks = 1.0f;     // size of the player, monster and POI marks
    bool border = true;     // the window's frame
    bool status = true;     // the auto-play line
    bool coverage = true;   // what auto-play has seen and has still to see
    bool areas = false;     // coverage tinted by the stop that sees it
    bool route = true;      // the tour, the path ahead, the destination
    bool autoplay = true;   // aim, focus, tracked monsters, offered loot, attack range
    bool ranges = false;    // how far the client knows of and wakes entities
    bool monsters = true;
    bool pois = true;
    bool labels = true;     // POI names beside them (not chests)

    [[nodiscard]] MapLook& look() { return looks[static_cast<int>(layout)]; }
};

// Which windows are up, saved with the settings.
struct View {
    bool panel = true;  // F10
    bool map = false;   // F11; Shift+F11 switches its layout
    bool world = true;  // auto-play drawn into the game scene
    bool cell_grid = false;  // location cells outlined around the player, to see their size
    MapOptions map_opts;
};

// The cell grid is this many cells to each side of the player's cell.
inline constexpr int kCellGridHalf = 5;

// The main window: flasks, skills, auto-play, settings, debug.
void draw_panel(const sim::FrameSnapshot& snap, sim::Sim& sim, View& view);

// The map's ImGui windows, one per layout. Mouse input passes through them to
// the game unless Ctrl is held.
inline constexpr const char* kMapWindow = "Map";
inline constexpr const char* kMapOverlayWindow = "Map overlay";

// The area map, so it can stay up while playing; hidden while one of the
// game's menus is open (FrameSnapshot::game_ui), so their clicks reach them. With Ctrl held it pans and
// zooms, in either layout; Ctrl+Shift+click sends auto-play there (Sim::go_to).
void draw_map(const sim::FrameSnapshot& snap, sim::Sim& sim, View& view,
              const std::optional<sim::Sim::LiveView>& live);

// The panel's Map tab: whether and how the map is shown.
void map_tab(const sim::FrameSnapshot& snap, View& view);

// Auto-play state on the ground of the game scene, behind the other windows.
void draw_world(const sim::FrameSnapshot& snap, const View& view,
                const std::optional<sim::Sim::LiveView>& live);

// Loads and saves the Sim's config and the View in the ImGui ini
// (%APPDATA%\poe-re\imgui.ini). Call once after ImGui::CreateContext.
void install_settings(sim::Sim& sim, View& view);
// Once a frame: the ini is saved (ImGui's own timer) when what it would hold
// has changed.
void save_settings_when_changed();
// Every value of the View into its limits.
void sanitize(View& view);

}  // namespace poe::ui
