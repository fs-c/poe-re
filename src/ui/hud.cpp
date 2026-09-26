#include "ui/hud.hpp"
#include "ui/settings.hpp"

#include "game/offsets.hpp"
#include "game/skills.hpp"
#include "sim/sim.hpp"

#include "imgui.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace poe::ui {
namespace {

std::string utf8_from_wide(std::wstring_view wide) {
    if (wide.empty()) {
        return {};
    }
    const int bytes = WideCharToMultiByte(CP_UTF8, 0, wide.data(),
                                          static_cast<int>(wide.size()),
                                          nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()),
                        out.data(), bytes, nullptr, nullptr);
    return out;
}

const char* poi_name(poe::MapPoiKind kind) {
    switch (kind) {
        case poe::MapPoiKind::Exit:
            return "exit";
        case poe::MapPoiKind::Strongbox:
            return "strongbox";
        case poe::MapPoiKind::Shrine:
            return "shrine";
        case poe::MapPoiKind::Stash:
            return "stash";
        case poe::MapPoiKind::Boss:
            return "boss";
        case poe::MapPoiKind::Essence:
            return "essence";
        case poe::MapPoiKind::Breach:
            return "breach";
        case poe::MapPoiKind::Harvest:
            return "harvest";
        case poe::MapPoiKind::Expedition:
            return "expedition";
        case poe::MapPoiKind::Ritual:
            return "ritual";
        case poe::MapPoiKind::Legion:
            return "legion";
        case poe::MapPoiKind::Blight:
            return "blight";
        case poe::MapPoiKind::Abyss:
            return "abyss";
        case poe::MapPoiKind::Delirium:
            return "delirium";
        case poe::MapPoiKind::Incursion:
            return "incursion";
        case poe::MapPoiKind::Heist:
            return "heist";
    }
    return "poi";
}

ImU32 poi_color(poe::MapPoiKind kind) {
    switch (kind) {
        case poe::MapPoiKind::Exit:
            return IM_COL32(220, 80, 220, 255);
        case poe::MapPoiKind::Strongbox:
            return IM_COL32(230, 180, 50, 255);
        case poe::MapPoiKind::Shrine:
            return IM_COL32(80, 220, 160, 255);
        case poe::MapPoiKind::Stash:
            return IM_COL32(196, 150, 90, 255);
        case poe::MapPoiKind::Boss:
            return IM_COL32(255, 255, 255, 255);
        default:
            return IM_COL32(120, 170, 255, 255);
    }
}

void draw_vital(const char* label,
                const poe::VitalPool& pool,
                const ImVec4& color) {
    ImGui::Text("%s", label);
    ImGui::SameLine(72.0f);

    const int reserved = pool.reserved();
    const int unused = pool.unused();
    char overlay[96];
    if (reserved > 0) {
        std::snprintf(overlay, sizeof(overlay),
                      "%d / %d   unused %d  reserved %d", pool.current,
                      pool.max, unused, reserved);
    } else {
        std::snprintf(overlay, sizeof(overlay), "%d / %d", pool.current,
                      pool.max);
    }

    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float width = ImGui::GetContentRegionAvail().x;
    const float height = ImGui::GetFrameHeight();
    const ImVec2 size(width, height);
    const ImVec2 maxp(pos.x + size.x, pos.y + size.y);
    ImDrawList* dl = ImGui::GetWindowDrawList();

    dl->AddRectFilled(pos, maxp, ImGui::GetColorU32(ImGuiCol_FrameBg), 3.0f);

    const float maxf = pool.max > 0 ? static_cast<float>(pool.max) : 1.0f;
    const float cur_w = size.x * (static_cast<float>(pool.current) / maxf);
    const float res_w = size.x * (static_cast<float>(reserved) / maxf);

    if (cur_w > 0.5f) {
        dl->AddRectFilled(pos, ImVec2(pos.x + cur_w, maxp.y),
                          ImGui::ColorConvertFloat4ToU32(color), 3.0f);
    }
    if (res_w > 0.5f) {
        const ImVec4 reserved_color(color.x * 0.22f, color.y * 0.16f,
                                    color.z * 0.28f, 0.95f);
        dl->AddRectFilled(ImVec2(maxp.x - res_w, pos.y), maxp,
                          ImGui::ColorConvertFloat4ToU32(reserved_color), 3.0f);
    }

    const ImVec2 text_size = ImGui::CalcTextSize(overlay);
    dl->AddText(ImVec2(pos.x + (size.x - text_size.x) * 0.5f,
                       pos.y + (size.y - text_size.y) * 0.5f),
                ImGui::GetColorU32(ImGuiCol_Text), overlay);

    ImGui::Dummy(size);
}

void draw_radar(const poe::ActivitySnapshot& activity) {
    ImGui::TextDisabled("%d hostiles · %d rare · %d unique · %d tiles",
                        activity.enemy_count, activity.rare_count,
                        activity.unique_count, activity.nearby_range);
    if (!activity.valid) {
        ImGui::TextDisabled("activity unreadable");
        return;
    }

    const float size =
        std::clamp(ImGui::GetContentRegionAvail().x, 140.0f, 260.0f);
    const ImVec2 origin = ImGui::GetCursorScreenPos();
    ImGui::InvisibleButton("##radar", ImVec2(size, size));
    ImDrawList* dl = ImGui::GetWindowDrawList();
    const ImVec2 center(origin.x + size * 0.5f, origin.y + size * 0.5f);
    const float radius = size * 0.5f - 3.0f;
    dl->AddCircleFilled(center, radius, IM_COL32(18, 20, 24, 255));
    dl->AddCircle(center, radius, IM_COL32(70, 78, 90, 255));
    dl->AddCircle(center, radius * 0.5f, IM_COL32(50, 56, 66, 180));
    dl->AddLine(ImVec2(center.x - radius, center.y),
                ImVec2(center.x + radius, center.y), IM_COL32(45, 50, 58, 255));
    dl->AddLine(ImVec2(center.x, center.y - radius),
                ImVec2(center.x, center.y + radius), IM_COL32(45, 50, 58, 255));

    const int range = activity.nearby_range > 0 ? activity.nearby_range : 1;
    const float world_r = static_cast<float>(range) * poe::kTileWorld;
    for (const auto& h : activity.hostiles) {
        float dx = 0.0f;
        float dy = 0.0f;
        if (activity.has_pos && h.has_world) {
            dx = h.x - activity.x;
            dy = h.y - activity.y;
        } else {
            dx = static_cast<float>(h.grid_x - activity.grid_x) *
                 poe::kTileWorld;
            dy = static_cast<float>(h.grid_y - activity.grid_y) *
                 poe::kTileWorld;
        }
        const ImVec2 p(center.x + (dx / world_r) * radius,
                       center.y - (dy / world_r) * radius);
        ImU32 color = IM_COL32(220, 70, 55, 255);
        if (h.rarity == poe::kRarityUnique) {
            color = IM_COL32(230, 150, 50, 255);
        } else if (h.rarity == poe::kRarityRare) {
            color = IM_COL32(230, 210, 70, 255);
        } else if (h.rarity == poe::kRarityMagic) {
            color = IM_COL32(80, 140, 230, 255);
        }
        dl->AddCircleFilled(p, 3.0f, color);
    }
    dl->AddCircleFilled(center, 4.0f, IM_COL32(120, 200, 230, 255));
    dl->AddCircle(center, 4.5f, IM_COL32(230, 240, 250, 220));
    ImGui::TextDisabled(
        "you = cyan  magic = blue  rares = yellow  uniques = orange  +x right, "
        "+y up");
}

