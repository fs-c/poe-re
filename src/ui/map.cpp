#include "ui/ui.hpp"
#include "ui/widgets.hpp"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <memory>
#include <vector>

namespace poe::ui {
namespace {

constexpr float kZoomMin = 0.15f;
constexpr float kZoomMax = 24.0f;

ImU32 poi_color(MapPoiKind kind) {
    switch (kind) {
        case MapPoiKind::Exit:
            return IM_COL32(220, 80, 220, 255);
        case MapPoiKind::Strongbox:
            return IM_COL32(230, 180, 50, 255);
        case MapPoiKind::Shrine:
            return IM_COL32(80, 220, 160, 255);
        case MapPoiKind::Stash:
            return IM_COL32(196, 150, 90, 255);
        case MapPoiKind::Boss:
            return IM_COL32(255, 255, 255, 255);
        case MapPoiKind::League:
            return IM_COL32(120, 170, 255, 255);
        case MapPoiKind::Chest:
            return IM_COL32(210, 190, 130, 255);
        case MapPoiKind::Deepwater:
            return IM_COL32(60, 190, 200, 255);
        case MapPoiKind::Heist:
            return IM_COL32(200, 120, 70, 255);
        case MapPoiKind::Essence:
            return IM_COL32(150, 110, 230, 255);
    }
    return IM_COL32(120, 170, 255, 255);
}

// Auto-play state along the bottom of the map. Returns its height.
float draw_status(const sim::ExploreSnapshot& explore,
                  const sim::PilotSnapshot& pilot, float op) {
    char state[128];
    ImU32 color = IM_COL32(150, 150, 150, 255);
    if (explore.running && explore.manual_left_s > 0.0f) {
        std::snprintf(state, sizeof(state), "manual · resumes in %.1fs",
                      explore.manual_left_s);
        color = IM_COL32(120, 200, 240, 255);
    } else if (explore.running && pilot.mode != sim::PilotMode::Route) {
        std::snprintf(state, sizeof(state), "%s%s%s", sim::pilot_mode_name(pilot.mode),
                      pilot.note.empty() ? "" : " · ", pilot.note.c_str());
        color = IM_COL32(240, 110, 90, 255);
    } else if (explore.running) {
        std::snprintf(state, sizeof(state), "%s · %s", explore.note.c_str(),
                      pilot.note.c_str());
        color = IM_COL32(255, 210, 70, 255);
    } else if (explore.done) {
        std::snprintf(state, sizeof(state), "explored");
        color = IM_COL32(120, 220, 120, 255);
    } else {
        std::snprintf(state, sizeof(state), "auto-play off · F9%s%s",
                      explore.note.empty() ? "" : " · ", explore.note.c_str());
    }
    char progress[96] = "";
    int n = 0;
    const auto amount = [](float v, char* out, std::size_t size) {
        std::snprintf(out, size, v >= 1000.0f ? "%.1fk" : "%.0f",
                      v >= 1000.0f ? v / 1000.0f : v);
    };
    if (explore.running) {
        // Damage dealt to the focus now, the average learned from kills, and
        // what comes in.
        char now_dps[16];
        char avg_dps[16];
        amount(pilot.focus ? pilot.focus->dps : 0.0f, now_dps, sizeof(now_dps));
        amount(pilot.dps, avg_dps, sizeof(avg_dps));
        n += std::snprintf(progress, sizeof(progress), "dps %s (avg %s) · hit %.0f%%/s · ",
                           now_dps, avg_dps, pilot.danger * 100.0f);
    }
    if (const int seen = explore.covered + explore.open_left; seen > 0) {
        if (explore.stop_current > 0) {
            std::snprintf(progress + n, sizeof(progress) - static_cast<std::size_t>(n),
                          "stop %d/%d · %d%%", explore.stop_current, explore.stop_total,
                          explore.covered * 100 / seen);
        } else {
            std::snprintf(progress + n, sizeof(progress) - static_cast<std::size_t>(n),
                          "%d%%", explore.covered * 100 / seen);
        }
    }
    const ImVec2 pos = ImGui::GetWindowPos();
    const ImVec2 size = ImGui::GetWindowSize();
    const float h = ImGui::GetTextLineHeight() + 4.0f;
    const ImVec2 top(pos.x, pos.y + size.y - h);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(top, ImVec2(pos.x + size.x, pos.y + size.y),
                      IM_COL32(8, 8, 10, static_cast<int>(200 * op)));
    const float right = ImGui::CalcTextSize(progress).x;
    dl->PushClipRect(top, ImVec2(pos.x + size.x - right - 12.0f, pos.y + size.y), true);
    dl->AddText(ImVec2(top.x + 6.0f, top.y + 2.0f), color, state);
    dl->PopClipRect();
    dl->AddText(ImVec2(pos.x + size.x - right - 6.0f, top.y + 2.0f),
                IM_COL32(220, 220, 220, 230), progress);
    return h;
}

// Walkable terrain as axis-aligned rectangles of one nibble class, merged
// across rows. Built once per walk map and level, so a frame only culls and
// transforms them. Level L covers 2^L cells per block (min-pooled).
struct TerrainRect {
    std::int32_t x;
    std::int32_t y;
    std::int32_t w;
    std::int32_t h;
    std::uint8_t n;
};
constexpr int kMaxTerrainLevel = 5;

const std::vector<TerrainRect>& terrain_mesh(
    const std::shared_ptr<const WalkMap>& walk, int level) {
    static std::shared_ptr<const WalkMap> cached;
    static std::vector<TerrainRect> meshes[kMaxTerrainLevel + 1];
    static bool built[kMaxTerrainLevel + 1];
    if (cached != walk) {
        // The map is re-read periodically; only rebuild when it changed.
        if (!cached || cached->width != walk->width ||
            cached->height != walk->height || cached->packed != walk->packed) {
            for (int i = 0; i <= kMaxTerrainLevel; ++i) {
                built[i] = false;
                meshes[i].clear();
            }
        }
        cached = walk;
    }
    auto& mesh = meshes[level];
    if (built[level]) {
        return mesh;
    }
    built[level] = true;

    const int step = 1 << level;
    const int cols = (walk->width + step - 1) / step;
    const int rows = (walk->height + step - 1) / step;
    // Indices into mesh of the rectangles still growing from the row above.
    std::vector<std::size_t> open;
    std::vector<std::size_t> next;
    for (int cy = 0; cy < rows; ++cy) {
        next.clear();
        std::size_t o = 0;
        int cx = 0;
        while (cx < cols) {
            const auto block = [&](int bx) {
                std::uint8_t n = 15;
                const int x1 = (std::min)((bx + 1) * step, walk->width);
                const int y1 = (std::min)((cy + 1) * step, walk->height);
                for (int y = cy * step; y < y1; ++y) {
                    for (int x = bx * step; x < x1; ++x) {
                        n = (std::min)(n, walk->nibble(x, y));
                    }
                }
                return n;
            };
            const std::uint8_t n = block(cx);
            int end = cx + 1;
            while (end < cols && block(end) == n) {
                ++end;
            }
            if (n != 0) {
                while (o < open.size() && mesh[open[o]].x < cx * step) {
                    ++o;
                }
                if (o < open.size() && mesh[open[o]].x == cx * step &&
                    mesh[open[o]].w == (end - cx) * step && mesh[open[o]].n == n) {
                    mesh[open[o]].h += step;
                    next.push_back(open[o]);
                } else {
                    mesh.push_back({cx * step, cy * step, (end - cx) * step, step, n});
                    next.push_back(mesh.size() - 1);
                }
            }
            cx = end;
        }
        open.swap(next);
    }
    return mesh;
}

// Pan, zoom and display options, kept across frames and areas.
struct MapView {
    float center_x = 0.0f;
    float center_y = 0.0f;
    float zoom = 3.0f;
    // Zoom as a multiple of the zoom that fits the whole area. Carried
    // across areas so the same share of the map stays on screen.
    float zoom_rel = 0.0f;
    bool follow = true;
    bool coverage = true;
    // Tint the cover cells by the stop that sees them.
    bool areas = false;
    int seen_w = -1;
    int seen_h = -1;
    float canvas_w = 0.0f;
    float canvas_h = 0.0f;
};

// The map body: terrain, coverage, the tour, auto-play, monsters and POIs.
// Ctrl+Shift+click sends auto-play there.
void draw_body(const sim::FrameSnapshot& snap, sim::Sim& sim, const WalkMap& walk_map,
               const std::shared_ptr<const WalkMap>& walk, MapView& view,
               const View& opts, int terrain_a) {
    const auto& activity = snap.activity;
    const auto& explore = snap.explore;
    const auto& pilot = snap.pilot;
    const float op = opts.map_opacity;

    if (view.seen_w > 0 && view.seen_h > 0 &&
        (view.seen_w != walk_map.width || view.seen_h != walk_map.height)) {
        if (view.zoom_rel > 0.0f && view.canvas_w > 1.0f && view.canvas_h > 1.0f) {
            const float fit =
                (std::min)(view.canvas_w / static_cast<float>(walk_map.width),
                           view.canvas_h / static_cast<float>(walk_map.height));
            view.zoom = std::clamp(view.zoom_rel * fit, kZoomMin, kZoomMax);
        }
        if (!view.follow) {
            view.center_x *= static_cast<float>(walk_map.width) /
                             static_cast<float>(view.seen_w);
            view.center_y *= static_cast<float>(walk_map.height) /
                             static_cast<float>(view.seen_h);
        }
    }
    view.seen_w = walk_map.width;
    view.seen_h = walk_map.height;
    if (view.follow && activity.valid) {
        view.center_x = static_cast<float>(activity.pos.x) + 0.5f;
        view.center_y = static_cast<float>(activity.pos.y) + 0.5f;
    }

    // Screen-right and screen-up, as unit vectors in grid space. Yaw 0 looks
    // along +X+Y, a quarter turn past +X.
    float rx = 1.0f;
    float ry = 0.0f;
    float ux = 0.0f;
    float uy = 1.0f;
    if (opts.map_camera && snap.camera) {
        const float phi = snap.camera->yaw + 0.7853981633974483f;
        rx = std::sin(phi);
        ry = -std::cos(phi);
        ux = std::cos(phi);
        uy = std::sin(phi);
    }
    const auto view_to_grid = [&](float vx, float vy, float& gx, float& gy) {
        gx = vx * rx + vy * ux;
        gy = vx * ry + vy * uy;
    };

    const ImVec2 avail = ImGui::GetContentRegionAvail();
    const float view_w = (std::max)(avail.x, 32.0f);
    const float view_h = (std::max)(avail.y, 32.0f);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::SetNextItemAllowOverlap();
    ImGui::InvisibleButton("##mapview", ImVec2(view_w, view_h),
                           ImGuiButtonFlags_MouseButtonLeft |
                               ImGuiButtonFlags_MouseButtonRight);
    const bool hovered = ImGui::IsItemHovered();
    if (hovered && ImGui::GetIO().MouseWheel != 0.0f) {
        const bool zoom_out = ImGui::GetIO().MouseWheel < 0.0f;
        const float old = view.zoom;
        view.zoom = std::clamp(view.zoom * (zoom_out ? 1.0f / 1.15f : 1.15f),
                               kZoomMin, kZoomMax);
        // Following zooms about the player; otherwise about the mouse.
        if (!view.follow) {
            const ImVec2 mouse = ImGui::GetIO().MousePos;
            const float mx = mouse.x - (origin.x + view_w * 0.5f);
            const float my = (origin.y + view_h * 0.5f) - mouse.y;
            float dgx = 0.0f;
            float dgy = 0.0f;
            view_to_grid(mx / old - mx / view.zoom, my / old - my / view.zoom, dgx, dgy);
            view.center_x += dgx;
            view.center_y += dgy;
        }
    }
    if (hovered && ImGui::GetIO().KeyShift && ImGui::IsMouseClicked(ImGuiMouseButton_Left)) {
        const ImVec2 mouse = ImGui::GetIO().MousePos;
        float dgx = 0.0f;
        float dgy = 0.0f;
        view_to_grid((mouse.x - (origin.x + view_w * 0.5f)) / view.zoom,
                     ((origin.y + view_h * 0.5f) - mouse.y) / view.zoom, dgx, dgy);
        sim.go_to({static_cast<int>(std::floor(view.center_x + dgx)),
                   static_cast<int>(std::floor(view.center_y + dgy))});
    }
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
        const ImVec2 delta = ImGui::GetIO().MouseDelta;
        float dgx = 0.0f;
        float dgy = 0.0f;
        view_to_grid(delta.x / view.zoom, -delta.y / view.zoom, dgx, dgy);
        view.center_x -= dgx;
        view.center_y -= dgy;
        view.follow = false;
    }
    if (ImGui::IsItemActive() && ImGui::IsMouseDragging(ImGuiMouseButton_Right)) {
        ImVec2 pos = ImGui::GetWindowPos();
        pos.x += ImGui::GetIO().MouseDelta.x;
        pos.y += ImGui::GetIO().MouseDelta.y;
        ImGui::SetWindowPos(pos);
    }
    if (const float fit = (std::min)(view_w / static_cast<float>(walk_map.width),
                                     view_h / static_cast<float>(walk_map.height));
        fit > 0.0f) {
        // Start out seeing the whole map wherever the player stands in it.
        if (view.zoom_rel <= 0.0f) {
            view.zoom = std::clamp(fit * 0.5f, kZoomMin, kZoomMax);
        }
        view.zoom_rel = view.zoom / fit;
    }
    view.canvas_w = view_w;
    view.canvas_h = view_h;

    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->PushClipRect(origin, ImVec2(origin.x + view_w, origin.y + view_h), true);
    dl->AddRectFilled(origin, ImVec2(origin.x + view_w, origin.y + view_h),
                      IM_COL32(12, 12, 14, terrain_a));

