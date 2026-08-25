#include "overlay/hud.hpp"
#include "overlay/settings.hpp"

#include "poe/skills.hpp"

#include "imgui.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <functional>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace poe::overlay {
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
        if (s.aura) {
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

}  // namespace

FlaskAutoConfig Hud::flask_config() {
    std::lock_guard<std::mutex> lock(mu_);
    return flask_auto_;
}

void Hud::set_flask_config(FlaskAutoConfig cfg) {
    std::lock_guard<std::mutex> lock(mu_);
    flask_auto_ = cfg;
}

LowLifePauseConfig Hud::pause_config() {
    std::lock_guard<std::mutex> lock(mu_);
    return low_life_pause_;
}

void Hud::set_pause_config(LowLifePauseConfig cfg) {
    std::lock_guard<std::mutex> lock(mu_);
    low_life_pause_ = cfg;
}

ActivityConfig Hud::activity_config() {
    std::lock_guard<std::mutex> lock(mu_);
    return activity_cfg_;
}

void Hud::set_activity_config(ActivityConfig cfg) {
    cfg.nearby_grid_range = std::clamp(
        cfg.nearby_grid_range, poe::kNearbyGridRangeMin, poe::kNearbyGridRangeMax);
    std::lock_guard<std::mutex> lock(mu_);
    activity_cfg_ = cfg;
}

void Hud::tick() {
    if (!game_.ready()) {
        return;
    }
    if (!locator_.ready()) {
        const auto now = std::chrono::steady_clock::now();
        if (now < next_aob_) {
            return;
        }
        next_aob_ = now + std::chrono::seconds(2);
        locator_.ensure_globals(game_);
        return;
    }
    const auto player = locator_.refresh(game_);
    if (!player) {
        flask_automator_.reset();
        low_life_pauser_.reset();
        activity_tracker_.reset();
        last_session_ = 0;
        std::lock_guard<std::mutex> lock(mu_);
        activity_ = {};
        return;
    }
    if (player->session != last_session_) {
        flask_automator_.reset();
        low_life_pauser_.reset();
        activity_tracker_.reset();
        last_session_ = player->session;
        std::lock_guard<std::mutex> lock(mu_);
        activity_ = {};
        return;
    }
    if (on_open_pause_ && player->life) {
        poe::LowLifePauseConfig pause_cfg;
        {
            std::lock_guard<std::mutex> lock(mu_);
            pause_cfg = low_life_pause_;
        }
        const bool paused = poe::escape_menu_on_stack(game_, *player);
        if (low_life_pauser_.evaluate(pause_cfg, *player->life, paused)) {
            on_open_pause_();
        }
    }
    if (!on_use_flask_) {
        return;
    }
    auto flasks = poe::read_flask_bar(game_, player->handle, player->session);
    const auto buffs = poe::read_buffs(game_, player->handle);
    if (!flasks || !buffs) {
        flask_automator_.reset();
        return;
    }
    poe::apply_flask_effects(*flasks, *buffs);
    const auto now = std::chrono::steady_clock::now();
    poe::FlaskAutoConfig cfg;
    int nearby_range = poe::kNearbyGridRange;
    {
        std::lock_guard<std::mutex> lock(mu_);
        cfg = flask_auto_;
        nearby_range = activity_cfg_.nearby_grid_range;
    }
    const auto activity = activity_tracker_.update(
        game_, player->handle, player->session, now, nearby_range);
    {
        std::lock_guard<std::mutex> lock(mu_);
        activity_ = activity;
    }
    for (int slot :
         flask_automator_.evaluate(cfg, *flasks, now, activity.in_combat())) {
        on_use_flask_(slot);
    }
}