ImU32 hostile_color(std::uint8_t rarity) {
    if (rarity == poe::kRarityUnique) {
        return IM_COL32(230, 150, 50, 255);
    }
    if (rarity == poe::kRarityRare) {
        return IM_COL32(230, 210, 70, 255);
    }
    if (rarity == poe::kRarityMagic) {
        return IM_COL32(80, 140, 230, 255);
    }
    return IM_COL32(220, 70, 55, 255);
}

bool pick_skill(const char* label,
                const std::optional<poe::SkillsSnapshot>& skills,
                std::string& selected) {
    std::vector<std::string> ids;
    std::string blob = "none";
    blob.push_back('\0');
    int current = 0;
    if (skills) {
        for (const auto& skill : skills->skills) {
            if (skill.id == poe::off::kSkillIdMove || skill.id_name.empty()) {
                continue;
            }
            ids.push_back(skill.id_name);
            if (skill.id_name == selected) {
                current = static_cast<int>(ids.size());
            }
            blob += skill.name.empty() ? skill.id_name : skill.name;
            blob.push_back('\0');
        }
    }
    if (!selected.empty() && current == 0) {
        ids.push_back(selected);
        current = static_cast<int>(ids.size());
        blob += selected;
        blob.push_back('\0');
    }
    blob.push_back('\0');

    ImGui::SetNextItemWidth(-1.0f);
    if (!ImGui::Combo(label, &current, blob.c_str())) {
        return false;
    }
    selected = current <= 0 ? std::string{}
                            : ids[static_cast<std::size_t>(current - 1)];
    return true;
}

void draw_combat_controls(const std::optional<poe::SkillsSnapshot>& skills,
                          poe::sim::Sim& sim) {
    auto cfg = sim.combat_config();
    int style = static_cast<int>(cfg.style);
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::Combo("Play style", &style, poe::sim::kPlayStyleCombo)) {
        cfg.style = poe::sim::play_style_from_int(style);
        sim.set_combat_config(cfg);
        mark_settings_dirty();
    }

    if (cfg.style == poe::sim::PlayStyle::RighteousFire) {
        if (pick_skill("High-life skill", skills, cfg.heavy_skill_id)) {
            sim.set_combat_config(cfg);
            mark_settings_dirty();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Cast once standing in the burn, at a monster whose life and energy shield max is at least %d",
                poe::sim::kHeavyLife);
        }
        float aura_world = poe::sim::rf_aura_world(cfg.aura_cells);
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("Fire radius", &aura_world,
                               poe::sim::kRfAuraWorldMin,
                               poe::sim::kRfAuraWorldMax, "%.0f")) {
            cfg.aura_cells = poe::sim::rf_aura_cells(aura_world);
            sim.set_combat_config(cfg);
            mark_settings_dirty();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "World units, same scale as a skill's range. Base Righteous Fire is 18");
        }
        ImGui::TextDisabled(
            "Walks onto the highest life, covering as many as the radius allows.");
        return;
    }

    if (pick_skill("Main attack", skills, cfg.attack_id)) {
        sim.set_combat_config(cfg);
        mark_settings_dirty();
    }
    float range_world = poe::sim::keep_range_world(cfg.range_cells);
    ImGui::SetNextItemWidth(-1.0f);
    if (ImGui::SliderFloat("Range", &range_world, poe::sim::kKeepRangeWorldMin,
                           poe::sim::kKeepRangeWorldMax, "%.0f")) {
        cfg.range_cells = poe::sim::keep_range_cells(range_world);
        sim.set_combat_config(cfg);
        mark_settings_dirty();
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("World units, same scale as a skill's range");
    }
    bool weave = cfg.weave;
    if (ImGui::Checkbox("step between attacks", &weave)) {
        cfg.weave = weave;
        sim.set_combat_config(cfg);
        mark_settings_dirty();
    }
}