    // The grid rectangle in view, for culling.
    const float half_w = view_w * 0.5f;
    const float half_h = view_h * 0.5f;
    float min_gx = view.center_x;
    float max_gx = view.center_x;
    float min_gy = view.center_y;
    float max_gy = view.center_y;
    for (const float sx : {-1.0f, 1.0f}) {
        for (const float sy : {-1.0f, 1.0f}) {
            float dx = 0.0f;
            float dy = 0.0f;
            view_to_grid(sx * half_w / view.zoom, sy * half_h / view.zoom, dx, dy);
            min_gx = (std::min)(min_gx, view.center_x + dx);
            max_gx = (std::max)(max_gx, view.center_x + dx);
            min_gy = (std::min)(min_gy, view.center_y + dy);
            max_gy = (std::max)(max_gy, view.center_y + dy);
        }
    }
    const int x_first = static_cast<int>(std::floor(min_gx)) - 1;
    const int x_last = static_cast<int>(std::ceil(max_gx)) + 1;
    const int y_first = static_cast<int>(std::floor(min_gy)) - 1;
    const int y_last = static_cast<int>(std::ceil(max_gy)) + 1;

    const auto to_screen = [&](float gx, float gy) {
        const float dx = gx - view.center_x;
        const float dy = gy - view.center_y;
        return ImVec2(origin.x + half_w + (dx * rx + dy * ry) * view.zoom,
                      origin.y + half_h - (dx * ux + dy * uy) * view.zoom);
    };
    const auto centre = [&](GridPoint p) {
        return to_screen(static_cast<float>(p.x) + 0.5f, static_cast<float>(p.y) + 0.5f);
    };
    const auto quad = [&](float x0, float y0, float x1, float y1, ImU32 color) {
        dl->AddQuadFilled(to_screen(x0, y1), to_screen(x1, y1), to_screen(x1, y0),
                          to_screen(x0, y0), color);
    };

