#include "ui/ui.hpp"
#include "sim/beliefs.hpp"
#include "ui/widgets.hpp"

#include "imgui.h"

#include <cmath>
#include <cstdio>

namespace poe::ui {

void draw_world(const sim::FrameSnapshot& snap, const View& view,
                const std::optional<sim::Sim::LiveView>& live) {
    if (!live || !snap.activity.valid) {
        return;
    }
    const CameraSnapshot& cam = live->camera;
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();

    // Everything lies on the ground under the player: heights are not read.
    const auto ground = [&](float wx, float wy, ImVec2* out) {
        return cam.project(wx, wy, cam.ground_z, size.x, size.y, &out->x, &out->y);
    };
    const auto at_cell = [&](GridPoint p, ImVec2* out) {
        return ground(cell_world(p.x), cell_world(p.y), out);
    };
    const auto ring = [&](float cx, float cy, float cells, ImU32 color, float thickness) {
        constexpr int kSegments = 72;
        ImVec2 prev{};
        bool have_prev = false;
        for (int i = 0; i <= kSegments; ++i) {
            const float a = 6.2831853f * static_cast<float>(i) / kSegments;
            ImVec2 p{};
            const bool ok = ground(cx + std::cos(a) * cells * kCellWorld,
                                   cy + std::sin(a) * cells * kCellWorld, &p);
            if (ok && have_prev) {
                dl->AddLine(prev, p, color, thickness);
            }
            prev = p;
            have_prev = ok;
        }
    };

    if (view.cell_grid) {
        const GridPoint c = snap.activity.pos;
        const float lo_x = static_cast<float>(c.x - kCellGridHalf) * kCellWorld;
        const float lo_y = static_cast<float>(c.y - kCellGridHalf) * kCellWorld;
        const float span = static_cast<float>(2 * kCellGridHalf + 1) * kCellWorld;
        const auto line = [&](float ax, float ay, float bx, float by, ImU32 color) {
            ImVec2 a{};
            ImVec2 b{};
            if (ground(ax, ay, &a) && ground(bx, by, &b)) {
                dl->AddLine(a, b, color, 1.0f);
            }
        };
        const ImU32 color = IM_COL32(255, 255, 255, 110);
        for (int i = 0; i <= 2 * kCellGridHalf + 1; ++i) {
            const float f = static_cast<float>(i) * kCellWorld;
            line(lo_x + f, lo_y, lo_x + f, lo_y + span, color);
            line(lo_x, lo_y + f, lo_x + span, lo_y + f, color);
        }
        // The player's own cell.
        ImVec2 q[4];
        const float cx = static_cast<float>(c.x) * kCellWorld;
        const float cy = static_cast<float>(c.y) * kCellWorld;
        if (ground(cx, cy, &q[0]) && ground(cx + kCellWorld, cy, &q[1]) &&
            ground(cx + kCellWorld, cy + kCellWorld, &q[2]) &&
            ground(cx, cy + kCellWorld, &q[3])) {
            dl->AddQuadFilled(q[0], q[1], q[2], q[3], IM_COL32(255, 255, 255, 60));
        }
    }

    if (!view.world) {
        return;
    }

    const auto& pilot = snap.pilot;
    const float px = live->x;
    const float py = live->y;
    if (pilot.range > 0.0f) {
        ring(px, py, pilot.range,
             pilot.attack_ready ? IM_COL32(120, 220, 120, 170)
                                : IM_COL32(220, 120, 120, 140),
             1.5f);
    }
    // Where the client keeps entities awake: a square about the player.
    {
        constexpr int kSegments = 24;  // a side, so the edge stays on the ground
        const float h = static_cast<float>(sim::belief::kAwakeRange) * kCellWorld;
        const float corners[5][2] = {{-h, -h}, {h, -h}, {h, h}, {-h, h}, {-h, -h}};
        ImVec2 prev{};
        bool have_prev = false;
        for (int side = 0; side < 4; ++side) {
            for (int i = side == 0 ? 0 : 1; i <= kSegments; ++i) {
                const float f = static_cast<float>(i) / kSegments;
                const float x = corners[side][0] + (corners[side + 1][0] - corners[side][0]) * f;
                const float y = corners[side][1] + (corners[side + 1][1] - corners[side][1]) * f;
                ImVec2 p{};
                const bool ok = ground(px + x, py + y, &p);
                if (ok && have_prev) {
                    dl->AddLine(prev, p, IM_COL32(110, 150, 240, 90), 1.0f);
                }
                prev = p;
                have_prev = ok;
            }
        }
    }

    // The route ahead.
    ImVec2 prev{};
    bool have_prev = false;
    for (const auto& p : snap.explore.path) {
        ImVec2 at{};
        const bool ok = at_cell(p, &at);
        if (ok && have_prev) {
            dl->AddLine(prev, at, IM_COL32(255, 210, 70, 200), 2.0f);
        }
        prev = at;
        have_prev = ok;
    }

    // Tracked monsters, by the id the log uses. Ignored ones get only a dim id.
    const auto label = [&](GridPoint p, const char* text, ImU32 color) {
        ImVec2 at{};
        if (at_cell(p, &at)) {
            dl->AddText(ImVec2(at.x + 9.0f, at.y - 5.0f), IM_COL32(0, 0, 0, 200), text);
            dl->AddText(ImVec2(at.x + 8.0f, at.y - 6.0f), color, text);
        }
    };
    for (const auto& t : pilot.tracks) {
        char text[48];
        std::snprintf(text, sizeof(text), "#%d", t.id);
        if (t.policy == sim::TargetPolicy::Ignore) {
            label(t.at, text, IM_COL32(160, 160, 160, 150));
            continue;
        }
        if (pilot.focus && t.id == pilot.focus->id && pilot.focus->elapsed_s >= 0.0f) {
            if (pilot.focus->worth > 0.0f) {
                std::snprintf(text, sizeof(text), "#%d  %.1f/%.0fs", t.id,
                              pilot.focus->elapsed_s, pilot.focus->worth);
            } else {
                std::snprintf(text, sizeof(text), "#%d  %.1fs", t.id,
                              pilot.focus->elapsed_s);
            }
        }
        ring(cell_world(t.at.x), cell_world(t.at.y), 2.0f, track_color(t, 230), 2.0f);
        label(t.at, text, track_color(t, 230));
    }
    if (pilot.focus) {
        ring(cell_world(pilot.focus->at.x), cell_world(pilot.focus->at.y), 3.0f,
             IM_COL32(255, 255, 255, 255), 2.5f);
        ImVec2 from{};
        ImVec2 to{};
        if (ground(px, py, &from) && at_cell(pilot.focus->at, &to)) {
            dl->AddLine(from, to, IM_COL32(240, 60, 60, 120), 1.5f);
        }
    }
    if (ImVec2 aim{}; pilot.has_aim && at_cell(pilot.aim, &aim)) {
        dl->AddCircle(aim, 6.0f, aim_color(pilot.mode), 16, 2.0f);
    }
}

}  // namespace poe::ui