void draw_auto_play(const poe::ActivitySnapshot& activity,
                    const poe::sim::ExploreSnapshot& explore,
                    const poe::sim::CombatSnapshot& combat,
                    const std::optional<poe::SkillsSnapshot>& skills,
                    poe::sim::Sim& sim) {
    struct View {
        float center_x = 0.0f;
        float center_y = 0.0f;
        float zoom = 3.0f;
        // Zoom as a multiple of the zoom that fits the whole area. Carried
        // across areas so the same share of the map stays on screen.
        float zoom_rel = 0.0f;
        bool follow = true;
        bool coverage = true;
        int seen_w = -1;
        int seen_h = -1;
        float canvas_w = 0.0f;
        float canvas_h = 0.0f;
    };
    static View view;

    if (ImGui::Button(explore.running ? "Stop" : "Explore exits")) {
        sim.explore(!explore.running);
    }
    if (!explore.note.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", explore.note.c_str());
    }
    if (!combat.note.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", combat.note.c_str());
    }

    if (ImGui::CollapsingHeader("Configuration",
                                ImGuiTreeNodeFlags_DefaultOpen)) {
        draw_combat_controls(skills, sim);
        auto cfg = sim.explore_config();
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderInt("POI distance", &cfg.poi_distance,
                             poe::sim::kPoiDistanceMin,
                             poe::sim::kPoiDistanceMax)) {
            sim.set_explore_config(cfg);
            mark_settings_dirty();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("Location cells around you that count as covered");
        }
    }

    if (ImGui::CollapsingHeader("Map", ImGuiTreeNodeFlags_DefaultOpen)) {
            const auto walk = activity.walk;
            if (!walk || !walk->valid || walk->width <= 0 ||
                walk->height <= 0) {
                ImGui::TextDisabled("walk grid unreadable");
            } else {

                if (view.seen_w > 0 && view.seen_h > 0 &&
                    (view.seen_w != walk->width || view.seen_h != walk->height)) {
                    if (view.zoom_rel > 0.0f && view.canvas_w > 1.0f &&
                        view.canvas_h > 1.0f) {
                        const float fit =
                            (std::min)(view.canvas_w / static_cast<float>(walk->width),
                                       view.canvas_h / static_cast<float>(walk->height));
                        view.zoom = std::clamp(view.zoom_rel * fit, 0.15f, 24.0f);
                    }
                    if (!view.follow) {
                        view.center_x *= static_cast<float>(walk->width) /
                                         static_cast<float>(view.seen_w);
                        view.center_y *= static_cast<float>(walk->height) /
                                         static_cast<float>(view.seen_h);
                    }
                }
                view.seen_w = walk->width;
                view.seen_h = walk->height;
                if (view.follow && activity.valid) {
                    view.center_x = static_cast<float>(activity.grid_x) + 0.5f;
                    view.center_y = static_cast<float>(activity.grid_y) + 0.5f;
                }

                if (ImGui::Button("Fit")) {
                    view.follow = false;
                    const float avail_w =
                        (std::max)(ImGui::GetContentRegionAvail().x, 64.0f);
                    const float legend_h = ImGui::GetTextLineHeightWithSpacing() * 2.0f;
                    const float avail_h =
                        (std::max)(ImGui::GetContentRegionAvail().y - legend_h, 64.0f);
                    view.zoom = (std::min)(avail_w / static_cast<float>(walk->width),
                                           avail_h / static_cast<float>(walk->height));
                    view.zoom = std::clamp(view.zoom, 0.15f, 24.0f);
                    view.center_x = static_cast<float>(walk->width) * 0.5f;
                    view.center_y = static_cast<float>(walk->height) * 0.5f;
                }
                ImGui::SameLine();
                if (ImGui::Button("Center")) {
                    view.follow = true;
                }
                ImGui::SameLine();
                ImGui::Checkbox("follow", &view.follow);
                ImGui::SameLine();
                ImGui::Checkbox("coverage", &view.coverage);
                ImGui::SameLine();
                ImGui::SetNextItemWidth(140.0f);
                ImGui::SliderFloat("##zoom", &view.zoom, 0.15f, 24.0f, "zoom %.2f",
                                   ImGuiSliderFlags_Logarithmic);

                ImGui::TextDisabled(
                    "%d×%d tiles · %d×%d cells · %zu pois kept · %zu hostiles",
                    walk->tile_cols, walk->tile_rows, walk->width, walk->height,
                    activity.pois.size(), activity.map_hostiles.size());
                if (activity.poi_stream_max >= 0) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("· stream %d", activity.poi_stream_max);
                }
                ImGui::TextColored(ImVec4(0.86f, 0.31f, 0.86f, 1.0f), "exit");
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(0.90f, 0.71f, 0.20f, 1.0f), "box");
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(0.31f, 0.86f, 0.63f, 1.0f), "shrine");
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(0.77f, 0.59f, 0.35f, 1.0f), "stash");
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(1.0f, 1.0f, 1.0f, 1.0f), "boss");
                ImGui::SameLine();
                ImGui::TextColored(ImVec4(0.47f, 0.67f, 1.0f, 1.0f), "league");

                const ImVec2 avail = ImGui::GetContentRegionAvail();
                const float view_w = (std::max)(avail.x, 32.0f);
                const float view_h = (std::max)(avail.y, 32.0f);
                const ImVec2 origin = ImGui::GetCursorScreenPos();
                ImGui::InvisibleButton("##mapview", ImVec2(view_w, view_h));

                if (ImGui::IsItemHovered()) {
                    const float wheel = ImGui::GetIO().MouseWheel;
                    if (wheel != 0.0f) {
                        const bool zoom_out = wheel < 0.0f;
                        const float old = view.zoom;
                        const float factor = zoom_out ? (1.0f / 1.15f) : 1.15f;
                        view.zoom = std::clamp(view.zoom * factor, 0.15f, 24.0f);
                        // Zooming out keeps follow, so the view stays on the player.
                        if (!zoom_out || !view.follow) {
                            const ImVec2 mouse = ImGui::GetIO().MousePos;
                            const float dx = (mouse.x - (origin.x + view_w * 0.5f)) / old;
                            const float dy = ((origin.y + view_h * 0.5f) - mouse.y) / old;
                            const float dx2 =
                                (mouse.x - (origin.x + view_w * 0.5f)) / view.zoom;
                            const float dy2 =
                                ((origin.y + view_h * 0.5f) - mouse.y) / view.zoom;
                            view.center_x += dx - dx2;
                            view.center_y += dy - dy2;
                            if (!zoom_out) {
                                view.follow = false;
                            }
                        }
                    }
                }
                if (ImGui::IsItemActive() &&
                    ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
                    const ImVec2 delta = ImGui::GetIO().MouseDelta;
                    view.center_x -= delta.x / view.zoom;
                    view.center_y += delta.y / view.zoom;
                    view.follow = false;
                }

                const float fit = (std::min)(view_w / static_cast<float>(walk->width),
                                             view_h / static_cast<float>(walk->height));
                if (fit > 0.0f) {
                    view.zoom_rel = view.zoom / fit;
                }
                view.canvas_w = view_w;
                view.canvas_h = view_h;

                ImDrawList* dl = ImGui::GetWindowDrawList();
                dl->PushClipRect(origin, ImVec2(origin.x + view_w, origin.y + view_h),
                                 true);
                dl->AddRectFilled(origin, ImVec2(origin.x + view_w, origin.y + view_h),
                                  IM_COL32(12, 12, 14, 255));

                int step = 1;
                if (view.zoom < 1.0f) {
                    step = static_cast<int>(1.0f / view.zoom + 0.999f);
                    if (step < 1) {
                        step = 1;
                    }
                }
                const float pix = (std::max)(view.zoom * static_cast<float>(step), 1.0f);
                const float half_w = view_w * 0.5f;
                const float half_h = view_h * 0.5f;
                const int x_first =
                    static_cast<int>(std::floor((view.center_x - half_w / view.zoom)));
                const int x_last =
                    static_cast<int>(std::ceil(view.center_x + half_w / view.zoom));
                const int y_first =
                    static_cast<int>(std::floor(view.center_y - half_h / view.zoom));
                const int y_last =
                    static_cast<int>(std::ceil(view.center_y + half_h / view.zoom));

                auto to_screen = [&](float gx, float gy) {
                    return ImVec2(origin.x + half_w + (gx - view.center_x) * view.zoom,
                                  origin.y + half_h - (gy - view.center_y) * view.zoom);
                };

                const auto snap_down = [](int v, int s) {
                    if (v >= 0) {
                        return (v / s) * s;
                    }
                    return -(((-v + s - 1) / s) * s);
                };
                auto walk_color = [](std::uint8_t n) {
                    const int g = 42 + static_cast<int>(n) * 8;
                    return IM_COL32(28, (std::min)(g, 160), 36, 255);
                };
                for (int y = snap_down(y_first, step); y <= y_last; y += step) {
                    if (y < 0 || y >= walk->height) {
                        continue;
                    }
                    int run_x = 0;
                    int run_len = 0;
                    std::uint8_t run_n = 0;
                    auto flush = [&]() {
                        if (run_len <= 0 || run_n == 0) {
                            return;
                        }
                        const ImVec2 p = to_screen(static_cast<float>(run_x),
                                                   static_cast<float>(y + step));
                        dl->AddRectFilled(
                            p, ImVec2(p.x + pix * static_cast<float>(run_len), p.y + pix),
                            walk_color(run_n));
                    };
                    for (int x = snap_down(x_first, step); x <= x_last; x += step) {
                        std::uint8_t n = 0;
                        if (x >= 0 && x < walk->width) {
                            n = walk->nibble(x, y);
                            const int x1 = (std::min)(x + step - 1, walk->width - 1);
                            const int y1 = (std::min)(y + step - 1, walk->height - 1);
                            n = (std::min)(n, walk->nibble(x1, y));
                            n = (std::min)(n, walk->nibble(x, y1));
                            n = (std::min)(n, walk->nibble(x1, y1));
                        }
                        if (run_len > 0 && n == run_n && x == run_x + run_len * step) {
                            ++run_len;
                            continue;
                        }
                        flush();
                        run_x = x;
                        run_n = n;
                        run_len = n == 0 ? 0 : 1;
                    }
                    flush();
                }

                if (view.coverage && explore.covered_w > 0 && explore.covered_h > 0 &&
                    !explore.walkable.empty()) {
                    const int csz = explore.coarse > 0 ? explore.coarse : 8;
                    const auto bit_at = [&](const std::vector<std::uint8_t>& bits, int cx,
                                            int cy) {
                        if (cx < 0 || cy < 0 || cx >= explore.covered_w ||
                            cy >= explore.covered_h) {
                            return false;
                        }
                        const int i = cy * explore.covered_w + cx;
                        const auto byte = static_cast<std::size_t>(i >> 3);
                        if (byte >= bits.size()) {
                            return false;
                        }
                        return (bits[byte] & static_cast<std::uint8_t>(1u << (i & 7))) != 0;
                    };
                    const int cx0 = snap_down(x_first, csz) / csz;
                    const int cx1 = x_last / csz;
                    const int cy0 = snap_down(y_first, csz) / csz;
                    const int cy1 = y_last / csz;
                    for (int cy = cy0; cy <= cy1; ++cy) {
                        int run_x = 0;
                        int run_len = 0;
                        int run_kind = 0;
                        const auto flush_cov = [&]() {
                            if (run_len <= 0 || run_kind == 0) {
                                return;
                            }
                            const ImVec2 p = to_screen(static_cast<float>(run_x * csz),
                                                       static_cast<float>((cy + 1) * csz));
                            const float w = view.zoom * static_cast<float>(csz * run_len);
                            const float h = view.zoom * static_cast<float>(csz);
                            const ImU32 col = run_kind == 2 ? IM_COL32(230, 140, 50, 100)
                                                            : IM_COL32(70, 130, 210, 80);
                            dl->AddRectFilled(p, ImVec2(p.x + w, p.y + h), col);
                        };
                        for (int cx = cx0; cx <= cx1; ++cx) {
                            int kind = 0;
                            if (bit_at(explore.walkable, cx, cy)) {
                                kind = bit_at(explore.covered, cx, cy) ? 1 : 2;
                            }
                            if (run_len > 0 && kind == run_kind && cx == run_x + run_len) {
                                ++run_len;
                                continue;
                            }
                            flush_cov();
                            run_x = cx;
                            run_kind = kind;
                            run_len = kind == 0 ? 0 : 1;
                        }
                        flush_cov();
                    }
                }

                if (explore.path.size() >= 2) {
                    std::vector<ImVec2> line;
                    line.reserve(explore.path.size());
                    for (const auto& point : explore.path) {
                        line.push_back(to_screen(static_cast<float>(point.x) + 0.5f,
                                                 static_cast<float>(point.y) + 0.5f));
                    }
                    dl->AddPolyline(line.data(), static_cast<int>(line.size()),
                                    IM_COL32(255, 210, 70, 230), ImDrawFlags_None, 2.0f);
                }
                if (!explore.path.empty()) {
                    const auto& goal = explore.path.back();
                    const ImVec2 g = to_screen(static_cast<float>(goal.x) + 0.5f,
                                               static_cast<float>(goal.y) + 0.5f);
                    dl->AddCircle(g, (std::max)(view.zoom * 1.4f, 4.0f),
                                  IM_COL32(255, 210, 70, 255), 16, 1.5f);
                }
                if (explore.has_click && activity.valid) {
                    const ImVec2 from =
                        to_screen(static_cast<float>(activity.grid_x) + 0.5f,
                                  static_cast<float>(activity.grid_y) + 0.5f);
                    const ImVec2 to = to_screen(static_cast<float>(explore.click.x) + 0.5f,
                                                static_cast<float>(explore.click.y) + 0.5f);
                    dl->AddLine(from, to, IM_COL32(80, 220, 230, 230), 2.0f);
                    dl->AddCircle(to, (std::max)(view.zoom * 1.2f, 3.5f),
                                  IM_COL32(80, 220, 230, 255), 16, 1.5f);
                }
                if (combat.engaged && combat.has_move) {
                    const ImVec2 from =
                        to_screen(static_cast<float>(activity.grid_x) + 0.5f,
                                  static_cast<float>(activity.grid_y) + 0.5f);
                    const ImVec2 to = to_screen(static_cast<float>(combat.move_x) + 0.5f,
                                                static_cast<float>(combat.move_y) + 0.5f);
                    dl->AddLine(from, to, IM_COL32(255, 140, 40, 230), 2.0f);
                    dl->AddCircle(to, (std::max)(view.zoom * 1.2f, 4.0f),
                                  IM_COL32(255, 140, 40, 255), 16, 1.5f);
                }

                auto plot = [&](std::int32_t gx, std::int32_t gy, ImU32 color, float r) {
                    if (gx < 0 || gy < 0 || gx >= walk->width || gy >= walk->height) {
                        return;
                    }
                    const ImVec2 p = to_screen(static_cast<float>(gx) + 0.5f,
                                               static_cast<float>(gy) + 0.5f);
                    dl->AddCircleFilled(p, r, color);
                };
                const float mark = (std::max)(view.zoom * 0.65f, 2.0f);
                for (const auto& h : activity.map_hostiles) {
                    plot(h.grid_x, h.grid_y, hostile_color(h.rarity), mark);
                }
                const poe::MapPoi* hover = nullptr;
                float hover_d = 14.0f * 14.0f;
                const ImVec2 mouse = ImGui::GetIO().MousePos;
                const bool map_hovered = ImGui::IsItemHovered();
                for (const auto& e : activity.pois) {
                    if (e.grid_x < 0 || e.grid_y < 0 || e.grid_x >= walk->width ||
                        e.grid_y >= walk->height) {
                        continue;
                    }
                    const float r = e.kind == poe::MapPoiKind::Boss
                                        ? (std::max)(mark * 1.35f, 3.5f)
                                        : (std::max)(mark, 2.5f);
                    const ImVec2 p = to_screen(static_cast<float>(e.grid_x) + 0.5f,
                                               static_cast<float>(e.grid_y) + 0.5f);
                    const ImU32 color = poi_color(e.kind);
                    dl->AddCircleFilled(p, r, color);
                    if (e.kind == poe::MapPoiKind::Boss) {
                        dl->AddCircle(p, r + 1.5f, color, 16, 1.5f);
                    }
                    if (map_hovered) {
                        const float dx = p.x - mouse.x;
                        const float dy = p.y - mouse.y;
                        const float d = dx * dx + dy * dy;
                        if (d < hover_d) {
                            hover_d = d;
                            hover = &e;
                        }
                    }
                }
                plot(activity.grid_x, activity.grid_y, IM_COL32(120, 200, 230, 255),
                     (std::max)(view.zoom * 0.9f, 3.0f));
                dl->PopClipRect();
                if (hover != nullptr) {
                    ImGui::SetTooltip("%s", poi_name(hover->kind));
                }
            }
        }
}