    // Coarsest level whose blocks are still at least a pixel wide.
    int level = 0;
    while (level < kMaxTerrainLevel &&
           static_cast<float>(2 << level) * view.zoom <= 2.0f) {
        ++level;
    }
    for (const TerrainRect& r : terrain_mesh(walk, level)) {
        if (r.x + r.w < x_first || r.x > x_last || r.y + r.h < y_first || r.y > y_last) {
            continue;
        }
        const int g = (std::min)(42 + static_cast<int>(r.n) * 8, 160);
        quad(static_cast<float>(r.x), static_cast<float>(r.y),
             static_cast<float>(r.x + r.w), static_cast<float>(r.y + r.h),
             IM_COL32(28, g, 36, terrain_a));
    }

    if (view.coverage && explore.cover_w > 0) {
        // One quad per run of cover cells of the same state (and owner while
        // showing areas).
        constexpr int kCell = sim::kCoverBlock;
        const int cx0 = (std::max)(0, x_first / kCell);
        const int cx1 = (std::min)(explore.cover_w - 1, x_last / kCell);
        const int cy0 = (std::max)(0, y_first / kCell);
        const int cy1 = (std::min)(explore.cover_h - 1, y_last / kCell);
        const auto key_of = [&](int cx, int cy) -> std::uint32_t {
            const auto i = static_cast<std::size_t>(cy * explore.cover_w + cx);
            return (view.areas ? std::uint32_t{explore.owner[i]} : 0u) << 8 |
                   explore.cover[i];
        };
        const auto color_of = [&](std::uint32_t key) -> ImU32 {
            const auto state = static_cast<sim::CoverState>(key & 0xFF);
            if (const std::uint32_t owner = key >> 8;
                owner != 0 && state != sim::CoverState::None) {
                // Golden-ratio hues keep neighbouring stops apart. Seen cells
                // are fainter than ones still to visit.
                float r = 0.0f;
                float g = 0.0f;
                float b = 0.0f;
                ImGui::ColorConvertHSVtoRGB(
                    std::fmod(static_cast<float>(owner) * 0.618034f, 1.0f), 0.65f,
                    1.0f, r, g, b);
                const float a = state == sim::CoverState::Open ? 120.0f : 55.0f;
                return IM_COL32(static_cast<int>(r * 255), static_cast<int>(g * 255),
                                static_cast<int>(b * 255), static_cast<int>(a * op));
            }
            switch (state) {
                case sim::CoverState::Open:
                    return IM_COL32(230, 140, 50, static_cast<int>(90 * op));
                case sim::CoverState::Covered:
                    return IM_COL32(70, 130, 210, static_cast<int>(60 * op));
                case sim::CoverState::Skipped:
                    return IM_COL32(220, 50, 50, static_cast<int>(110 * op));
                default:
                    return 0;
            }
        };
        for (int cy = cy0; cx0 <= cx1 && cy <= cy1; ++cy) {
            int run_x = cx0;
            std::uint32_t run = key_of(cx0, cy);
            for (int cx = cx0 + 1; cx <= cx1 + 1; ++cx) {
                const std::uint32_t key = cx <= cx1 ? key_of(cx, cy) : ~0u;
                if (key == run) {
                    continue;
                }
                if (const ImU32 color = color_of(run); color != 0) {
                    quad(static_cast<float>(run_x * kCell),
                         static_cast<float>(cy * kCell), static_cast<float>(cx * kCell),
                         static_cast<float>((cy + 1) * kCell), color);
                }
                run_x = cx;
                run = key;
            }
        }
    }

