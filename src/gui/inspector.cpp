#include "gui/inspector.hpp"

#include "imgui.h"

#include <algorithm>
#include <chrono>
#include <cstdio>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>

namespace gui {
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
    ImGui::TextUnformatted("Radar");
    ImGui::SameLine();
    ImGui::TextDisabled("%d hostiles · %d tiles", activity.enemy_count,
                        poe::kNearbyGridRange);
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

    const float world_r =
        static_cast<float>(poe::kNearbyGridRange) * poe::kTileWorld;
    for (const auto& h : activity.hostiles) {
        float dx = 0.0f;
        float dy = 0.0f;
        if (activity.has_pos && h.has_world) {
            dx = h.x - activity.x;
            dy = h.y - activity.y;
        } else {
            dx = static_cast<float>(h.grid_x - activity.grid_x) * poe::kTileWorld;
            dy = static_cast<float>(h.grid_y - activity.grid_y) * poe::kTileWorld;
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
    ImGui::TextUnformatted("Status effects");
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
            const float ratio =
                b.max_time > 0.0f ? b.timer / b.max_time : 0.0f;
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

}  // namespace

void Inspector::try_attach() {
    if (proc_.is_open()) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now < next_attach_) {
        return;
    }
    next_attach_ = now + std::chrono::seconds(1);

    const bool ok = in_process_ ? proc_.attach_self()
                                : (proc_.attach_by_name(exe_) ||
                                   proc_.attach_by_name(L"PathOfExile.exe"));
    std::lock_guard<std::mutex> lock(mu_);
    if (ok) {
        status_ = in_process_ ? "In-process — waiting for instance…"
                              : "Attached — waiting for instance…";
        locator_.reset();
        flask_automator_.reset();
        low_life_pauser_.reset();
        activity_tracker_.reset();
        activity_ = {};
        last_session_ = 0;
        next_aob_ = {};
        return;
    }
    status_ = in_process_ ? "attach_self failed" : "Waiting for Path of Exile…";
}

void Inspector::tick() {
    if (proc_.is_open()) {
        std::uint8_t probe = 0;
        if (!proc_.read(proc_.image_base(), &probe, 1)) {
            std::lock_guard<std::mutex> lock(mu_);
            proc_.close();
            locator_.reset();
            flask_automator_.reset();
            low_life_pauser_.reset();
            activity_tracker_.reset();
            activity_ = {};
            last_session_ = 0;
            next_aob_ = {};
            status_ = "Process closed — waiting…";
        }
    }
    try_attach();
    if (!proc_.is_open()) {
        return;
    }
    if (!locator_.ready()) {
        const auto now = std::chrono::steady_clock::now();
        if (now < next_aob_) {
            return;
        }
        next_aob_ = now + std::chrono::seconds(2);
        locator_.ensure_globals(proc_);
        return;
    }
    if (!on_use_flask_ && !on_open_pause_) {
        return;
    }
    const auto player = locator_.refresh(proc_);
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
        const bool paused = poe::escape_menu_on_stack(proc_, *player);
        if (low_life_pauser_.evaluate(pause_cfg, *player->life, paused)) {
            on_open_pause_();
        }
    }
    if (!on_use_flask_) {
        return;
    }
    auto flasks = poe::read_flask_bar(proc_, player->handle, player->session);
    const auto buffs = poe::read_buffs(proc_, player->handle);
    if (!flasks || !buffs) {
        flask_automator_.reset();
        return;
    }
    poe::apply_flask_effects(*flasks, *buffs);
    const auto now = std::chrono::steady_clock::now();
    const auto activity =
        activity_tracker_.update(proc_, player->handle, player->session, now);
    poe::FlaskAutoConfig cfg;
    {
        std::lock_guard<std::mutex> lock(mu_);
        cfg = flask_auto_;
        activity_ = activity;
    }
    for (int slot :
         flask_automator_.evaluate(cfg, *flasks, now, activity.in_combat())) {
        on_use_flask_(slot);
    }
}