void draw_status_effects(const std::optional<poe::BuffsSnapshot>& buffs) {
    if (!buffs) {
        ImGui::TextDisabled("Buffs unreadable");
        return;
    }
    if (buffs->buffs.empty()) {
        ImGui::TextDisabled("None");
        return;
    }
    int shown = 0;
    for (std::size_t i = 0; i < buffs->buffs.size(); ++i) {
        const auto& b = buffs->buffs[i];
        if (b.hidden || b.invisible) {
            continue;
        }
        ImGui::PushID(static_cast<int>(i));
        const char* buff_name = b.name.empty() ? "<unnamed>" : b.name.c_str();
        if (b.charges > 1) {
            ImGui::Text("%s  x%u", buff_name, b.charges);
        } else {
            ImGui::TextUnformatted(buff_name);
        }
        if (b.timed()) {
            char overlay[48];
            std::snprintf(overlay, sizeof(overlay), "%.1f / %.1fs", b.timer,
                          b.max_time);
            const float ratio = b.max_time > 0.0f ? b.timer / b.max_time : 0.0f;
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram,
                                  ImVec4(0.55f, 0.72f, 0.38f, 1.0f));
            ImGui::ProgressBar(ratio, ImVec2(-1.0f, 0.0f), overlay);
            ImGui::PopStyleColor();
        }
        ImGui::PopID();
        ++shown;
    }
    if (shown == 0) {
        ImGui::TextDisabled("None visible");
    }
}

