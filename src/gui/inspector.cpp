#include "gui/inspector.hpp"

#include "imgui.h"

#include <cstdio>
#include <string>
#include <string_view>

namespace gui {
namespace {

std::string utf8_from_wide(std::wstring_view wide) {
    if (wide.empty()) {
        return {};
    }
    const int bytes =
        WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), nullptr, 0, nullptr, nullptr);
    if (bytes <= 0) {
        return {};
    }
    std::string out(static_cast<std::size_t>(bytes), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide.data(), static_cast<int>(wide.size()), out.data(), bytes, nullptr, nullptr);
    return out;
}

void draw_vital(const char* label, const poe::VitalPool& pool, const ImVec4& color) {
    ImGui::Text("%s", label);
    ImGui::SameLine(72.0f);

    const int reserved = pool.reserved();
    const int unused = pool.unused();
    char overlay[96];
    if (reserved > 0) {
        std::snprintf(overlay, sizeof(overlay), "%d / %d   unused %d  reserved %d", pool.current, pool.max,
                      unused, reserved);
    } else {
        std::snprintf(overlay, sizeof(overlay), "%d / %d", pool.current, pool.max);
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
        dl->AddRectFilled(pos, ImVec2(pos.x + cur_w, maxp.y), ImGui::ColorConvertFloat4ToU32(color), 3.0f);
    }
    if (res_w > 0.5f) {
        const ImVec4 reserved_color(color.x * 0.22f, color.y * 0.16f, color.z * 0.28f, 0.95f);
        dl->AddRectFilled(ImVec2(maxp.x - res_w, pos.y), maxp, ImGui::ColorConvertFloat4ToU32(reserved_color),
                          3.0f);
    }

    const ImVec2 text_size = ImGui::CalcTextSize(overlay);
    dl->AddText(ImVec2(pos.x + (size.x - text_size.x) * 0.5f, pos.y + (size.y - text_size.y) * 0.5f),
                ImGui::GetColorU32(ImGuiCol_Text), overlay);

    ImGui::Dummy(size);
}

} // namespace

void Inspector::try_attach() {
    const auto now = std::chrono::steady_clock::now();
    if (proc_.is_open() || now < next_attach_) {
        return;
    }
    next_attach_ = now + std::chrono::seconds(1);
    if (proc_.attach_by_name(exe_) || proc_.attach_by_name(L"PathOfExile.exe")) {
        status_ = "Attached — waiting for instance…";
        locator_.reset();
        player_.reset();
        flasks_.reset();
        buffs_.reset();
        next_poll_ = {};
        next_aob_ = {};
        return;
    }
    status_ = "Waiting for Path of Exile…";
}

void Inspector::poll() {
    if (!proc_.is_open()) {
        return;
    }
    const auto now = std::chrono::steady_clock::now();
    if (now < next_poll_) {
        return;
    }
    next_poll_ = now + std::chrono::milliseconds(100);

    if (!locator_.has_globals()) {
        if (now < next_aob_) {
            return;
        }
        next_aob_ = now + std::chrono::seconds(2);
    }

    player_ = locator_.refresh(proc_);
    if (!player_) {
        flasks_.reset();
        buffs_.reset();
        status_ = "Attached — not in an instance";
        return;
    }
    flasks_ = poe::read_flask_bar(proc_, player_->handle, player_->session);
    buffs_ = poe::read_buffs(proc_, player_->handle);
    status_ = "In instance";
}

void Inspector::tick() {
    if (proc_.is_open()) {
        // Cheap liveness check: image base still readable.
        std::uint8_t probe = 0;
        if (!proc_.read(proc_.image_base(), &probe, 1)) {
            proc_.close();
            locator_.reset();
            player_.reset();
            flasks_.reset();
            buffs_.reset();
            next_aob_ = {};
            status_ = "Process closed — waiting…";
        }
    }
    try_attach();
    poll();
}

void Inspector::draw() {
    const ImGuiViewport* viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(viewport->WorkPos);
    ImGui::SetNextWindowSize(viewport->WorkSize);
    ImGui::Begin("poe", nullptr,
                 ImGuiWindowFlags_NoDecoration | ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoSavedSettings);

    ImGui::TextUnformatted("poe-gui");
    ImGui::SameLine(ImGui::GetWindowWidth() - 148.0f);
    ImGui::Checkbox("always on top", &always_on_top_);

    ImGui::Separator();
    ImGui::TextWrapped("%s", status_.c_str());

    if (proc_.is_open()) {
        ImGui::Text("pid %u  image 0x%llX", proc_.pid(),
                    static_cast<unsigned long long>(proc_.image_base()));
        ImGui::TextUnformatted(utf8_from_wide(proc_.exe_name()).c_str());
    }

    ImGui::Separator();
    if (!player_) {
        ImGui::TextDisabled("No local player");
        ImGui::End();
        return;
    }

    const auto name = utf8_from_wide(player_->name);
    ImGui::Text("Player  %s", name.empty() ? "<none>" : name.c_str());

    if (player_->life) {
        draw_vital("Life", player_->life->life, ImVec4(0.78f, 0.18f, 0.16f, 1.0f));
        draw_vital("Mana", player_->life->mana, ImVec4(0.22f, 0.42f, 0.88f, 1.0f));
        draw_vital("ES", player_->life->es, ImVec4(0.35f, 0.72f, 0.86f, 1.0f));
    } else {
        ImGui::TextDisabled("Life unreadable");
    }

    ImGui::Separator();
    ImGui::TextUnformatted("Flasks");
    if (!flasks_) {
        ImGui::TextDisabled("Flask bar unreadable");
    } else {
        for (const auto& slot : flasks_->slots) {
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
            char overlay[80];
            if (slot.max > 0) {
                std::snprintf(overlay, sizeof(overlay), "%d / %d  (%d uses, %d/use)", slot.current, slot.max,
                              slot.uses, slot.per_use);
            } else {
                std::snprintf(overlay, sizeof(overlay), "%d charges", slot.current);
            }
            const float ratio = slot.max > 0 ? static_cast<float>(slot.current) / static_cast<float>(slot.max) : 0.0f;
            ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(0.82f, 0.62f, 0.18f, 1.0f));
            ImGui::ProgressBar(ratio, ImVec2(-1.0f, 0.0f), overlay);
            ImGui::PopStyleColor();
            ImGui::PopID();
        }
    }

    ImGui::Separator();
    ImGui::TextUnformatted("Status effects");
    if (!buffs_) {
        ImGui::TextDisabled("Buffs unreadable");
    } else if (buffs_->buffs.empty()) {
        ImGui::TextDisabled("None");
    } else {
        int shown = 0;
        for (std::size_t i = 0; i < buffs_->buffs.size(); ++i) {
            const auto& b = buffs_->buffs[i];
            if (b.hidden || b.invisible) {
                continue;
            }
            ImGui::PushID(static_cast<int>(i));
            const char* name = b.name.empty() ? "<unnamed>" : b.name.c_str();
            if (b.charges > 1) {
                ImGui::Text("%s  x%u", name, b.charges);
            } else {
                ImGui::TextUnformatted(name);
            }
            if (b.timed()) {
                char overlay[48];
                std::snprintf(overlay, sizeof(overlay), "%.1f / %.1fs", b.timer, b.max_time);
                const float ratio = b.max_time > 0.0f ? b.timer / b.max_time : 0.0f;
                ImGui::PushStyleColor(ImGuiCol_PlotHistogram, ImVec4(0.55f, 0.72f, 0.38f, 1.0f));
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

    ImGui::End();
}

} // namespace gui