    {
        // The tour in its walking order: pending stops numbered and joined
        // from the end of the current leg; finished ones dim (reached green,
        // seen on the way grey, given up red).
        const float r = (std::max)(view.zoom * 3.0f, 3.0f);
        std::vector<ImVec2> order;
        int last_number = -1;
        if (!explore.path.empty()) {
            order.push_back(centre(explore.path.back()));
        }
        for (const auto& stop : explore.stops) {
            const ImVec2 at = centre(stop.at);
            switch (stop.state) {
                case sim::StopState::Pending: {
                    const bool current = stop.number == explore.stop_current;
                    if (!current || order.empty()) {
                        // The planned walk from the stop before, when that is
                        // still ahead; straight from wherever else.
                        if (!order.empty() && stop.number == last_number + 1) {
                            for (const auto& p : stop.link) {
                                order.push_back(centre(p));
                            }
                        }
                        order.push_back(at);
                    }
                    last_number = stop.number;
                    const ImU32 col = current ? IM_COL32(255, 235, 120, 255)
                                              : IM_COL32(255, 210, 70, 170);
                    dl->AddCircle(at, r, col, 12, current ? 2.0f : 1.0f);
                    char label[16];
                    std::snprintf(label, sizeof(label), "%d", stop.number);
                    dl->AddText(ImVec2(at.x + r + 2.0f, at.y - r - 2.0f),
                                current ? IM_COL32(255, 245, 170, 255)
                                        : IM_COL32(255, 210, 70, 200),
                                label);
                    break;
                }
                case sim::StopState::Reached:
                    dl->AddCircleFilled(at, r * 0.5f, IM_COL32(120, 220, 120, 120));
                    break;
                case sim::StopState::Passed:
                    dl->AddCircleFilled(at, r * 0.5f, IM_COL32(150, 150, 150, 110));
                    break;
                case sim::StopState::Skipped:
                    dl->AddCircleFilled(at, r * 0.5f, IM_COL32(230, 60, 60, 170));
                    break;
            }
        }
        if (order.size() >= 2) {
            dl->AddPolyline(order.data(), static_cast<int>(order.size()),
                            IM_COL32(255, 210, 70, 70), ImDrawFlags_None, 1.0f);
        }
    }
    if (explore.path.size() >= 2) {
        std::vector<ImVec2> line;
        line.reserve(explore.path.size());
        for (const auto& p : explore.path) {
            line.push_back(centre(p));
        }
        dl->AddPolyline(line.data(), static_cast<int>(line.size()),
                        IM_COL32(255, 210, 70, 230), ImDrawFlags_None, 2.0f);
    }