void draw_skills(const std::optional<poe::SkillsSnapshot>& skills,
                 const std::function<void(SkillUseRequest)>& on_use) {
    if (!skills) {
        ImGui::TextDisabled("Skills unreadable");
        return;
    }
    ImGui::TextDisabled("%zu · %s", skills->skills.size(),
                        skills->source != nullptr ? skills->source : "?");
    if (skills->using_skill) {
        const char* using_name = nullptr;
        for (const auto& s : skills->skills) {
            if (skills->current_skill != 0 &&
                s.address == skills->current_skill) {
                using_name =
                    s.name.empty() ? s.id_name.c_str() : s.name.c_str();
                break;
            }
            if (skills->current_skill_id != 0 &&
                s.id == skills->current_skill_id) {
                using_name =
                    s.name.empty() ? s.id_name.c_str() : s.name.c_str();
                break;
            }
        }
        if (using_name != nullptr && using_name[0] != '\0') {
            ImGui::TextDisabled("using %s", using_name);
        } else {
            ImGui::TextDisabled("using skill %d",
                                static_cast<int>(skills->current_skill_id));
        }
    } else if (skills->current_action != 0) {
        ImGui::TextDisabled("action id %d",
                            static_cast<int>(skills->current_skill_id));
    } else {
        ImGui::TextDisabled("idle");
    }
    if (skills->skills.empty()) {
        ImGui::TextDisabled("None");
        return;
    }
    for (std::size_t i = 0; i < skills->skills.size(); ++i) {
        const auto& s = skills->skills[i];
        ImGui::PushID(static_cast<int>(i));
        const char* label = s.name.empty() ? s.id_name.c_str() : s.name.c_str();
        if (label[0] == '\0') {
            label = "<unnamed>";
        }
        if (s.bound_slot >= 0) {
            ImGui::Text("[%d] %s", s.bound_slot + 1, label);
        } else {
            ImGui::TextUnformatted(label);
        }
        ImGui::SameLine();
        if (s.warcry) {
            if (s.effect_exerts) {
                ImGui::TextDisabled("warcry %u", s.effect_charges);
            } else {
                ImGui::TextDisabled("warcry");
            }
            ImGui::SameLine();
        } else if (s.aura) {
            ImGui::TextDisabled(s.aura_active ? "aura on" : "aura");
            ImGui::SameLine();
        } else if (s.in_use) {
            ImGui::TextDisabled("active");
            ImGui::SameLine();
        }
        const char* btn = s.aura ? (s.aura_active ? "off" : "on") : "use";
        if (ImGui::SmallButton(btn) && on_use) {
            on_use(SkillUseRequest{s.address, s.control, s.action_index});
        }
        if (s.effect_active && s.effect_remaining > 0.02f && !s.aura &&
            !s.warcry) {
            char overlay[48];
            if (s.effect_duration > 0.02f) {
                std::snprintf(overlay, sizeof(overlay), "%.1f / %.1fs",
                              s.effect_remaining, s.effect_duration);
            } else {
                std::snprintf(overlay, sizeof(overlay), "%.1fs",
                              s.effect_remaining);
            }
            const float ratio = s.effect_duration > 0.02f
                                    ? s.effect_remaining / s.effect_duration
                                    : 1.0f;
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram,
                                  ImVec4(0.55f, 0.72f, 0.38f, 1.0f));
            ImGui::ProgressBar(ratio, ImVec2(-1.0f, 0.0f), overlay);
            ImGui::PopStyleColor();
        }
        if (s.on_cooldown || s.cooldown_remaining > 0.02f) {
            char overlay[48];
            if (s.cooldown_duration > 0.02f) {
                std::snprintf(overlay, sizeof(overlay), "%.1f / %.1fs",
                              s.cooldown_remaining, s.cooldown_duration);
            } else {
                std::snprintf(overlay, sizeof(overlay), "%.1fs",
                              s.cooldown_remaining);
            }
            const float ratio = s.cooldown_duration > 0.02f
                                    ? s.cooldown_remaining / s.cooldown_duration
                                    : (s.on_cooldown ? 1.0f : 0.0f);
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram,
                                  ImVec4(0.72f, 0.45f, 0.22f, 1.0f));
            ImGui::ProgressBar(ratio, ImVec2(-1.0f, 0.0f), overlay);
            ImGui::PopStyleColor();
        }
        ImGui::PopID();
    }
}

