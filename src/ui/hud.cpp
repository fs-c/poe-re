#include "ui/hud.hpp"
#include "ui/settings.hpp"

#include "game/offsets.hpp"
#include "game/skills.hpp"
#include "sim/sim.hpp"

#include "imgui.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cstdio>
#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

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
    ImGui::TextDisabled("%d hostiles · %d tiles", activity.enemy_count,
                        activity.nearby_range);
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
        dl->AddCircleFilled(p, 3.0f, IM_COL32(220, 70, 55, 255));
    }
    dl->AddCircleFilled(center, 4.0f, IM_COL32(120, 200, 230, 255));
    dl->AddCircle(center, 4.5f, IM_COL32(230, 240, 250, 220));
    ImGui::TextDisabled("you = cyan  hostiles = red  +x right, +y up");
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
            if (s.effect_active && s.effect_charges > 0) {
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
        if (s.effect_active && s.effect_remaining > 0.02f && !s.aura) {
            char overlay[48];
            if (s.effect_duration > 0.02f) {
                std::snprintf(overlay, sizeof(overlay), "%.1f / %.1fs",
                              s.effect_remaining, s.effect_duration);
            } else {
                std::snprintf(overlay, sizeof(overlay), "%.1fs",
                              s.effect_remaining);
            }
            const float ratio =
                s.effect_duration > 0.02f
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
            const float ratio =
                s.cooldown_duration > 0.02f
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
    ImGui::TextDisabled("keep the buff up, or recast on an interval");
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
            if (s.effect_active && s.effect_charges > 0) {
                ImGui::TextDisabled("%u left", s.effect_charges);
            } else if (s.effect_active) {
                ImGui::TextDisabled("warcry");
            } else {
                ImGui::TextDisabled("warcry down");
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

        if (s.effect_active && s.effect_remaining > 0.02f) {
            char overlay[48];
            if (s.effect_duration > 0.02f) {
                std::snprintf(overlay, sizeof(overlay), "%.1f / %.1fs",
                              s.effect_remaining, s.effect_duration);
            } else {
                std::snprintf(overlay, sizeof(overlay), "%.1fs",
                              s.effect_remaining);
            }
            const float ratio =
                s.effect_duration > 0.02f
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
            const float ratio =
                s.cooldown_duration > 0.02f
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
        if (poe::skill_auto_from_combo(mode) == poe::SkillAutoMode::OnInterval) {
            float interval = rule.interval_s;
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderFloat("##interval", &interval,
                                   poe::kSkillAutoIntervalMin,
                                   poe::kSkillAutoIntervalMax, "every %.1f s")) {
                auto cfg = sim.skill_config();
                cfg.set_interval(s.id_name, interval);
                sim.set_skill_config(std::move(cfg));
                mark_settings_dirty();
            }
        }
        ImGui::PopID();
        ++shown;
    }
    if (shown == 0) {
        ImGui::TextDisabled("None");
    }
}

void draw_action_buttons(const std::function<void()>& on_pause,
                         const std::function<void(int)>& on_flask) {
    if (ImGui::Button("Pause") && on_pause) {
        on_pause();
    }
    for (int i = 0; i < 5; ++i) {
        ImGui::SameLine();
        char label[16];
        std::snprintf(label, sizeof(label), "Flask %d", i + 1);
        if (ImGui::Button(label) && on_flask) {
            on_flask(i);
        }
    }
}

void draw_player_vitals(const poe::PlayerSnapshot& player) {
    const auto name = utf8_from_wide(player.name);
    ImGui::Text("Player  %s", name.empty() ? "<none>" : name.c_str());
    if (player.life) {
        draw_vital("Life", player.life->life, ImVec4(0.78f, 0.18f, 0.16f, 1.0f));
        draw_vital("Mana", player.life->mana, ImVec4(0.22f, 0.42f, 0.88f, 1.0f));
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

void draw(const sim::FrameSnapshot& snap, sim::Sim& sim, const HudCallbacks& cb) {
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

    const float status_h = ImGui::GetFrameHeight() +
                           ImGui::GetStyle().ItemSpacing.y;
    if (ImGui::BeginChild("##hud_body", ImVec2(0.0f, -status_h))) {
        ImGui::TextDisabled("Insert hides overlay");
        if (!ImGui::BeginTabBar("##hud_tabs")) {
            ImGui::EndChild();
            ImGui::End();
            return;
        }
        if (ImGui::BeginTabItem("Main")) {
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
                    ImGui::PushStyleColor(ImGuiCol_PlotHistogram,
                                          slot.effect_active
                                              ? ImVec4(0.55f, 0.72f, 0.38f, 1.0f)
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
                    }
                    ImGui::PopID();
                }
            }
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Skills")) {
            draw_skills_auto(skills, cb.use_skill, sim);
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
            ImGui::TextDisabled("grid radius for nearby hostiles and the radar");

            if (ImGui::Checkbox("only while near enemies",
                                &require_activity)) {
                flask_cfg.require_activity = require_activity;
                sim.set_flask_config(flask_cfg);
                mark_settings_dirty();
            }
            ImGui::TextDisabled(
                "duration keep-up and interval recasts wait for hostiles");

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
            ImGui::TextDisabled("image 0x%llX",
                                static_cast<unsigned long long>(
                                    snap.image_base));
            draw_action_buttons(cb.open_pause, cb.use_flask);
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
                    ImGui::TextDisabled("%s · %d hostiles",
                                        activity.moving ? "moving" : "standing",
                                        activity.enemy_count);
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