    if (explore.destination) {
        // Where auto-play is going instead of exploring.
        const ImVec2 at = centre(*explore.destination);
        const float r = (std::max)(view.zoom * 4.0f, 6.0f);
        const ImU32 color = IM_COL32(255, 120, 230, 255);
        dl->AddLine(ImVec2(at.x - r, at.y - r), ImVec2(at.x + r, at.y + r), color, 2.0f);
        dl->AddLine(ImVec2(at.x - r, at.y + r), ImVec2(at.x + r, at.y - r), color, 2.0f);
    }

    const ImVec2 me = centre(activity.pos);
    if (opts.cell_grid && activity.valid && view.zoom >= 4.0f) {
        const float x0 = static_cast<float>(activity.pos.x - kCellGridHalf);
        const float y0 = static_cast<float>(activity.pos.y - kCellGridHalf);
        const float n = static_cast<float>(2 * kCellGridHalf + 1);
        const ImU32 color = IM_COL32(255, 255, 255, 110);
        for (int i = 0; i <= 2 * kCellGridHalf + 1; ++i) {
            const float f = static_cast<float>(i);
            dl->AddLine(to_screen(x0 + f, y0), to_screen(x0 + f, y0 + n), color);
            dl->AddLine(to_screen(x0, y0 + f), to_screen(x0 + n, y0 + f), color);
        }
        const float px = static_cast<float>(activity.pos.x);
        const float py = static_cast<float>(activity.pos.y);
        dl->AddQuadFilled(to_screen(px, py), to_screen(px + 1, py), to_screen(px + 1, py + 1),
                          to_screen(px, py + 1), IM_COL32(255, 255, 255, 60));
    }
    if (activity.valid) {
        if (pilot.has_aim) {
            const ImU32 color = aim_color(pilot.mode);
            dl->AddLine(me, centre(pilot.aim), color, 2.0f);
            dl->AddCircle(centre(pilot.aim), (std::max)(view.zoom * 1.2f, 4.0f), color,
                          16, 1.5f);
        }
        if (explore.running && pilot.range > 0.0f) {
            // Attack range, green when an attack could go out.
            dl->AddCircle(me, pilot.range * view.zoom,
                          pilot.attack_ready ? IM_COL32(120, 220, 120, 90)
                                             : IM_COL32(220, 120, 120, 70),
                          48, 1.0f);
        }
        // What the client knows of (and exploring counts as seen), and where
        // its entities are awake. Squares about the player, in cells.
        const auto square = [&](int half, ImU32 color) {
            const GridPoint p = activity.pos;
            dl->AddQuad(to_screen(static_cast<float>(p.x - half), static_cast<float>(p.y - half)),
                        to_screen(static_cast<float>(p.x + half), static_cast<float>(p.y - half)),
                        to_screen(static_cast<float>(p.x + half), static_cast<float>(p.y + half)),
                        to_screen(static_cast<float>(p.x - half), static_cast<float>(p.y + half)),
                        color, 1.0f);
        };
        square(kKnownRange, IM_COL32(70, 130, 210, 110));
        square(kAwakeRange, IM_COL32(110, 150, 240, 60));
    }
    for (const auto& t : pilot.tracks) {
        if (t.policy != sim::TargetPolicy::Ignore) {
            dl->AddCircle(centre(t.at), (std::max)(view.zoom * 1.6f, 5.0f),
                          track_color(t, 200), 12, 1.0f);
        }
    }
    if (pilot.focus) {
        if (activity.valid) {
            dl->AddLine(me, centre(pilot.focus->at), IM_COL32(240, 60, 60, 120), 1.0f);
        }
        dl->AddCircle(centre(pilot.focus->at), (std::max)(view.zoom * 2.5f, 7.0f),
                      IM_COL32(240, 60, 60, 255), 20, 2.0f);
    }
    // What else is on offer (loot, chests): a diamond, filled for the chosen.
    const auto& decision = pilot.decision;
    for (std::size_t i = 0; i < decision.tasks.size(); ++i) {
        const auto& t = decision.tasks[i];
        if (t.key.kind != sim::TaskKind::Loot && t.key.kind != sim::TaskKind::Activate &&
            t.key.kind != sim::TaskKind::Guard) {
            continue;
        }
        const ImVec2 c = centre(t.at);
        const float r = (std::max)(view.zoom * 1.8f, 5.0f);
        const ImU32 color = t.why_not != nullptr ? IM_COL32(150, 150, 150, 140)
                                                 : IM_COL32(120, 220, 255, 220);
        if (static_cast<int>(i) == decision.chosen) {
            dl->AddQuadFilled(ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y),
                              ImVec2(c.x, c.y + r), ImVec2(c.x - r, c.y), color);
        } else {
            dl->AddQuad(ImVec2(c.x, c.y - r), ImVec2(c.x + r, c.y), ImVec2(c.x, c.y + r),
                        ImVec2(c.x - r, c.y), color, 1.5f);
        }
    }