void draw_skills_auto(const std::optional<poe::SkillsSnapshot>& skills,
                      const std::function<void(SkillUseRequest)>& on_use,
                      sim::Sim& sim) {
    if (!skills) {
        ImGui::TextDisabled("Skills unreadable");
        return;
    }
    ImGui::TextDisabled(
        "keep the buff or warcry count up; a skill with no buff recasts when "
        "its cooldown ends");
    {
        const auto skill_cfg = sim.skill_config();
        if (skill_cfg.require_min_mana) {
            ImGui::TextDisabled("waits below %.0f%% unreserved mana (Settings)",
                                skill_cfg.min_mana * 100.0f);
        }
    }
    if (skills->skills.empty()) {
        ImGui::TextDisabled("None");
        return;
    }

    int shown = 0;
    for (std::size_t i = 0; i < skills->skills.size(); ++i) {
        const auto& s = skills->skills[i];
        if (s.id == poe::off::kSkillIdMove || s.id_name.empty()) {
            continue;
        }
        ImGui::PushID(static_cast<int>(i));
        const char* label = s.name.empty() ? s.id_name.c_str() : s.name.c_str();
        if (s.bound_slot >= 0) {
            ImGui::Text("[%d] %s", s.bound_slot + 1, label);
        } else {
            ImGui::TextUnformatted(label);
        }
        ImGui::SameLine();
        if (s.warcry) {
            if (s.effect_exerts) {
                ImGui::TextDisabled("%u left", s.effect_charges);
            } else {
                ImGui::TextDisabled("warcry");
            }
            ImGui::SameLine();
        } else if (s.aura) {
            ImGui::TextDisabled(s.aura_active ? "on" : "off");
            ImGui::SameLine();
        } else if (s.effect_active) {
            ImGui::TextDisabled("%.1fs", s.effect_remaining);
            ImGui::SameLine();
        }
        const char* btn = s.aura ? (s.aura_active ? "off" : "on") : "use";
        if (ImGui::SmallButton(btn) && on_use) {
            on_use(SkillUseRequest{s.address, s.control, s.action_index});
        }

        if (s.effect_active && s.effect_remaining > 0.02f && !s.warcry) {
            char overlay[48];
            if (s.effect_duration > 0.02f) {
                std::snprintf(overlay, sizeof(overlay), "%.1f / %.1fs",
                              s.effect_remaining, s.effect_duration);
            } else {
                std::snprintf(overlay, sizeof(overlay), "%.1fs",
                              s.effect_remaining);
            }
            const float ratio = s.effect_duration > 0.02f
                                    ? s.effect_remaining / s.effect_duration
                                    : 1.0f;
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram,
                                  ImVec4(0.55f, 0.72f, 0.38f, 1.0f));
            ImGui::ProgressBar(ratio, ImVec2(-1.0f, 0.0f), overlay);
            ImGui::PopStyleColor();
        }
        if (s.on_cooldown || s.cooldown_remaining > 0.02f) {
            char overlay[48];
            if (s.cooldown_duration > 0.02f) {
                std::snprintf(overlay, sizeof(overlay), "%.1f / %.1fs",
                              s.cooldown_remaining, s.cooldown_duration);
            } else {
                std::snprintf(overlay, sizeof(overlay), "%.1fs",
                              s.cooldown_remaining);
            }
            const float ratio = s.cooldown_duration > 0.02f
                                    ? s.cooldown_remaining / s.cooldown_duration
                                    : (s.on_cooldown ? 1.0f : 0.0f);
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram,
                                  ImVec4(0.72f, 0.45f, 0.22f, 1.0f));
            ImGui::ProgressBar(ratio, ImVec2(-1.0f, 0.0f), overlay);
            ImGui::PopStyleColor();
        }

        poe::SkillAutoRule rule = sim.skill_config().rule_for(s.id_name);
        int mode = poe::skill_auto_combo_index(rule.mode);
        ImGui::TextUnformatted("Auto");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::Combo("##auto", &mode, poe::kSkillAutoModeCombo)) {
            auto cfg = sim.skill_config();
            cfg.set_mode(s.id_name, poe::skill_auto_from_combo(mode));
            sim.set_skill_config(std::move(cfg));
            mark_settings_dirty();
        }
        if (poe::skill_auto_uses_interval(poe::skill_auto_from_combo(mode))) {
            float interval = rule.interval_s;
            ImGui::SetNextItemWidth(-1.0f);
            const char* fmt = poe::skill_auto_from_combo(mode) ==
                                      poe::SkillAutoMode::KeepUpOnRares
                                  ? "fallback %.1f s"
                                  : "every %.1f s";
            if (ImGui::SliderFloat("##interval", &interval,
                                   poe::kSkillAutoIntervalMin,
                                   poe::kSkillAutoIntervalMax, fmt)) {
                auto cfg = sim.skill_config();
                cfg.set_interval(s.id_name, interval);
                sim.set_skill_config(std::move(cfg));
                mark_settings_dirty();
            }
            if (poe::skill_auto_from_combo(mode) ==
                poe::SkillAutoMode::KeepUpOnRares) {
                ImGui::TextDisabled(
                    "aims at the rare's position; recasts on curse duration");
            }
        }
        if (poe::skill_auto_from_combo(mode) ==
            poe::SkillAutoMode::OnDamageTaken) {
            ImGui::TextDisabled("casts when life or energy shield drops");
        }
        if (poe::skill_auto_from_combo(mode) == poe::SkillAutoMode::KeepUp &&
            !s.warcry && !s.aura && !s.effect_active) {
            bool wait = rule.wait_for_animation;
            if (ImGui::Checkbox("don't interrupt", &wait)) {
                auto cfg = sim.skill_config();
                cfg.set_wait_for_animation(s.id_name, wait);
                sim.set_skill_config(std::move(cfg));
                mark_settings_dirty();
            }
            ImGui::TextDisabled(
                "cooldown recasts wait until the current animation ends");
        }
        ImGui::PopID();
        ++shown;
    }
    if (shown == 0) {
        ImGui::TextDisabled("None");
    }
}

void draw_flask_debug(const std::optional<poe::FlaskBarSnapshot>& flasks,
                      const std::optional<poe::BuffsSnapshot>& buffs,
                      const poe::FlaskAutoConfig& cfg) {
    if (!flasks) {
        ImGui::TextDisabled("Flask bar unreadable");
        return;
    }
    ImGui::TextDisabled(
        "same base / type / buff = one flask; keep-up uses one at a time");
    for (const auto& slot : flasks->slots) {
        ImGui::PushID(slot.index);
        if (!slot.occupied) {
            ImGui::TextDisabled("[%d] empty", slot.index + 1);
            ImGui::PopID();
            continue;
        }
        const char* shown = !slot.name.empty()
                                ? slot.name.c_str()
                                : (slot.tincture ? "tincture" : "flask");
        ImGui::Text("[%d] %s", slot.index + 1, shown);
        if (!slot.base_name.empty()) {
            ImGui::TextDisabled("base  %s", slot.base_name.c_str());
        } else {
            ImGui::TextDisabled("base  (unreadable)");
        }
        ImGui::TextDisabled("type  %p   def %p   id %d",
                            reinterpret_cast<void*>(slot.flask_type),
                            reinterpret_cast<void*>(slot.buff_def),
                            slot.entity_id);
        if (slot.effect_active) {
            ImGui::TextDisabled("this slot's buff  %.1fs",
                                slot.effect_remaining);
        } else {
            ImGui::TextDisabled("this slot's buff  down");
        }
        if (buffs) {
            bool linked = false;
            for (const auto& b : buffs->buffs) {
                const bool def_match =
                    slot.buff_def != 0 && b.definition == slot.buff_def;
                const bool src_match =
                    slot.entity_id != 0 && b.source_id == slot.entity_id;
                if (!def_match && !src_match) {
                    continue;
                }
                ImGui::TextDisabled(
                    "player buff %s  %.1fs  timed=%d  def%s src%s",
                    b.name.empty() ? "?" : b.name.c_str(), b.timer,
                    b.timed() ? 1 : 0, def_match ? "+" : "-",
                    src_match ? "+" : "-");
                linked = true;
            }
            if (!linked) {
                ImGui::TextDisabled("no player buff with this def/source");
            }
        }

        const auto i = static_cast<std::size_t>(slot.index);
        const bool keep_up =
            i < cfg.slot.size() &&
            poe::flask_auto_sanitize(static_cast<int>(cfg.slot[i])) ==
                poe::FlaskAutoMode::KeepUp;

        bool any_same = false;
        float group_remaining =
            slot.effect_active ? slot.effect_remaining : 0.0f;
        bool group_up = slot.effect_active;
        for (const auto& other : flasks->slots) {
            if (other.index == slot.index) {
                continue;
            }
            const auto eq = poe::flask_equiv(slot, other);
            if (eq == poe::FlaskEquiv::None) {
                continue;
            }
            const auto j = static_cast<std::size_t>(other.index);
            const bool other_keep_up =
                j < cfg.slot.size() &&
                poe::flask_auto_sanitize(static_cast<int>(cfg.slot[j])) ==
                    poe::FlaskAutoMode::KeepUp;
            if (other.effect_active &&
                other.effect_remaining > group_remaining) {
                group_remaining = other.effect_remaining;
                group_up = true;
            } else if (other.effect_active) {
                group_up = true;
            }
            if (!any_same) {
                ImGui::Text("same flask as");
            }
            ImGui::SameLine();
            if (keep_up && other_keep_up) {
                ImGui::Text("%d", other.index + 1);
            } else {
                ImGui::TextDisabled("%d", other.index + 1);
            }
            any_same = true;
        }
        if (!any_same) {
            ImGui::TextDisabled("no other copy of this flask");
        } else if (keep_up && !slot.tincture) {
            if (group_up) {
                ImGui::TextDisabled("keep-up group is up  %.1fs (one buff)",
                                    group_remaining);
            } else {
                ImGui::TextDisabled("keep-up group is down");
            }
        } else if (!keep_up) {
            ImGui::TextDisabled(
                "this slot is not keep-up; grey numbers are copies");
        }
        ImGui::PopID();
    }
}