void Inspector::draw() {
    std::optional<poe::PlayerSnapshot> player;
    std::optional<poe::FlaskBarSnapshot> flasks;
    std::optional<poe::BuffsSnapshot> buffs;
    poe::ActivitySnapshot activity;
    std::string status;
    std::string heading;
    std::string note;
    {
        std::lock_guard<std::mutex> lock(mu_);
        heading = heading_;
        note = action_note_;
        status = status_;
        activity = activity_;
    }

    if (proc_.is_open() && locator_.ready()) {
        player = locator_.refresh(proc_);
        if (!player) {
            status = "Attached — not in an instance";
        } else {
            flasks =
                poe::read_flask_bar(proc_, player->handle, player->session);
            buffs = poe::read_buffs(proc_, player->handle);
            if (flasks && buffs) {
                poe::apply_flask_effects(*flasks, *buffs);
            }
            status = "In instance";
            if (!on_use_flask_) {
                activity = activity_tracker_.update(
                    proc_, player->handle, player->session,
                    std::chrono::steady_clock::now());
                std::lock_guard<std::mutex> lock(mu_);
                activity_ = activity;
            }
        }
    }

    if (overlay_) {
        ImGui::SetNextWindowSize(ImVec2(420.0f, 720.0f),
                                 ImGuiCond_FirstUseEver);
        ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_FirstUseEver);
        if (!ImGui::Begin(heading.c_str())) {
            ImGui::End();
            return;
        }
        ImGui::TextDisabled("Insert hides overlay");
    } else {
        const ImGuiViewport* viewport = ImGui::GetMainViewport();
        ImGui::SetNextWindowPos(viewport->WorkPos);
        ImGui::SetNextWindowSize(viewport->WorkSize);
        ImGui::Begin("poe", nullptr,
                     ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove |
                         ImGuiWindowFlags_NoSavedSettings);
        ImGui::TextUnformatted(heading.c_str());
        ImGui::SameLine(ImGui::GetWindowWidth() - 148.0f);
        ImGui::Checkbox("always on top", &always_on_top_);
    }

    ImGui::Separator();
    ImGui::TextWrapped("%s", status.c_str());
    if (!note.empty()) {
        ImGui::TextWrapped("%s", note.c_str());
    }
    if (on_open_pause_ || on_use_flask_) {
        if (on_open_pause_ && ImGui::Button("Pause")) {
            on_open_pause_();
        }
        if (on_use_flask_) {
            for (int i = 0; i < 5; ++i) {
                if (i > 0 || on_open_pause_) {
                    ImGui::SameLine();
                }
                char label[16];
                std::snprintf(label, sizeof(label), "Flask %d", i + 1);
                if (ImGui::Button(label)) {
                    on_use_flask_(i);
                }
            }
        }
    }

    if (proc_.is_open()) {
        ImGui::Text("pid %u  image 0x%llX", proc_.pid(),
                    static_cast<unsigned long long>(proc_.image_base()));
        ImGui::TextUnformatted(utf8_from_wide(proc_.exe_name()).c_str());
    }

    ImGui::Separator();
    if (!player) {
        ImGui::TextDisabled("No local player");
        ImGui::End();
        return;
    }

    const auto name = utf8_from_wide(player->name);

    if (!ImGui::BeginTabBar("##inspector_tabs")) {
        ImGui::End();
        return;
    }
    if (ImGui::BeginTabItem("Main")) {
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

    if (on_open_pause_) {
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
        }
        if (enabled) {
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::SliderFloat("##low_ehp", &pct, 5.0f, 80.0f,
                                   "%.0f%% of unreserved")) {
                std::lock_guard<std::mutex> lock(mu_);
                low_life_pause_.threshold = pct / 100.0f;
            }
            if (player->life) {
                ImGui::TextDisabled(
                    "now %d / %d (%.0f%%)", player->life->ehp_current(),
                    player->life->ehp_unreserved_max(),
                    player->life->ehp_unreserved_ratio() * 100.0f);
            }
        }
    }

    ImGui::Separator();
    ImGui::TextUnformatted("Flasks");
    if (on_use_flask_) {
        ImGui::SameLine();
        ImGui::TextDisabled("recast starts after the flask buff is seen");
        float jitter_ms = 0.0f;
        {
            std::lock_guard<std::mutex> lock(mu_);
            jitter_ms = flask_auto_.jitter_sigma_s * 1000.0f;
        }
        ImGui::SetNextItemWidth(-1.0f);
        if (ImGui::SliderFloat("Jitter σ", &jitter_ms, 0.0f, 400.0f,
                               "%.0f ms")) {
            std::lock_guard<std::mutex> lock(mu_);
            flask_auto_.jitter_sigma_s = jitter_ms / 1000.0f;
        }
        ImGui::TextDisabled("N(0, σ) around expire; truncated at ±3σ");
    }
    if (activity.valid) {
        ImGui::Text("%s · %d nearby hostiles",
                    activity.moving ? "moving" : "standing",
                    activity.enemy_count);
        if (activity.enemies_nearby && !activity.moving) {
            ImGui::TextDisabled("gated flasks wait until you move");
        } else if (activity.moving && !activity.enemies_nearby) {
            ImGui::TextDisabled("gated flasks wait until hostiles are nearby");
        }
    } else if (on_use_flask_) {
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
            if (on_use_flask_) {
                ImGui::SameLine();
                if (ImGui::SmallButton("use")) {
                    on_use_flask_(slot.index);
                }
            }
            char overlay[80];
            if (slot.effect_active) {
                std::snprintf(overlay, sizeof(overlay), "%d / %d  %.1fs",
                              slot.current, slot.max, slot.effect_remaining);
            } else if (slot.max > 0) {
                std::snprintf(overlay, sizeof(overlay),
                              "%d / %d  (%d uses, %d/use)", slot.current,
                              slot.max, slot.uses, slot.per_use);
            } else {
                std::snprintf(overlay, sizeof(overlay), "%d charges",
                              slot.current);
            }
            const float bar = slot.max > 0 ? static_cast<float>(slot.current) /
                                                 static_cast<float>(slot.max)
                                           : 0.0f;
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram,
                                  slot.effect_active
                                      ? ImVec4(0.55f, 0.72f, 0.38f, 1.0f)
                                      : ImVec4(0.82f, 0.62f, 0.18f, 1.0f));
            ImGui::ProgressBar(bar, ImVec2(-1.0f, 0.0f), overlay);
            ImGui::PopStyleColor();
            if (on_use_flask_ && !slot.tincture) {
                int mode = 0;
                {
                    std::lock_guard<std::mutex> lock(mu_);
                    mode = static_cast<int>(
                        flask_auto_.slot[static_cast<std::size_t>(slot.index)]);
                }
                ImGui::TextUnformatted("Auto");
                ImGui::SameLine();
                ImGui::SetNextItemWidth(-1.0f);
                if (ImGui::Combo("##auto", &mode, poe::kFlaskAutoModeCombo)) {
                    std::lock_guard<std::mutex> lock(mu_);
                    flask_auto_.slot[static_cast<std::size_t>(slot.index)] =
                        static_cast<poe::FlaskAutoMode>(mode);
                }
                if (mode ==
                    static_cast<int>(poe::FlaskAutoMode::RecastExpired)) {
                    bool combat = true;
                    {
                        std::lock_guard<std::mutex> lock(mu_);
                        combat = flask_auto_
                                     .require_activity[static_cast<std::size_t>(
                                         slot.index)];
                    }
                    if (ImGui::Checkbox("only while moving near enemies",
                                        &combat)) {
                        std::lock_guard<std::mutex> lock(mu_);
                        flask_auto_.require_activity[static_cast<std::size_t>(
                            slot.index)] = combat;
                    }
                }
            }
            ImGui::PopID();
        }
    }

        ImGui::EndTabItem();
    }

    if (ImGui::BeginTabItem("Debug")) {
        draw_radar(activity);
        ImGui::Separator();
        if (activity.valid) {
            ImGui::TextDisabled(
                "grid %d,%d  alliance 0x%X  awake %d  walked %d  nearby %d",
                activity.grid_x, activity.grid_y, activity.alliance,
                activity.awake_count, activity.walked_count,
                activity.nearby_count);
        }
        ImGui::Separator();
        draw_status_effects(buffs);
        ImGui::EndTabItem();
    }
    ImGui::EndTabBar();

    ImGui::End();
}

}  // namespace gui