    const float mark = (std::max)(view.zoom * 0.65f, 2.0f);
    for (const auto& m : activity.monsters) {
        // Asleep: as last seen, about once a second.
        if (m.asleep) {
            dl->AddCircle(centre(m.at), mark, rarity_color(m.rarity), 8, 1.0f);
        } else {
            dl->AddCircleFilled(centre(m.at), mark, rarity_color(m.rarity));
        }
    }
    // Doors: the walk grid has them all open, so the route goes through.
    const float door_r = (std::max)(mark * 1.2f, 3.0f);
    for (const auto& door : activity.doors) {
        const ImVec2 p = centre(door.at);
        const ImVec2 a(p.x - door_r, p.y - door_r);
        const ImVec2 b(p.x + door_r, p.y + door_r);
        if (door.closed) {
            dl->AddRectFilled(a, b, IM_COL32(230, 170, 60, 255));
        } else {
            dl->AddRect(a, b, IM_COL32(230, 170, 60, 110));
        }
    }
    const MapPoi* hover = nullptr;
    float hover_d = 14.0f * 14.0f;
    const ImVec2 mouse = ImGui::GetIO().MousePos;
    for (const auto& poi : activity.pois) {
        const bool boss = poi.kind == MapPoiKind::Boss;
        const float r = boss ? (std::max)(mark * 1.35f, 3.5f) : (std::max)(mark, 2.5f);
        const ImVec2 p = centre(poi.at);
        // An opened chest or finished essence is spent.
        const bool spent = activatable(poi.kind) && (poi.opened || !poi.targetable);
        dl->AddCircleFilled(p, r, spent ? IM_COL32(110, 110, 110, 160) : poi_color(poi.kind));
        if (boss) {
            dl->AddCircle(p, r + 1.5f, poi_color(poi.kind), 16, 1.5f);
        }
        const float d = (p.x - mouse.x) * (p.x - mouse.x) + (p.y - mouse.y) * (p.y - mouse.y);
        if (hovered && d < hover_d) {
            hover_d = d;
            hover = &poi;
        }
    }
    if (activity.valid) {
        dl->AddCircleFilled(me, (std::max)(view.zoom * 0.9f, 3.0f),
                            IM_COL32(120, 200, 230, 255));
    }
    dl->PopClipRect();
    if (hover != nullptr) {
        ImGui::SetTooltip("%s", poi_name(hover->kind));
    }
}