void draw_action_buttons(const std::function<void()>& on_pause,
                         const std::function<void(int)>& on_flask) {
    if (ImGui::Button("Pause") && on_pause) {
        on_pause();
    }
    for (int i = 0; i < 5; ++i) {
        ImGui::SameLine();
        char label[8];
        std::snprintf(label, sizeof(label), "F%d", i + 1);
        if (ImGui::Button(label) && on_flask) {
            on_flask(i);
        }
    }
}

void draw_player_vitals(const poe::PlayerSnapshot& player) {
    const auto name = utf8_from_wide(player.name);
    ImGui::Text("Player  %s", name.empty() ? "<none>" : name.c_str());
    if (player.life) {
        draw_vital("Life", player.life->life,
                   ImVec4(0.78f, 0.18f, 0.16f, 1.0f));
        draw_vital("Mana", player.life->mana,
                   ImVec4(0.22f, 0.42f, 0.88f, 1.0f));
        draw_vital("ES", player.life->es, ImVec4(0.35f, 0.72f, 0.86f, 1.0f));
    } else {
        ImGui::TextDisabled("Life unreadable");
    }
}

void draw_status_bar(std::string_view status,
                     std::string_view note,
                     const std::optional<poe::PlayerSnapshot>& player,
                     const poe::ActivitySnapshot& activity) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    ImGui::GetWindowDrawList()->AddRectFilled(
        p, ImVec2(p.x + avail.x, p.y + avail.y),
        ImGui::GetColorU32(ImGuiCol_MenuBarBg));

    ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                         ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(status.data(), status.data() + status.size());
    if (activity.has_pos) {
        ImGui::SameLine(0.0f, 10.0f);
        ImGui::Text("%.0f, %.0f", activity.x, activity.y);
    } else if (activity.valid) {
        ImGui::SameLine(0.0f, 10.0f);
        ImGui::Text("%d, %d", activity.grid_x, activity.grid_y);
    }
    if (player && player->life) {
        const auto& life = player->life->life;
        const auto& mana = player->life->mana;
        const auto& es = player->life->es;
        ImGui::SameLine(0.0f, 12.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.90f, 0.42f, 0.38f, 1.0f));
        ImGui::Text("%d/%d", life.current, life.max);
        ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, 8.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.45f, 0.62f, 0.95f, 1.0f));
        ImGui::Text("%d/%d", mana.current, mana.max);
        ImGui::PopStyleColor();
        ImGui::SameLine(0.0f, 8.0f);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.50f, 0.82f, 0.92f, 1.0f));
        ImGui::Text("%d/%d", es.current, es.max);
        ImGui::PopStyleColor();
    }
    if (!note.empty()) {
        ImGui::SameLine(0.0f, 10.0f);
        ImGui::TextDisabled("%.*s", static_cast<int>(note.size()), note.data());
    }
}

}  // namespace

