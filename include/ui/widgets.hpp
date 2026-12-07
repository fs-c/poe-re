#pragma once

#include "model/item.hpp"
#include "game/offsets.hpp"
#include "model/skills.hpp"
#include "sim/config.hpp"
#include "sim/pilot.hpp"

#include "imgui.h"

#include <algorithm>
#include <string>

// Small pieces the windows share.

namespace poe::ui {

inline void tooltip(const char* text) {
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("%s", text);
    }
}

// A tooltip with numbers in it (printf).
template <typename... Args>
void tooltipf(const char* fmt, Args... args) {
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(fmt, args...);
    }
}

[[nodiscard]] inline ImU32 rarity_color(std::uint8_t rarity) {
    switch (rarity) {
        case kRarityUnique:
            return IM_COL32(230, 150, 50, 255);
        case kRarityRare:
            return IM_COL32(230, 210, 70, 255);
        case kRarityMagic:
            return IM_COL32(80, 140, 230, 255);
        default:
            return IM_COL32(220, 70, 55, 255);
    }
}

// A tracked monster: red to kill, orange on the way, grey given up.
[[nodiscard]] inline ImU32 track_color(const sim::TrackView& t, int alpha) {
    return t.gave_up ? IM_COL32(150, 150, 150, alpha)
           : t.policy == sim::TargetPolicy::Kill ? IM_COL32(240, 60, 60, alpha)
                                                 : IM_COL32(255, 160, 50, alpha);
}

// Where the Pilot is heading: cyan along the route, orange otherwise.
[[nodiscard]] inline ImU32 aim_color(sim::PilotMode mode) {
    return mode == sim::PilotMode::Route ? IM_COL32(80, 220, 230, 230)
                                         : IM_COL32(255, 140, 40, 230);
}

[[nodiscard]] inline const char* skill_label(const SkillSnapshot& s) {
    return !s.name.empty() ? s.name.c_str()
           : !s.id_name.empty() ? s.id_name.c_str()
                                : "<unnamed>";
}

// A fraction shown and edited as a percentage.
inline bool percent_slider(const char* label, float* fraction,
                           sim::Limits<float> limits, const char* format) {
    float pct = *fraction * 100.0f;
    if (!ImGui::SliderFloat(label, &pct, limits.min * 100.0f, limits.max * 100.0f,
                            format)) {
        return false;
    }
    *fraction = std::clamp(pct / 100.0f, limits.min, limits.max);
    return true;
}

// One of the bound skills (not Move) that `accept` allows, or none.
template <typename Accept>
bool pick_skill(const char* label, const SkillsSnapshot* skills,
                std::string& selected, Accept&& accept) {
    std::vector<std::string> ids{""};
    std::string names = "none";
    names.push_back('\0');
    int current = 0;
    if (skills != nullptr) {
        for (const auto& s : skills->skills) {
            if (s.id_name.empty() || s.id == kSkillIdMove || !accept(s)) {
                continue;
            }
            if (s.id_name == selected) {
                current = static_cast<int>(ids.size());
            }
            ids.push_back(s.id_name);
            names += skill_label(s);
            names.push_back('\0');
        }
    }
    // Keep a choice whose skill is not bound right now.
    if (!selected.empty() && current == 0) {
        current = static_cast<int>(ids.size());
        ids.push_back(selected);
        names += selected + " (not bound)";
        names.push_back('\0');
    }
    if (!ImGui::Combo(label, &current, names.c_str())) {
        return false;
    }
    selected = ids[static_cast<std::size_t>(current)];
    return true;
}

}  // namespace poe::ui