void draw_menu(const WalkMap* walk, const sim::FrameSnapshot& snap, MapView& view,
               View& opts, bool ctrl) {
    const ImVec2 frame = ImGui::GetWindowPos();
    ImGui::SetCursorScreenPos(ImVec2(frame.x + 6.0f, frame.y + 6.0f));
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.05f, 0.06f, 0.07f, ctrl ? 0.92f : 0.45f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.16f, 0.18f, 0.20f, 0.95f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.24f, 0.26f, 0.30f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.94f, 0.94f, 0.94f, ctrl ? 1.0f : 0.75f));
    if (ImGui::SmallButton("menu")) {
        ImGui::OpenPopup("map_options");
    }
    ImGui::PopStyleColor(4);
    tooltip("Hold Ctrl, then click");
    if (!ImGui::BeginPopup("map_options")) {
        return;
    }
    ImGui::TextDisabled("Hold Ctrl to pan, zoom, and open this menu; Ctrl+Shift+click to go there");
    if (ImGui::Button("Fit") && walk != nullptr) {
        view.follow = false;
        view.zoom = std::clamp(
            (std::min)((std::max)(view.canvas_w, 64.0f) / static_cast<float>(walk->width),
                       (std::max)(view.canvas_h, 64.0f) / static_cast<float>(walk->height)),
            kZoomMin, kZoomMax);
        view.center_x = static_cast<float>(walk->width) * 0.5f;
        view.center_y = static_cast<float>(walk->height) * 0.5f;
    }
    ImGui::SameLine();
    if (ImGui::Button("Center")) {
        view.follow = true;
    }
    ImGui::Checkbox("follow", &view.follow);
    ImGui::SameLine();
    ImGui::Checkbox("coverage", &view.coverage);
    ImGui::SameLine();
    ImGui::Checkbox("areas", &view.areas);
    tooltip("colour coverage by the stop that sees each cell");
    ImGui::SameLine();
    if (ImGui::Checkbox("camera", &opts.map_camera)) {
        mark_settings_dirty();
    }
    tooltip("rotate to match the game camera");
    ImGui::SetNextItemWidth(220.0f);
    ImGui::SliderFloat("##zoom", &view.zoom, kZoomMin, kZoomMax, "zoom %.2f",
                       ImGuiSliderFlags_Logarithmic);
    ImGui::SetNextItemWidth(220.0f);
    if (percent_slider("##opacity", &opts.map_opacity, {0.2f, 1.0f}, "opacity %.0f%%")) {
        mark_settings_dirty();
    }
    if (walk != nullptr) {
        ImGui::TextDisabled("%d×%d tiles · %zu pois · %zu monsters",
                            walk->tile_cols, walk->tile_rows, snap.activity.pois.size(),
                            snap.activity.monsters.size());
    }
    for (const auto kind : {MapPoiKind::Exit, MapPoiKind::Strongbox, MapPoiKind::Shrine,
                            MapPoiKind::Stash, MapPoiKind::Boss, MapPoiKind::League,
                            MapPoiKind::Chest, MapPoiKind::Deepwater, MapPoiKind::Heist,
                            MapPoiKind::Essence}) {
        if (kind != MapPoiKind::Exit) {
            ImGui::SameLine();
        }
        ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(poi_color(kind)), "%s",
                           poi_name(kind));
    }
    ImGui::EndPopup();
}

}  // namespace