void draw(const sim::FrameSnapshot& snap,
          sim::Sim& sim,
          const HudCallbacks& cb) {
    const auto& player = snap.player;
    const auto& flasks = snap.flasks;
    const auto& buffs = snap.buffs;
    const auto& skills = snap.skills;
    const auto& activity = snap.activity;
    const auto& status = snap.status;
    const auto& note = snap.action_note;

    ImGui::SetNextWindowSize(ImVec2(420.0f, 720.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("poe-re", nullptr, ImGuiWindowFlags_NoScrollbar)) {
        ImGui::End();
        return;
    }

    const float status_h =
        ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y;
    if (ImGui::BeginChild("##hud_body", ImVec2(0.0f, -status_h))) {
        ImGui::TextDisabled("Insert hides overlay");
        if (!ImGui::BeginTabBar("##hud_tabs")) {
            ImGui::EndChild();
            ImGui::End();
            return;
        }
        if (ImGui::BeginTabItem("Flasks")) {
            auto pause_cfg = sim.pause_config();
            bool enabled = pause_cfg.enabled;
            float pct = pause_cfg.threshold * 100.0f;
            if (ImGui::Checkbox("Auto-pause at low Life+ES", &enabled)) {
                pause_cfg.enabled = enabled;
                sim.set_pause_config(pause_cfg);
                mark_settings_dirty();
            }
            if (enabled) {
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::SliderFloat("##low_ehp", &pct, 5.0f, 80.0f,
                                       "%.0f%% of unreserved")) {
                    pause_cfg.threshold = pct / 100.0f;
                    sim.set_pause_config(pause_cfg);
                    mark_settings_dirty();
                }
                if (player && player->life) {
                    ImGui::TextDisabled(
                        "now %d / %d (%.0f%%)", player->life->ehp_current(),
                        player->life->ehp_unreserved_max(),
                        player->life->ehp_unreserved_ratio() * 100.0f);
                }
            }

            ImGui::Separator();
            ImGui::TextUnformatted("Flasks");
            ImGui::SameLine();
            ImGui::TextDisabled("keep up, or threshold");
            if (!flasks) {
                ImGui::TextDisabled("Flask bar unreadable");
            } else {
                for (const auto& slot : flasks->slots) {
                    ImGui::PushID(slot.index);
                    if (!slot.occupied) {
                        ImGui::TextDisabled("[%d] empty", slot.index + 1);
                        ImGui::PopID();
                        continue;
                    }
                    const char* kind = slot.tincture ? "tincture" : "flask";
                    if (!slot.name.empty()) {
                        ImGui::Text("[%d] %s", slot.index + 1,
                                    slot.name.c_str());
                    } else {
                        ImGui::Text("[%d] %s", slot.index + 1, kind);
                    }
                    ImGui::SameLine();
                    if (ImGui::SmallButton("use") && cb.use_flask) {
                        cb.use_flask(slot.index);
                    }
                    char overlay[80];
                    if (slot.effect_active) {
                        std::snprintf(overlay, sizeof(overlay),
                                      "%d / %d  %.1fs", slot.current, slot.max,
                                      slot.effect_remaining);
                    } else if (slot.max > 0) {
                        std::snprintf(overlay, sizeof(overlay),
                                      "%d / %d  (%d uses, %d/use)",
                                      slot.current, slot.max, slot.uses,
                                      slot.per_use);
                    } else {
                        std::snprintf(overlay, sizeof(overlay), "%d charges",
                                      slot.current);
                    }
                    const float bar = slot.max > 0
                                          ? static_cast<float>(slot.current) /
                                                static_cast<float>(slot.max)
                                          : 0.0f;
                    ImGui::PushStyleColor(
                        ImGuiCol_PlotHistogram,
                        slot.effect_active ? ImVec4(0.55f, 0.72f, 0.38f, 1.0f)
                                           : ImVec4(0.82f, 0.62f, 0.18f, 1.0f));
                    ImGui::ProgressBar(bar, ImVec2(-1.0f, 0.0f), overlay);
                    ImGui::PopStyleColor();
                    auto flask_cfg = sim.flask_config();
                    int mode = poe::flask_auto_combo_index(
                        flask_cfg.slot[static_cast<std::size_t>(slot.index)]);
                    ImGui::TextUnformatted("Auto");
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(-1.0f);
                    if (ImGui::Combo("##auto", &mode,
                                     poe::kFlaskAutoModeCombo)) {
                        flask_cfg.slot[static_cast<std::size_t>(slot.index)] =
                            poe::flask_auto_from_combo(mode);
                        sim.set_flask_config(flask_cfg);
                        mark_settings_dirty();
                    }
                    const auto auto_mode = poe::flask_auto_from_combo(mode);
                    if (poe::flask_auto_uses_threshold(auto_mode)) {
                        float thresh_pct =
                            flask_cfg.threshold[static_cast<std::size_t>(
                                slot.index)] *
                            100.0f;
                        const char* fmt =
                            auto_mode == poe::FlaskAutoMode::OnLowLife
                                ? "below %.0f%% unreserved life"
                                : "below %.0f%% unreserved mana";
                        ImGui::SetNextItemWidth(-1.0f);
                        if (ImGui::SliderFloat(
                                "##threshold", &thresh_pct,
                                poe::kFlaskAutoThresholdMin * 100.0f,
                                poe::kFlaskAutoThresholdMax * 100.0f, fmt)) {
                            flask_cfg.threshold[static_cast<std::size_t>(
                                slot.index)] = thresh_pct / 100.0f;
                            sim.set_flask_config(flask_cfg);
                            mark_settings_dirty();
                        }
                        float retrigger =
                            flask_cfg.retrigger_s[static_cast<std::size_t>(
                                slot.index)];
                        ImGui::SetNextItemWidth(-1.0f);
                        if (ImGui::SliderFloat("##retrigger", &retrigger,
                                               poe::kFlaskAutoRetriggerMin,
                                               poe::kFlaskAutoRetriggerMax,
                                               "at most every %.2f s")) {
                            flask_cfg.retrigger_s[static_cast<std::size_t>(
                                slot.index)] = retrigger;
                            sim.set_flask_config(flask_cfg);
                            mark_settings_dirty();
                        }
                    }
                    ImGui::PopID();
                }
            }
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Skills")) {
            if (!snap.skill_auto_note.empty()) {
                ImGui::TextWrapped("%s", snap.skill_auto_note.c_str());
            }
            draw_skills_auto(skills, cb.use_skill, sim);
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Auto-play")) {
            draw_auto_play(activity, snap.explore, snap.combat, skills, sim);
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Settings")) {
            auto activity_cfg = sim.activity_config();
            auto flask_cfg = sim.flask_config();
            int nearby_range = activity_cfg.nearby_grid_range;
            float jitter_ms = flask_cfg.jitter_sigma_s * 1000.0f;
            bool require_activity = flask_cfg.require_activity;
            ImGui::TextUnformatted("Hostile range");
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderInt("##hostile_range", &nearby_range,
                                 poe::kNearbyGridRangeMin,
                                 poe::kNearbyGridRangeMax, "%d tiles")) {
                activity_cfg.nearby_grid_range = nearby_range;
                sim.set_activity_config(activity_cfg);
                mark_settings_dirty();
            }
            ImGui::TextDisabled(
                "grid radius for nearby hostiles and the radar");

            if (ImGui::Checkbox("only while near enemies", &require_activity)) {
                flask_cfg.require_activity = require_activity;
                sim.set_flask_config(flask_cfg);
                mark_settings_dirty();
            }
            ImGui::TextDisabled(
                "duration keep-up and interval recasts wait for hostiles; "
                "rare/unique curses wait for rares");

            auto skill_cfg = sim.skill_config();
            bool wait_anim = skill_cfg.wait_for_animation;
            if (ImGui::Checkbox("don't interrupt skills", &wait_anim)) {
                skill_cfg.wait_for_animation = wait_anim;
                sim.set_skill_config(skill_cfg);
                mark_settings_dirty();
            }
            ImGui::TextDisabled(
                "buff keep-up, warcries, interval, rare/unique, and "
                "damage-taken recasts wait until the current animation ends");

            bool min_mana = skill_cfg.require_min_mana;
            if (ImGui::Checkbox("hold auto skills at low mana", &min_mana)) {
                skill_cfg.require_min_mana = min_mana;
                sim.set_skill_config(skill_cfg);
                mark_settings_dirty();
            }
            ImGui::TextDisabled(
                "keep-up, interval, and damage-taken skills wait so the main "
                "attack can spend and leech");
            if (min_mana) {
                float mana_pct = skill_cfg.min_mana * 100.0f;
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::SliderFloat("##min_mana", &mana_pct,
                                       poe::kSkillAutoMinManaMin * 100.0f,
                                       poe::kSkillAutoMinManaMax * 100.0f,
                                       "at least %.0f%% unreserved mana")) {
                    skill_cfg.min_mana = mana_pct / 100.0f;
                    sim.set_skill_config(skill_cfg);
                    mark_settings_dirty();
                }
                if (player && player->life) {
                    ImGui::TextDisabled(
                        "now %d / %d (%.0f%%)", player->life->mana.current,
                        player->life->mana.unreserved_max(),
                        player->life->mana.unreserved_ratio() * 100.0f);
                }
            }

            ImGui::Separator();
            ImGui::TextUnformatted("Flask jitter σ");
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderFloat("##flask_jitter", &jitter_ms, 0.0f, 400.0f,
                                   "%.0f ms")) {
                flask_cfg.jitter_sigma_s = jitter_ms / 1000.0f;
                sim.set_flask_config(flask_cfg);
                mark_settings_dirty();
            }
            ImGui::TextDisabled("N(0, σ) around expire; truncated at ±3σ");
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Debug")) {
            ImGui::TextDisabled("image 0x%llX", static_cast<unsigned long long>(
                                                    snap.image_base));
            draw_action_buttons(cb.open_pause, cb.use_flask);
            if (ImGui::CollapsingHeader("Flasks",
                                        ImGuiTreeNodeFlags_DefaultOpen)) {
                draw_flask_debug(flasks, buffs, sim.flask_config());
            }
            if (ImGui::CollapsingHeader("Player",
                                        ImGuiTreeNodeFlags_DefaultOpen)) {
                if (player) {
                    draw_player_vitals(*player);
                } else {
                    ImGui::TextDisabled("No local player");
                }
            }
            if (ImGui::CollapsingHeader("Radar")) {
                draw_radar(activity);
            }
            if (ImGui::CollapsingHeader("Activity")) {
                if (activity.valid) {
                    ImGui::TextDisabled(
                        "grid %d,%d  alliance 0x%X  awake %d  walked %d  "
                        "nearby %d  range %d",
                        activity.grid_x, activity.grid_y, activity.alliance,
                        activity.awake_count, activity.walked_count,
                        activity.nearby_count, activity.nearby_range);
                    ImGui::TextDisabled(
                        "%s · %d hostiles · %d rare · %d unique",
                        activity.moving ? "moving" : "standing",
                        activity.enemy_count, activity.rare_count,
                        activity.unique_count);
                } else {
                    ImGui::TextDisabled("unreadable");
                }
            }
            if (ImGui::CollapsingHeader("Status effects")) {
                draw_status_effects(buffs);
            }
            if (ImGui::CollapsingHeader("Skills",
                                        ImGuiTreeNodeFlags_DefaultOpen)) {
                draw_skills(skills, cb.use_skill);
            }
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::EndChild();

    draw_status_bar(status, note, player, activity);
    ImGui::End();
}

}  // namespace poe::ui