void Hud::draw() {
    std::optional<poe::PlayerSnapshot> player;
    std::optional<poe::FlaskBarSnapshot> flasks;
    std::optional<poe::BuffsSnapshot> buffs;
    std::optional<poe::SkillsSnapshot> skills;
    poe::ActivitySnapshot activity;
    std::string status;
    std::string note;
    {
        std::lock_guard<std::mutex> lock(mu_);
        note = action_note_;
        status = status_;
        activity = activity_;
    }

    if (locator_.ready()) {
        player = locator_.refresh(game_);
        if (!player) {
            status = "not in an instance";
        } else {
            flasks =
                poe::read_flask_bar(game_, player->handle, player->session);
            buffs = poe::read_buffs(game_, player->handle);
            if (flasks && buffs) {
                poe::apply_flask_effects(*flasks, *buffs);
            }
            skills = poe::read_skills(game_, player->handle,
                                      player->ingame_state,
                                      buffs ? &*buffs : nullptr);
            status = "in instance";
        }
    }

    ImGui::SetNextWindowSize(ImVec2(420.0f, 720.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_FirstUseEver);
    if (!ImGui::Begin("poe-re")) {
        ImGui::End();
        return;
    }
    ImGui::TextDisabled("Insert hides overlay");

    ImGui::Separator();
    ImGui::TextWrapped("%s", status.c_str());
    if (!note.empty()) {
        ImGui::TextWrapped("%s", note.c_str());
    }
    if (ImGui::Button("Pause")) {
        if (on_open_pause_) {
            on_open_pause_();
        }
    }
    for (int i = 0; i < 5; ++i) {
        ImGui::SameLine();
        char label[16];
        std::snprintf(label, sizeof(label), "Flask %d", i + 1);
        if (ImGui::Button(label) && on_use_flask_) {
            on_use_flask_(i);
        }
    }

    ImGui::Separator();
    if (!ImGui::BeginTabBar("##hud_tabs")) {
        ImGui::End();
        return;
    }
    if (ImGui::BeginTabItem("Main")) {
        if (!player) {
            ImGui::TextDisabled("No local player");
        } else {
            const auto name = utf8_from_wide(player->name);
            ImGui::Text("Player  %s", name.empty() ? "<none>" : name.c_str());

        if (player->life) {
            draw_vital("Life", player->life->life,
                       ImVec4(0.78f, 0.18f, 0.16f, 1.0f));
            draw_vital("Mana", player->life->mana,
                       ImVec4(0.22f, 0.42f, 0.88f, 1.0f));
            draw_vital("ES", player->life->es,
                       ImVec4(0.35f, 0.72f, 0.86f, 1.0f));
        } else {
            ImGui::TextDisabled("Life unreadable");
        }

        bool enabled = false;
        float pct = 35.0f;
        {
            std::lock_guard<std::mutex> lock(mu_);
            enabled = low_life_pause_.enabled;
            pct = low_life_pause_.threshold * 100.0f;
        }
        if (ImGui::Checkbox("Auto-pause at low Life+ES", &enabled)) {
            std::lock_guard<std::mutex> lock(mu_);
            low_life_pause_.enabled = enabled;
            mark_settings_dirty();
        }
        if (enabled) {
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderFloat("##low_ehp", &pct, 5.0f, 80.0f,
                                   "%.0f%% of unreserved")) {
                std::lock_guard<std::mutex> lock(mu_);
                low_life_pause_.threshold = pct / 100.0f;
                mark_settings_dirty();
            }
            if (player->life) {
                ImGui::TextDisabled(
                    "now %d / %d (%.0f%%)", player->life->ehp_current(),
                    player->life->ehp_unreserved_max(),
                    player->life->ehp_unreserved_ratio() * 100.0f);
            }
        }

        ImGui::Separator();
        ImGui::TextUnformatted("Flasks");
        ImGui::SameLine();
        ImGui::TextDisabled("recast starts after the flask buff is seen");
        if (activity.valid) {
            ImGui::Text("%s · %d nearby hostiles",
                        activity.moving ? "moving" : "standing",
                        activity.enemy_count);
            if (activity.enemies_nearby && !activity.moving) {
                ImGui::TextDisabled("gated flasks wait until you move");
            } else if (activity.moving && !activity.enemies_nearby) {
                ImGui::TextDisabled(
                    "gated flasks wait until hostiles are nearby");
            }
        } else {
            ImGui::TextDisabled("activity unreadable — gated recasts held");
        }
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
                    ImGui::Text("[%d] %s", slot.index + 1, slot.name.c_str());
                } else {
                    ImGui::Text("[%d] %s", slot.index + 1, kind);
                }
                ImGui::SameLine();
                if (ImGui::SmallButton("use") && on_use_flask_) {
                    on_use_flask_(slot.index);
                }
                char overlay[80];
                if (slot.effect_active) {
                    std::snprintf(overlay, sizeof(overlay), "%d / %d  %.1fs",
                                  slot.current, slot.max,
                                  slot.effect_remaining);
                } else if (slot.max > 0) {
                    std::snprintf(overlay, sizeof(overlay),
                                  "%d / %d  (%d uses, %d/use)", slot.current,
                                  slot.max, slot.uses, slot.per_use);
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
                if (!slot.tincture) {
                    int mode = 0;
                    {
                        std::lock_guard<std::mutex> lock(mu_);
                        mode = static_cast<int>(
                            flask_auto_
                                .slot[static_cast<std::size_t>(slot.index)]);
                    }
                    ImGui::TextUnformatted("Auto");
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(-1.0f);
                    if (ImGui::Combo("##auto", &mode,
                                     poe::kFlaskAutoModeCombo)) {
                        std::lock_guard<std::mutex> lock(mu_);
                        flask_auto_.slot[static_cast<std::size_t>(slot.index)] =
                            static_cast<poe::FlaskAutoMode>(mode);
                        mark_settings_dirty();
                    }
                    if (mode ==
                        static_cast<int>(poe::FlaskAutoMode::RecastExpired)) {
                        bool combat = true;
                        {
                            std::lock_guard<std::mutex> lock(mu_);
                            combat =
                                flask_auto_
                                    .require_activity[static_cast<std::size_t>(
                                        slot.index)];
                        }
                        if (ImGui::Checkbox("only while moving near enemies",
                                            &combat)) {
                            std::lock_guard<std::mutex> lock(mu_);
                            flask_auto_
                                .require_activity[static_cast<std::size_t>(
                                    slot.index)] = combat;
                            mark_settings_dirty();
                        }
                    }
                }
                ImGui::PopID();
            }
        }
        }
        ImGui::EndTabItem();
    }

    if (ImGui::BeginTabItem("Settings")) {
        int nearby_range = poe::kNearbyGridRange;
        float jitter_ms = 0.0f;
        {
            std::lock_guard<std::mutex> lock(mu_);
            nearby_range = activity_cfg_.nearby_grid_range;
            jitter_ms = flask_auto_.jitter_sigma_s * 1000.0f;
        }
        ImGui::TextUnformatted("Hostile range");
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderInt("##hostile_range", &nearby_range,
                             poe::kNearbyGridRangeMin, poe::kNearbyGridRangeMax,
                             "%d tiles")) {
            std::lock_guard<std::mutex> lock(mu_);
            activity_cfg_.nearby_grid_range = nearby_range;
            mark_settings_dirty();
        }
        ImGui::TextDisabled("grid radius for nearby hostiles and the radar");

        ImGui::Separator();
        ImGui::TextUnformatted("Flask jitter σ");
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("##flask_jitter", &jitter_ms, 0.0f, 400.0f,
                               "%.0f ms")) {
            std::lock_guard<std::mutex> lock(mu_);
            flask_auto_.jitter_sigma_s = jitter_ms / 1000.0f;
            mark_settings_dirty();
        }
        ImGui::TextDisabled("N(0, σ) around expire; truncated at ±3σ");
        ImGui::EndTabItem();
    }

    if (ImGui::BeginTabItem("Debug")) {
        ImGui::TextDisabled("image 0x%llX", static_cast<unsigned long long>(
                                                game_.image_base()));
        if (ImGui::CollapsingHeader("Radar")) {
            draw_radar(activity);
        }
        if (ImGui::CollapsingHeader("Activity")) {
            if (activity.valid) {
                ImGui::TextDisabled(
                    "grid %d,%d  alliance 0x%X  awake %d  walked %d  nearby %d  "
                    "range %d",
                    activity.grid_x, activity.grid_y, activity.alliance,
                    activity.awake_count, activity.walked_count,
                    activity.nearby_count, activity.nearby_range);
            } else {
                ImGui::TextDisabled("unreadable");
            }
        }
        if (ImGui::CollapsingHeader("Status effects")) {
            draw_status_effects(buffs);
        }
        if (ImGui::CollapsingHeader("Skills",
                                    ImGuiTreeNodeFlags_DefaultOpen)) {
            draw_skills(skills, on_use_skill_);
        }
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();

    ImGui::End();
}

}  // namespace poe::overlay