void draw_map(const sim::FrameSnapshot& snap, sim::Sim& sim, View& opts) {
    static MapView view;
    const float op = std::clamp(opts.map_opacity, 0.2f, 1.0f);
    const int terrain_a = std::clamp(static_cast<int>(op * 255.0f + 0.5f), 0, 255);
    const bool ctrl = ImGui::GetIO().KeyCtrl;
    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowSize(ImVec2(300.0f, 300.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2((std::max)(display.x - 320.0f, 20.0f), 20.0f),
                            ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(
        ImVec2(160.0f, 160.0f),
        ImVec2((std::max)(display.x, 160.0f), (std::max)(display.y, 160.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.62f, 0.70f, 0.62f, op));
    ImGuiWindowFlags flags =
        ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoScrollbar |
        ImGuiWindowFlags_NoScrollWithMouse | ImGuiWindowFlags_NoCollapse |
        ImGuiWindowFlags_NoBackground | ImGuiWindowFlags_NoFocusOnAppearing |
        ImGuiWindowFlags_NoNav;
    // Clicks pass through unless Ctrl is held. The options popup is its own
    // window, so it still takes input after it is opened.
    if (!ctrl) {
        flags |= ImGuiWindowFlags_NoInputs;
    }
    const bool open = ImGui::Begin("Map", nullptr, flags);
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();
    if (!open) {
        ImGui::End();
        return;
    }

    const auto& walk = snap.activity.walk;
    if (walk && walk->width > 0 && walk->height > 0) {
        draw_body(snap, sim, *walk, walk, view, opts, terrain_a);
    } else {
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        ImGui::InvisibleButton("##mapempty", ImVec2((std::max)(avail.x, 32.0f),
                                                    (std::max)(avail.y, 32.0f)));
        ImGui::GetWindowDrawList()->AddRectFilled(
            origin, ImVec2(origin.x + avail.x, origin.y + avail.y),
            IM_COL32(12, 12, 14, terrain_a));
        ImGui::GetWindowDrawList()->AddText(ImVec2(origin.x + 8.0f, origin.y + 28.0f),
                                            IM_COL32(220, 220, 220, 230),
                                            "walk grid unreadable");
    }

    const float status_h = draw_status(snap.explore, snap.pilot, op);
    if (ctrl && ImGui::IsWindowHovered()) {
        const ImVec2 pos = ImGui::GetWindowPos();
        const ImVec2 size = ImGui::GetWindowSize();
        const char* hint = "drag pan    right-drag move    wheel zoom    shift-click go";
        const ImVec2 text(pos.x + 8.0f, pos.y + size.y - status_h - 18.0f);
        const ImVec2 ts = ImGui::CalcTextSize(hint);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(ImVec2(text.x - 4.0f, text.y - 1.0f),
                          ImVec2(text.x + ts.x + 4.0f, text.y + ts.y + 1.0f),
                          IM_COL32(8, 8, 10, 170));
        dl->AddText(text, IM_COL32(235, 235, 235, 230), hint);
    }
    draw_menu(walk ? walk.get() : nullptr, snap, view, opts, ctrl);
    ImGui::End();
}

}  // namespace poe::ui
