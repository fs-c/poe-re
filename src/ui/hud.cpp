#include "ui/hud.hpp"
#include "ui/settings.hpp"

#include "game/offsets.hpp"
#include "game/skills.hpp"
#include "sim/sim.hpp"

#include "imgui.h"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <functional>
#include <memory>
#include <optional>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

namespace poe::ui {
namespace {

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

// Remaining over total, or just the remaining seconds when the total is
// unknown. `full` is the fill shown without a total.
void draw_timer_bar(float remaining, float duration, float full,
                    const ImVec4& color) {
    char overlay[48];
    float ratio = full;
    if (duration > 0.02f) {
        std::snprintf(overlay, sizeof(overlay), "%.1f / %.1fs", remaining,
                      duration);
        ratio = remaining / duration;
    } else {
        std::snprintf(overlay, sizeof(overlay), "%.1fs", remaining);
    }
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, color);
    ImGui::ProgressBar(ratio, ImVec2(-1.0f, 0.0f), overlay);
    ImGui::PopStyleColor();
}

// Buff timer (unless `show_effect` is false) and cooldown under a skill row.
void draw_skill_bars(const poe::SkillSnapshot& s, bool show_effect) {
    if (show_effect && s.effect_active && s.effect_remaining > 0.02f) {
        draw_timer_bar(s.effect_remaining, s.effect_duration, 1.0f,
                       ImVec4(0.55f, 0.72f, 0.38f, 1.0f));
    }
    if (s.on_cooldown || s.cooldown_remaining > 0.02f) {
        draw_timer_bar(s.cooldown_remaining, s.cooldown_duration,
                       s.on_cooldown ? 1.0f : 0.0f,
                       ImVec4(0.72f, 0.45f, 0.22f, 1.0f));
    }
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
        dl->AddCircleFilled(p, 3.0f, hostile_color(h.rarity));
    }
    dl->AddCircleFilled(center, 4.0f, IM_COL32(120, 200, 230, 255));
    dl->AddCircle(center, 4.5f, IM_COL32(230, 240, 250, 220));
    ImGui::TextDisabled(
        "you = cyan  magic = blue  rares = yellow  uniques = orange  +x right, "
        "+y up");
}

// Bound skills, or only those `accept` allows.
bool pick_skill(const char* label,
                const std::optional<poe::SkillsSnapshot>& skills,
                std::string& selected,
                bool (*accept)(const poe::SkillSnapshot&) = nullptr) {
    std::vector<std::string> ids;
    std::string blob = "none";
    blob.push_back('\0');
    int current = 0;
    if (skills) {
        for (const auto& skill : skills->skills) {
            if (skill.id == poe::off::kSkillIdMove || skill.id_name.empty() ||
                (accept != nullptr && !accept(skill))) {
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

    if (!ImGui::Combo(label, &current, blob.c_str())) {
        return false;
    }
    selected = current <= 0 ? std::string{}
                            : ids[static_cast<std::size_t>(current - 1)];
    return true;
}

void draw_pilot_controls(const std::optional<poe::SkillsSnapshot>& skills,
                         poe::sim::Sim& sim) {
    auto cfg = sim.pilot_config();
    bool changed = false;
    ImGui::SeparatorText("Combat");
    changed |= pick_skill("Attack skill", skills, cfg.attack_id);
    float range_world = poe::sim::attack_range_world(cfg.range_cells);
    if (ImGui::SliderFloat("Range", &range_world,
                           poe::sim::kAttackRangeWorldMin,
                           poe::sim::kAttackRangeWorldMax, "%.0f")) {
        cfg.range_cells = poe::sim::attack_range_cells(range_world);
        changed = true;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "World units, same scale as a skill's range. Attacks go out within "
            "it; staying by a target keeps inside it.");
    }
    changed |= ImGui::SliderFloat("Attack pause", &cfg.attack_pause_s,
                                  poe::sim::kAttackPauseMin,
                                  poe::sim::kAttackPauseMax, "%.2f s",
                                  ImGuiSliderFlags_Logarithmic);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Minimum time between attacks. Raise it when the attack only "
            "triggers other skills (spellslinger). Staying by a target strafes "
            "in the time between.");
    }
    changed |= ImGui::SliderFloat("DPS window", &cfg.dps_window_s,
                                  poe::sim::kDpsWindowMin,
                                  poe::sim::kDpsWindowMax, "%.1f s",
                                  ImGuiSliderFlags_Logarithmic);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "How long the damage dealt to a target is averaged over to "
            "estimate how long it will take to kill. Raise it when your "
            "damage is spiky (big hits with gaps). No estimate is made, and "
            "no target given up on it, before a full window has passed since "
            "the first hit.");
    }

    ImGui::SeparatorText("Targets");
    if (ImGui::BeginTable("rarity_rules", 3, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Rarity", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Policy");
        ImGui::TableSetupColumn("Budget");
        for (std::size_t r = 0; r < cfg.rules.size(); ++r) {
            auto& rule = cfg.rules[r];
            ImGui::PushID(static_cast<int>(r));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(poe::sim::kRarityNames[r]);
            ImGui::TableNextColumn();
            int policy = static_cast<int>(rule.policy);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::Combo("##policy", &policy, poe::sim::kTargetPolicyCombo)) {
                rule.policy = poe::sim::target_policy_from_int(policy);
                changed = true;
            }
            ImGui::TableNextColumn();
            if (rule.policy == poe::sim::TargetPolicy::Kill) {
                ImGui::SetNextItemWidth(-1.0f);
                changed |= ImGui::SliderFloat(
                    "##budget", &rule.budget_s, 0.0f, poe::sim::kBudgetMax,
                    rule.budget_s <= 0.0f ? "no limit" : "%.1f s");
                if (ImGui::IsItemHovered()) {
                    ImGui::SetTooltip(
                        "Longest it may take. Given up when spent, or once how "
                        "fast it is dying (or, before the first hit, the damage "
                        "you deal) says it will be. Halved while taking a lot "
                        "of damage.");
                }
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }

    float space = cfg.danger_space * 100.0f;
    float leave = cfg.danger_leave * 100.0f;
    ImGui::SeparatorText("Danger (damage taken per second)");
    if (ImGui::SliderFloat("Keep away", &space,
                           poe::sim::kDangerMin * 100.0f,
                           poe::sim::kDangerMax * 100.0f, "%.0f%%/s")) {
        cfg.danger_space = space / 100.0f;
        changed = true;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Life and energy shield lost per second (of their max, over 2s). "
            "From here stays keep further out, budgets halve, and travel "
            "skills are not cast through monsters.");
    }
    if (ImGui::SliderFloat("Flee", &leave, poe::sim::kDangerMin * 100.0f,
                           poe::sim::kDangerMax * 100.0f, "%.0f%%/s")) {
        cfg.danger_leave = leave / 100.0f;
        changed = true;
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "From here auto-play stops attacking and gets away from the "
            "monsters.");
    }
    if (changed) {
        sim.set_pilot_config(cfg);
        mark_settings_dirty();
    }
}

void draw_loot_controls(poe::sim::Sim& sim) {
    if (!ImGui::CollapsingHeader("Looting")) {
        return;
    }
    auto cfg = sim.pilot_config();
    bool changed = ImGui::Checkbox("Pick up loot", &cfg.loot.enabled);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Left-clicks wanted items on the ground when there is nothing to "
            "fight, nearest first. Two pickups in a row that fail (inventory "
            "full, item out of reach) stop looting until auto-play is started "
            "again.");
    }
    changed |= ImGui::SliderInt("Pickup range", &cfg.loot.range_cells,
                                poe::sim::kLootRangeMin,
                                poe::sim::kLootRangeMax, "%d cells");
    ImGui::TextDisabled(
        "An item is picked up when a row matches it: name and metadata both "
        "(empty is anything, * and ? wildcards, e.g. *Chaos Orb*) and its "
        "rarity at least the one set. No rows, nothing is picked up.");
    int remove = -1;
    if (ImGui::BeginTable("loot_rules", 4, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Name");
        ImGui::TableSetupColumn("Metadata");
        ImGui::TableSetupColumn("Rarity", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableHeadersRow();
        const auto text_cell = [&](const char* id, const char* hint,
                                   std::string& value) {
            char buf[128];
            std::snprintf(buf, sizeof(buf), "%s", value.c_str());
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::InputTextWithHint(id, hint, buf, sizeof(buf))) {
                value = buf;
                return true;
            }
            return false;
        };
        for (std::size_t i = 0; i < cfg.loot.rules.size(); ++i) {
            auto& rule = cfg.loot.rules[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            changed |= text_cell("##name", "*Chaos Orb*", rule.name);
            ImGui::TableNextColumn();
            changed |= text_cell("##path", "*Currency*", rule.path);
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.0f);
            changed |= ImGui::Combo("##rarity", &rule.min_rarity,
                                    "Normal Magic Rare Unique ");
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("x")) {
                remove = static_cast<int>(i);
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (remove >= 0) {
        cfg.loot.rules.erase(cfg.loot.rules.begin() + remove);
        changed = true;
    }
    if (cfg.loot.rules.size() < static_cast<std::size_t>(poe::sim::kMaxLootRules) &&
        ImGui::Button("Add row")) {
        // A new row is picky: rare items and up, until narrowed down.
        cfg.loot.rules.push_back({"", "", 2});
        changed = true;
    }
    if (changed) {
        sim.set_pilot_config(cfg);
        mark_settings_dirty();
    }
}

// Why draw_world last drew nothing, for the panel.
const char* g_world_status = "not called";

void draw_auto_play(const poe::sim::ExploreSnapshot& explore,
                    const poe::sim::PilotSnapshot& pilot,
                    const std::optional<poe::SkillsSnapshot>& skills,
                    poe::sim::Sim& sim, bool* world_overlay) {
    if (ImGui::Button(explore.running ? "Stop (F9)" : "Explore (F9)")) {
        sim.toggle_auto_play();
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Walks until every reachable part of the area has been within the "
            "radius, fighting on the way. Starting again resumes; ground you "
            "walked by hand counts.");
    }
    if (!explore.note.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", explore.note.c_str());
    }
    if (world_overlay != nullptr &&
        ImGui::Checkbox("Draw in the game world", world_overlay)) {
        mark_settings_dirty();
    }
    if (world_overlay != nullptr && *world_overlay) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", g_world_status);
    }
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip(
            "Rings on the ground (attack range, detection range), marks on "
            "tracked monsters (red kill, orange on the way, grey given up) and "
            "the route ahead.");
    }
    if (ImGui::CollapsingHeader("Debug")) {
        if (explore.stop_total > 0) {
            ImGui::TextDisabled("stop %d of %d · %d left · %d cells open",
                                explore.stop_current, explore.stop_total,
                                explore.stops_left, explore.open_left);
            ImGui::TextDisabled("tour %d (%s)%s", explore.tour,
                                explore.tour_reason.c_str(),
                                explore.stuck > 0 ? " · stuck" : "");
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(
                    "The order of the stops is fixed when the tour is planned (a "
                    "short walk through all of them). It is planned again only "
                    "when auto-play is started or the walk grid changes (a door "
                    "opened). Stops whose cells were seen on the way are dropped "
                    "from it, not reordered.");
            }
            if (explore.leg_left > 0.0f) {
                ImGui::TextDisabled("leg: %.0f cells to go · stuck %d/3",
                                    explore.leg_left, explore.stuck);
            }
        }
        if (explore.running) {
            ImGui::TextDisabled("%s%s%s", pilot.mode.c_str(),
                                pilot.note.empty() ? "" : " · ", pilot.note.c_str());
            if (pilot.has_focus) {
                if (pilot.focus_budget_s > 0.0f && pilot.focus_elapsed_s >= 0.0f) {
                    ImGui::TextDisabled("target #%d · budget %.1f/%.0fs",
                                        pilot.focus_id, pilot.focus_elapsed_s,
                                        pilot.focus_budget_s);
                } else {
                    ImGui::TextDisabled("target #%d", pilot.focus_id);
                }
                if (pilot.focus_eta_s >= 0.0f && pilot.focus_eta_s < 1e5f) {
                    ImGui::TextDisabled("target %s · %.0f%% · %.1fs to go",
                                        poe::sim::kRarityNames[pilot.focus_rarity],
                                        pilot.focus_life * 100.0f,
                                        pilot.focus_eta_s);
                } else {
                    ImGui::TextDisabled("target %s · %.0f%%",
                                        poe::sim::kRarityNames[pilot.focus_rarity],
                                        pilot.focus_life * 100.0f);
                }
            }
        }
        ImGui::TextDisabled("damage taken %.0f%%/s · dps %.0f", pilot.danger * 100.0f,
                            pilot.dps);
        if (explore.running) {
            ImGui::TextDisabled("attack %s · blink %s · travel %s%s",
                                pilot.attack_ready ? "ready" : "waiting",
                                pilot.model.blink.usable
                                    ? (pilot.blink_ready ? "ready" : "cooldown")
                                    : "off",
                                pilot.model.travel.usable
                                    ? (pilot.travel_ready ? "ready" : "cooldown")
                                    : "off",
                                pilot.travelling ? " · travelling" : "");
            int kill = 0;
            int way = 0;
            int gave_up = 0;
            for (const auto& t : pilot.tracks) {
                if (t.gave_up) {
                    ++gave_up;
                } else if (t.policy == poe::sim::TargetPolicy::Kill) {
                    ++kill;
                } else if (t.policy == poe::sim::TargetPolicy::OnTheWay) {
                    ++way;
                }
            }
            ImGui::TextDisabled("tracking %d to kill · %d on the way · %d given up",
                                kill, way, gave_up);
        }
        ImGui::TextDisabled("walk %.0f · travel %s · blink %s cells/s",
                            pilot.model.walk.speed,
                            pilot.model.travel.usable ? "on" : "off",
                            pilot.model.blink.usable ? "on" : "off");
        if (ImGui::IsItemHovered() && pilot.model.travel.usable) {
            ImGui::SetTooltip("Travel %.0f cells/s, reach %.0f. Blink reach %.0f, "
                              "every %.1fs.",
                              pilot.model.travel.speed, pilot.model.travel.reach,
                              pilot.model.blink.reach, pilot.model.blink.cooldown_s);
        }
    }

    if (ImGui::CollapsingHeader("Configuration",
                                ImGuiTreeNodeFlags_DefaultOpen)) {
        auto cfg = sim.explore_config();
        ImGui::PushItemWidth(-ImGui::GetFontSize() * 7.0f);
        ImGui::SeparatorText("Exploration");
        if (ImGui::SliderInt("Radius", &cfg.radius,
                             poe::sim::kExploreRadiusMin,
                             poe::sim::kExploreRadiusMax)) {
            sim.set_explore_config(cfg);
            mark_settings_dirty();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Location cells around you that count as explored (23 per "
                "tile). Applies from the next start.");
        }
        if (ImGui::SliderFloat("Input pause", &cfg.manual_pause_s,
                               poe::sim::kManualPauseMin,
                               poe::sim::kManualPauseMax, "%.1f s")) {
            sim.set_explore_config(cfg);
            mark_settings_dirty();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "A click or key press in the game hands control to you. "
                "Auto-play waits this long after your last input.");
        }
        ImGui::SeparatorText("Movement");
        if (pick_skill("Travel", skills, cfg.travel_id,
                       [](const poe::SkillSnapshot& s) { return s.travel; })) {
            sim.set_explore_config(cfg);
            mark_settings_dirty();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Moves along the ground (Shield Charge, Leap Slam). Used "
                "instead of walking along long straight stretches, and the "
                "route is planned with it.");
        }
        if (pick_skill("Blink", skills, cfg.blink_id,
                       [](const poe::SkillSnapshot& s) { return s.blink; })) {
            sim.set_explore_config(cfg);
            mark_settings_dirty();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip(
                "Teleports (Frostblink, Flame Dash). Cast whenever it is "
                "ready, also as the travel skill ends to skip its recovery.");
        }
        draw_pilot_controls(skills, sim);
        draw_loot_controls(sim);
        ImGui::PopItemWidth();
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
                 const std::function<void(SkillUse)>& on_use) {
    if (!skills) {
        ImGui::TextDisabled("Skills unreadable");
        return;
    }
    ImGui::TextDisabled("%zu bound", skills->skills.size());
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
            on_use(SkillUse{s.address, s.control, s.action_index});
        }
        draw_skill_bars(s, !s.aura && !s.warcry);
        ImGui::PopID();
    }
}

void draw_skills_auto(const std::optional<poe::SkillsSnapshot>& skills,
                      const std::function<void(SkillUse)>& on_use,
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
            on_use(SkillUse{s.address, s.control, s.action_index});
        }
        draw_skill_bars(s, !s.warcry);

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
        const auto shown_mode = poe::skill_auto_from_combo(mode);
        if (poe::skill_auto_uses_enemies(shown_mode) &&
            !(s.aura && !s.warcry)) {
            bool only_near = rule.near_enemies;
            if (ImGui::Checkbox("only while near enemies", &only_near)) {
                auto cfg = sim.skill_config();
                cfg.set_near_enemies(s.id_name, only_near);
                sim.set_skill_config(std::move(cfg));
                mark_settings_dirty();
            }
        }
        if (poe::skill_auto_uses_interval(shown_mode)) {
            float interval = rule.interval_s;
            ImGui::SetNextItemWidth(-1.0f);
            const char* fmt = shown_mode == poe::SkillAutoMode::KeepUpOnRares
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
            if (shown_mode == poe::SkillAutoMode::KeepUpOnRares) {
                ImGui::TextDisabled(
                    "aims at the rare's position; recasts on curse duration");
            }
        }
        if (shown_mode == poe::SkillAutoMode::OnDamageTaken) {
            ImGui::TextDisabled(sim.character_config().es_counts_against_mana
                                    ? "casts when life drops"
                                    : "casts when life or energy shield drops");
        }
        if (shown_mode == poe::SkillAutoMode::KeepUp && !s.warcry && !s.aura &&
            !s.effect_active) {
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

        const bool keep_up =
            cfg.rule_for_slot(slot).mode == poe::FlaskAutoMode::KeepUp;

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
            const bool other_keep_up =
                cfg.rule_for_slot(other).mode == poe::FlaskAutoMode::KeepUp;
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

// Auto-play state along the bottom of the map. Returns its height.
float draw_map_status(const poe::sim::ExploreSnapshot& explore,
                      const poe::sim::PilotSnapshot& pilot, float op) {
    char state[96];
    ImU32 color = IM_COL32(150, 150, 150, 255);
    if (explore.running && explore.manual_left_s > 0.0f) {
        std::snprintf(state, sizeof(state), "manual · resumes in %.1fs",
                      explore.manual_left_s);
        color = IM_COL32(120, 200, 240, 255);
    } else if (explore.running && pilot.mode != "route") {
        std::snprintf(state, sizeof(state), "%s%s%s", pilot.mode.c_str(),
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
        if (v >= 1000.0f) {
            std::snprintf(out, size, "%.1fk", v / 1000.0f);
        } else {
            std::snprintf(out, size, "%.0f", v);
        }
    };
    if (explore.running) {
        // Damage dealt to the focus now, the average learned from kills, and
        // what comes in.
        char now_dps[16];
        char avg_dps[16];
        amount(pilot.has_focus ? pilot.focus_dps : 0.0f, now_dps, sizeof(now_dps));
        amount(pilot.dps, avg_dps, sizeof(avg_dps));
        n += std::snprintf(progress + n, sizeof(progress) - n,
                           "dps %s (avg %s) · hit %.0f%%/s · ", now_dps, avg_dps,
                           pilot.danger * 100.0f);
    }
    if (const int seen = explore.covered + explore.open_left; seen > 0) {
        if (explore.stop_current > 0) {
            std::snprintf(progress + n, sizeof(progress) - n, "stop %d/%d · %d%%",
                          explore.stop_current, explore.stop_total,
                          explore.covered * 100 / seen);
        } else {
            std::snprintf(progress + n, sizeof(progress) - n, "%d%%",
                          explore.covered * 100 / seen);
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
    dl->PushClipRect(top, ImVec2(pos.x + size.x - right - 12.0f, pos.y + size.y),
                     true);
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
    const std::shared_ptr<const poe::WalkMap>& walk, int level) {
    static std::shared_ptr<const poe::WalkMap> cached;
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
                    mesh[open[o]].w == (end - cx) * step &&
                    mesh[open[o]].n == n) {
                    mesh[open[o]].h += step;
                    next.push_back(open[o]);
                } else {
                    mesh.push_back({cx * step, cy * step, (end - cx) * step,
                                    step, n});
                    next.push_back(mesh.size() - 1);
                }
            }
            cx = end;
        }
        open.swap(next);
    }
    return mesh;
}

}  // namespace

void draw_map(const sim::FrameSnapshot& snap, float* opacity,
              bool* align_camera) {
    const auto& activity = snap.activity;
    const auto& explore = snap.explore;
    const auto& pilot = snap.pilot;

    struct View {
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
    static View view;

    const float op =
        std::clamp(opacity != nullptr ? *opacity : 0.60f, 0.20f, 1.0f);
    const int terrain_a =
        std::clamp(static_cast<int>(op * 255.0f + 0.5f), 0, 255);
    const bool ctrl = ImGui::GetIO().KeyCtrl;

    const ImVec2 display = ImGui::GetIO().DisplaySize;
    ImGui::SetNextWindowSize(ImVec2(300.0f, 300.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(
        ImVec2((std::max)(display.x - 320.0f, 20.0f), 20.0f),
        ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowSizeConstraints(
        ImVec2(160.0f, 160.0f),
        ImVec2((std::max)(display.x, 160.0f), (std::max)(display.y, 160.0f)));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowPadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_WindowBorderSize, 1.0f);
    ImGui::PushStyleColor(ImGuiCol_Border, ImVec4(0.62f, 0.70f, 0.62f, op));
    ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar |
                             ImGuiWindowFlags_NoScrollbar |
                             ImGuiWindowFlags_NoScrollWithMouse |
                             ImGuiWindowFlags_NoCollapse |
                             ImGuiWindowFlags_NoBackground |
                             ImGuiWindowFlags_NoFocusOnAppearing |
                             ImGuiWindowFlags_NoNav;
    // Clicks pass through unless Ctrl is held. The options popup is its own
    // window, so it still takes input after it is opened.
    if (!ctrl) {
        flags |= ImGuiWindowFlags_NoInputs;
    }
    if (!ImGui::Begin("Map", nullptr, flags)) {
        ImGui::PopStyleVar(2);
        ImGui::PopStyleColor();
        ImGui::End();
        return;
    }
    ImGui::PopStyleVar(2);
    ImGui::PopStyleColor();

    const auto walk = activity.walk;
    if (!walk || !walk->valid || walk->width <= 0 ||
        walk->height <= 0) {
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const float view_w = (std::max)(avail.x, 32.0f);
        const float view_h = (std::max)(avail.y, 32.0f);
        ImGui::SetNextItemAllowOverlap();
        ImGui::InvisibleButton(
            "##mapempty", ImVec2(view_w, view_h),
            ImGuiButtonFlags_MouseButtonLeft |
                ImGuiButtonFlags_MouseButtonRight);
        if (ImGui::IsItemActive() &&
            ImGui::IsMouseDragging(ImGuiMouseButton_Right)) {
            ImVec2 pos = ImGui::GetWindowPos();
            const ImVec2 delta = ImGui::GetIO().MouseDelta;
            pos.x += delta.x;
            pos.y += delta.y;
            ImGui::SetWindowPos(pos);
        }
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(origin,
                          ImVec2(origin.x + view_w, origin.y + view_h),
                          IM_COL32(12, 12, 14, terrain_a));
        dl->AddText(ImVec2(origin.x + 8.0f, origin.y + 28.0f),
                    IM_COL32(220, 220, 220, 230),
                    "walk grid unreadable");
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

        // Screen-right and screen-up, as unit vectors in grid space.
        // Yaw 0 looks along +X+Y, a quarter turn past +X.
        struct Axes {
            float rx = 1.0f;
            float ry = 0.0f;
            float ux = 0.0f;
            float uy = 1.0f;
        };
        Axes axes;
        if (align_camera != nullptr && *align_camera && snap.camera) {
            constexpr float kQuarterTurn = 0.7853981633974483f;
            const float phi = snap.camera->yaw + kQuarterTurn;
            const float c = std::cos(phi);
            const float s = std::sin(phi);
            axes.rx = s;
            axes.ry = -c;
            axes.ux = c;
            axes.uy = s;
        }
        const auto view_to_grid = [&](float vx, float vy, float& gx, float& gy) {
            gx = vx * axes.rx + vy * axes.ux;
            gy = vx * axes.ry + vy * axes.uy;
        };

        const ImVec2 avail = ImGui::GetContentRegionAvail();
        const float view_w = (std::max)(avail.x, 32.0f);
        const float view_h = (std::max)(avail.y, 32.0f);
        const ImVec2 origin = ImGui::GetCursorScreenPos();
        ImGui::SetNextItemAllowOverlap();
        ImGui::InvisibleButton(
            "##mapview", ImVec2(view_w, view_h),
            ImGuiButtonFlags_MouseButtonLeft |
                ImGuiButtonFlags_MouseButtonRight);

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
                    const float vx =
                        (mouse.x - (origin.x + view_w * 0.5f)) / old;
                    const float vy =
                        ((origin.y + view_h * 0.5f) - mouse.y) / old;
                    const float vx2 =
                        (mouse.x - (origin.x + view_w * 0.5f)) / view.zoom;
                    const float vy2 =
                        ((origin.y + view_h * 0.5f) - mouse.y) / view.zoom;
                    float dgx = 0.0f;
                    float dgy = 0.0f;
                    view_to_grid(vx - vx2, vy - vy2, dgx, dgy);
                    view.center_x += dgx;
                    view.center_y += dgy;
                    if (!zoom_out) {
                        view.follow = false;
                    }
                }
            }
        }
        if (ImGui::IsItemActive() &&
            ImGui::IsMouseDragging(ImGuiMouseButton_Left)) {
            const ImVec2 delta = ImGui::GetIO().MouseDelta;
            float dgx = 0.0f;
            float dgy = 0.0f;
            view_to_grid(delta.x / view.zoom, -delta.y / view.zoom, dgx, dgy);
            view.center_x -= dgx;
            view.center_y -= dgy;
            view.follow = false;
        }
        if (ImGui::IsItemActive() &&
            ImGui::IsMouseDragging(ImGuiMouseButton_Right)) {
            ImVec2 pos = ImGui::GetWindowPos();
            const ImVec2 delta = ImGui::GetIO().MouseDelta;
            pos.x += delta.x;
            pos.y += delta.y;
            ImGui::SetWindowPos(pos);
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
                          IM_COL32(12, 12, 14, terrain_a));

        const float half_w = view_w * 0.5f;
        const float half_h = view_h * 0.5f;
        const float reach_x = half_w / view.zoom;
        const float reach_y = half_h / view.zoom;
        float min_gx = view.center_x;
        float max_gx = view.center_x;
        float min_gy = view.center_y;
        float max_gy = view.center_y;
        const auto span = [&](float vx, float vy) {
            float dx = 0.0f;
            float dy = 0.0f;
            view_to_grid(vx, vy, dx, dy);
            const float gx = view.center_x + dx;
            const float gy = view.center_y + dy;
            min_gx = (std::min)(min_gx, gx);
            max_gx = (std::max)(max_gx, gx);
            min_gy = (std::min)(min_gy, gy);
            max_gy = (std::max)(max_gy, gy);
        };
        span(-reach_x, -reach_y);
        span(reach_x, -reach_y);
        span(reach_x, reach_y);
        span(-reach_x, reach_y);
        const int x_first = static_cast<int>(std::floor(min_gx)) - 1;
        const int x_last = static_cast<int>(std::ceil(max_gx)) + 1;
        const int y_first = static_cast<int>(std::floor(min_gy)) - 1;
        const int y_last = static_cast<int>(std::ceil(max_gy)) + 1;

        auto to_screen = [&](float gx, float gy) {
            const float dx = gx - view.center_x;
            const float dy = gy - view.center_y;
            const float vx = dx * axes.rx + dy * axes.ry;
            const float vy = dx * axes.ux + dy * axes.uy;
            return ImVec2(origin.x + half_w + vx * view.zoom,
                          origin.y + half_h - vy * view.zoom);
        };

        auto walk_color = [terrain_a](std::uint8_t n) {
            const int g = 42 + static_cast<int>(n) * 8;
            return IM_COL32(28, (std::min)(g, 160), 36, terrain_a);
        };
        // Coarsest level whose blocks are still at least a pixel wide.
        int level = 0;
        while (level < kMaxTerrainLevel &&
               static_cast<float>(2 << level) * view.zoom <= 2.0f) {
            ++level;
        }
        for (const TerrainRect& r : terrain_mesh(walk, level)) {
            if (r.x + r.w < x_first || r.x > x_last || r.y + r.h < y_first ||
                r.y > y_last) {
                continue;
            }
            const float x0 = static_cast<float>(r.x);
            const float x1 = static_cast<float>(r.x + r.w);
            const float y0 = static_cast<float>(r.y);
            const float y1 = static_cast<float>(r.y + r.h);
            dl->AddQuadFilled(to_screen(x0, y1), to_screen(x1, y1),
                              to_screen(x1, y0), to_screen(x0, y0),
                              walk_color(r.n));
        }

        if (view.coverage && explore.cover_w > 0) {
            // One quad per cover cell in view. Runs of the same state merge.
            constexpr int kCell = poe::sim::kCoverBlock;
            const int cx0 = std::max(0, x_first / kCell);
            const int cx1 = std::min(explore.cover_w - 1, x_last / kCell);
            const int cy0 = std::max(0, y_first / kCell);
            const int cy1 = std::min(explore.cover_h - 1, y_last / kCell);
            // A run is the cell's state, and its owner while showing areas.
            const auto cell_key = [&](int cx, int cy) -> std::uint32_t {
                const std::size_t i =
                    static_cast<std::size_t>(cy * explore.cover_w + cx);
                const std::uint32_t owner = view.areas ? explore.owner[i] : 0;
                return owner << 8 | explore.cover[i];
            };
            const auto cover_color = [&](std::uint32_t key) -> ImU32 {
                const auto state = static_cast<poe::sim::CoverState>(key & 0xFF);
                if (const std::uint32_t owner = key >> 8;
                    owner != 0 && state != poe::sim::CoverState::None) {
                    // Golden-ratio hues keep neighbouring stops apart. Seen
                    // cells are fainter than ones still to visit.
                    float r = 0.0f;
                    float g = 0.0f;
                    float b = 0.0f;
                    ImGui::ColorConvertHSVtoRGB(
                        std::fmod(static_cast<float>(owner) * 0.618034f, 1.0f),
                        0.65f, 1.0f, r, g, b);
                    const float a =
                        state == poe::sim::CoverState::Open ? 120.0f : 55.0f;
                    return IM_COL32(static_cast<int>(r * 255),
                                    static_cast<int>(g * 255),
                                    static_cast<int>(b * 255),
                                    static_cast<int>(a * op));
                }
                switch (state) {
                    case poe::sim::CoverState::Open:
                        return IM_COL32(230, 140, 50, static_cast<int>(90 * op));
                    case poe::sim::CoverState::Covered:
                        return IM_COL32(70, 130, 210, static_cast<int>(60 * op));
                    case poe::sim::CoverState::Skipped:
                        return IM_COL32(220, 50, 50, static_cast<int>(110 * op));
                    default:
                        return 0;
                }
            };
            for (int cy = cy0; cy <= cy1; ++cy) {
                int run_x = cx0;
                std::uint32_t run = 0;
                const auto flush = [&](int end_x) {
                    const ImU32 color = cover_color(run);
                    if (color == 0 || end_x <= run_x) {
                        return;
                    }
                    const float x0 = static_cast<float>(run_x * kCell);
                    const float x1 = static_cast<float>(end_x * kCell);
                    const float y0 = static_cast<float>(cy * kCell);
                    const float y1 = static_cast<float>((cy + 1) * kCell);
                    dl->AddQuadFilled(to_screen(x0, y1), to_screen(x1, y1),
                                      to_screen(x1, y0), to_screen(x0, y0),
                                      color);
                };
                for (int cx = cx0; cx <= cx1; ++cx) {
                    const std::uint32_t key = cell_key(cx, cy);
                    if (key != run) {
                        flush(cx);
                        run_x = cx;
                        run = key;
                    }
                }
                flush(cx1 + 1);
            }
        }
        const auto centre = [&](poe::sim::GridPoint p) {
            return to_screen(static_cast<float>(p.x) + 0.5f,
                             static_cast<float>(p.y) + 0.5f);
        };
        {
            // The tour in its walking order: pending stops numbered and joined
            // from the end of the current leg; finished ones dim (seen on the
            // way grey, given up red).
            const float r = (std::max)(view.zoom * 3.0f, 3.0f);
            std::vector<ImVec2> order;
            int last_number = -1;
            if (!explore.path.empty()) {
                order.push_back(centre(explore.path.back()));
            }
            for (const auto& stop : explore.stops) {
                const ImVec2 at = centre(stop.at);
                switch (stop.state) {
                    case poe::sim::StopState::Pending: {
                        const bool current = stop.number == explore.stop_current;
                        if (!current || order.empty()) {
                            // The planned walk from the stop before, when that
                            // is still ahead; straight from wherever else.
                            if (!order.empty() && stop.number == last_number + 1) {
                                for (const auto& p : stop.link) {
                                    order.push_back(centre(p));
                                }
                            }
                            order.push_back(at);
                        }
                        last_number = stop.number;
                        dl->AddCircle(at, r,
                                      current ? IM_COL32(255, 235, 120, 255)
                                              : IM_COL32(255, 210, 70, 170),
                                      12, current ? 2.0f : 1.0f);
                        break;
                    }
                    case poe::sim::StopState::Reached:
                        dl->AddCircleFilled(at, r * 0.5f,
                                            IM_COL32(120, 220, 120, 120));
                        break;
                    case poe::sim::StopState::Passed:
                        dl->AddCircleFilled(at, r * 0.5f,
                                            IM_COL32(150, 150, 150, 110));
                        break;
                    case poe::sim::StopState::Skipped:
                        dl->AddCircleFilled(at, r * 0.5f,
                                            IM_COL32(230, 60, 60, 170));
                        break;
                }
            }
            if (order.size() >= 2) {
                dl->AddPolyline(order.data(), static_cast<int>(order.size()),
                                IM_COL32(255, 210, 70, 70), ImDrawFlags_None,
                                1.0f);
            }
            char label[16];
            for (const auto& stop : explore.stops) {
                if (stop.state != poe::sim::StopState::Pending) {
                    continue;
                }
                std::snprintf(label, sizeof(label), "%d", stop.number);
                const ImVec2 at = centre(stop.at);
                dl->AddText(ImVec2(at.x + r + 2.0f, at.y - r - 2.0f),
                            stop.number == explore.stop_current
                                ? IM_COL32(255, 245, 170, 255)
                                : IM_COL32(255, 210, 70, 200),
                            label);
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
        if (pilot.has_aim && activity.valid) {
            // Cyan along the route, orange in a fight.
            const ImU32 color = pilot.mode == "route"
                                    ? IM_COL32(80, 220, 230, 230)
                                    : IM_COL32(255, 140, 40, 230);
            const ImVec2 to = centre(pilot.aim);
            dl->AddLine(centre({activity.grid_x, activity.grid_y}), to, color,
                        2.0f);
            dl->AddCircle(to, (std::max)(view.zoom * 1.2f, 4.0f), color, 16,
                          1.5f);
        }
        if (explore.running && activity.valid && pilot.range > 0.0f) {
            // Attack range, and the green/red of whether an attack could go out.
            dl->AddCircle(centre({activity.grid_x, activity.grid_y}),
                          pilot.range * view.zoom,
                          pilot.attack_ready ? IM_COL32(120, 220, 120, 90)
                                             : IM_COL32(220, 120, 120, 70),
                          48, 1.0f);
        }
        if (activity.valid && explore.radius > 0) {
            // What counts as seen. Map only: too large for the world.
            dl->AddCircle(centre({activity.grid_x, activity.grid_y}),
                          static_cast<float>(explore.radius) * view.zoom,
                          IM_COL32(70, 130, 210, 110), 64, 1.0f);
        }
        if (explore.running && activity.valid) {
            // Detection: the monsters the Pilot tracks are within this.
            dl->AddCircle(centre({activity.grid_x, activity.grid_y}),
                          static_cast<float>(poe::kFightRange) * view.zoom,
                          IM_COL32(110, 150, 240, 60), 96, 1.0f);
        }
        for (const auto& t : pilot.tracks) {
            // Kill red, on-the-way orange, ignored not shown; given up grey.
            if (t.policy == poe::sim::TargetPolicy::Ignore) {
                continue;
            }
            const ImU32 color =
                t.gave_up ? IM_COL32(150, 150, 150, 200)
                : t.policy == poe::sim::TargetPolicy::Kill
                    ? IM_COL32(240, 60, 60, 200)
                    : IM_COL32(255, 160, 50, 200);
            dl->AddCircle(centre(t.at), (std::max)(view.zoom * 1.6f, 5.0f), color,
                          12, 1.0f);
        }
        if (pilot.has_focus) {
            if (activity.valid) {
                dl->AddLine(centre({activity.grid_x, activity.grid_y}),
                            centre(pilot.focus), IM_COL32(240, 60, 60, 120),
                            1.0f);
            }
            dl->AddCircle(centre(pilot.focus), (std::max)(view.zoom * 2.5f, 7.0f),
                          IM_COL32(240, 60, 60, 255), 20, 2.0f);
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

    const float status_h = draw_map_status(explore, pilot, op);
    if (ctrl && ImGui::IsWindowHovered()) {
        const ImVec2 pos = ImGui::GetWindowPos();
        const ImVec2 size = ImGui::GetWindowSize();
        const char* hint = "drag pan    right-drag move    wheel zoom";
        const ImVec2 text =
            ImVec2(pos.x + 8.0f, pos.y + size.y - status_h - 18.0f);
        const ImVec2 text_size = ImGui::CalcTextSize(hint);
        ImDrawList* dl = ImGui::GetWindowDrawList();
        dl->AddRectFilled(ImVec2(text.x - 4.0f, text.y - 1.0f),
                          ImVec2(text.x + text_size.x + 4.0f, text.y + text_size.y + 1.0f),
                          IM_COL32(8, 8, 10, 170));
        dl->AddText(text, IM_COL32(235, 235, 235, 230), hint);
    }

    const ImVec2 frame = ImGui::GetWindowPos();
    ImGui::SetCursorScreenPos(ImVec2(frame.x + 6.0f, frame.y + 6.0f));
    ImGui::PushStyleColor(ImGuiCol_Button,
                          ImVec4(0.05f, 0.06f, 0.07f, ctrl ? 0.92f : 0.45f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered,
                          ImVec4(0.16f, 0.18f, 0.20f, 0.95f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive,
                          ImVec4(0.24f, 0.26f, 0.30f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_Text,
                          ImVec4(0.94f, 0.94f, 0.94f, ctrl ? 1.0f : 0.75f));
    if (ImGui::SmallButton("menu")) {
        ImGui::OpenPopup("map_options");
    }
    ImGui::PopStyleColor(4);
    if (ImGui::IsItemHovered()) {
        ImGui::SetTooltip("Hold Ctrl, then click");
    }
    if (ImGui::BeginPopup("map_options")) {
        ImGui::TextDisabled("Hold Ctrl to pan, zoom, and open this menu");
        const bool have_grid =
            walk && walk->valid && walk->width > 0 && walk->height > 0;
        if (ImGui::Button("Fit") && have_grid) {
            view.follow = false;
            const float avail_w = (std::max)(view.canvas_w, 64.0f);
            const float avail_h = (std::max)(view.canvas_h, 64.0f);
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
        ImGui::Checkbox("follow", &view.follow);
        ImGui::SameLine();
        ImGui::Checkbox("coverage", &view.coverage);
        ImGui::SameLine();
        ImGui::Checkbox("areas", &view.areas);
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("colour coverage by the stop that sees each cell");
        }
        ImGui::SameLine();
        bool camera = align_camera != nullptr && *align_camera;
        if (ImGui::Checkbox("camera", &camera)) {
            if (align_camera != nullptr) {
                *align_camera = camera;
            }
            mark_settings_dirty();
        }
        if (ImGui::IsItemHovered()) {
            ImGui::SetTooltip("rotate to match the game camera");
        }
        ImGui::SetNextItemWidth(220.0f);
        ImGui::SliderFloat("##zoom", &view.zoom, 0.15f, 24.0f, "zoom %.2f",
                           ImGuiSliderFlags_Logarithmic);
        float pct = op * 100.0f;
        ImGui::SetNextItemWidth(220.0f);
        if (ImGui::SliderFloat("##opacity", &pct, 20.0f, 100.0f,
                               "opacity %.0f%%")) {
            if (opacity != nullptr) {
                *opacity = pct / 100.0f;
            }
            mark_settings_dirty();
        }
        if (have_grid) {
            ImGui::TextDisabled("%d\u00d7%d tiles \u00b7 %d\u00d7%d cells",
                                walk->tile_cols, walk->tile_rows, walk->width,
                                walk->height);
            ImGui::TextDisabled("%zu pois \u00b7 %zu hostiles",
                                activity.pois.size(),
                                activity.map_hostiles.size());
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
        ImGui::TextDisabled("Ctrl+drag pan \u00b7 right-drag move \u00b7 wheel zoom");
        ImGui::EndPopup();
    }

    ImGui::End();
}

void draw_world(const sim::FrameSnapshot& snap,
                const std::optional<sim::Sim::LiveView>& live) {
    const auto& activity = snap.activity;
    g_world_status = "drawing";
    if (!live) {
        g_world_status = "no camera read";
        return;
    }
    if (!activity.valid) {
        g_world_status = "no activity data";
        return;
    }
    const poe::CameraSnapshot& cam = live->camera;
    const ImVec2 size = ImGui::GetIO().DisplaySize;
    ImDrawList* dl = ImGui::GetBackgroundDrawList();

    // Everything lies on the ground under the player: heights are not read.
    const float z = cam.ground_z;
    const auto ground = [&](float wx, float wy, ImVec2* out) {
        return cam.project(wx, wy, z, size.x, size.y, &out->x, &out->y);
    };
    const auto cell_world = [](int g) {
        return (static_cast<float>(g) + 0.5f) * poe::kTileWorld;
    };
    const auto ring = [&](float cx, float cy, float cells, ImU32 color,
                          float thickness) {
        constexpr int kSegments = 72;
        ImVec2 prev{};
        bool have_prev = false;
        for (int i = 0; i <= kSegments; ++i) {
            const float a = 6.2831853f * static_cast<float>(i) / kSegments;
            ImVec2 p{};
            const bool ok = ground(cx + std::cos(a) * cells * poe::kTileWorld,
                                   cy + std::sin(a) * cells * poe::kTileWorld, &p);
            if (ok && have_prev) {
                dl->AddLine(prev, p, color, thickness);
            }
            prev = p;
            have_prev = ok;
        }
    };

    const auto& pilot = snap.pilot;
    const auto& explore = snap.explore;
    const float px = live->x;
    const float py = live->y;
    {
        static char status[96];
        ImVec2 at{};
        if (ground(px, py, &at)) {
            std::snprintf(status, sizeof(status),
                          "drawing · player at %.0f,%.0f of %.0fx%.0f", at.x,
                          at.y, size.x, size.y);
        } else {
            std::snprintf(status, sizeof(status), "player behind the camera");
        }
        g_world_status = status;
    }
    if (pilot.range > 0.0f) {
        ring(px, py, pilot.range,
             pilot.attack_ready ? IM_COL32(120, 220, 120, 170)
                                : IM_COL32(220, 120, 120, 140),
             1.5f);
    }
    ring(px, py, static_cast<float>(poe::kFightRange), IM_COL32(110, 150, 240, 90),
         1.0f);

    // The route ahead.
    ImVec2 prev{};
    bool have_prev = false;
    for (const auto& p : explore.path) {
        ImVec2 at{};
        const bool ok = ground(cell_world(p.x), cell_world(p.y), &at);
        if (ok && have_prev) {
            dl->AddLine(prev, at, IM_COL32(255, 210, 70, 200), 2.0f);
        }
        prev = at;
        have_prev = ok;
    }

    // The id is the one in the log. Ignored monsters get only a dim id.
    const auto label = [&](float wx, float wy, const char* text, ImU32 color) {
        ImVec2 at{};
        if (ground(wx, wy, &at)) {
            at.x += 8.0f;
            at.y -= 6.0f;
            dl->AddText(ImVec2(at.x + 1.0f, at.y + 1.0f), IM_COL32(0, 0, 0, 200),
                        text);
            dl->AddText(at, color, text);
        }
    };
    for (const auto& t : pilot.tracks) {
        char text[48];
        std::snprintf(text, sizeof(text), "#%d", t.id);
        if (t.policy == poe::sim::TargetPolicy::Ignore) {
            label(cell_world(t.at.x), cell_world(t.at.y), text,
                  IM_COL32(160, 160, 160, 150));
            continue;
        }
        const ImU32 color = t.gave_up ? IM_COL32(150, 150, 150, 200)
                            : t.policy == poe::sim::TargetPolicy::Kill
                                ? IM_COL32(240, 60, 60, 230)
                                : IM_COL32(255, 160, 50, 230);
        ring(cell_world(t.at.x), cell_world(t.at.y), 2.0f, color, 2.0f);
        if (pilot.has_focus && t.id == pilot.focus_id &&
            pilot.focus_elapsed_s >= 0.0f) {
            // Budget used, when it has one.
            if (pilot.focus_budget_s > 0.0f) {
                std::snprintf(text, sizeof(text), "#%d  %.1f/%.0fs", t.id,
                              pilot.focus_elapsed_s, pilot.focus_budget_s);
            } else {
                std::snprintf(text, sizeof(text), "#%d  %.1fs", t.id,
                              pilot.focus_elapsed_s);
            }
        }
        label(cell_world(t.at.x), cell_world(t.at.y), text, color);
    }
    if (pilot.has_focus) {
        ring(cell_world(pilot.focus.x), cell_world(pilot.focus.y), 3.0f,
             IM_COL32(255, 255, 255, 255), 2.5f);
        ImVec2 from{};
        ImVec2 to{};
        if (ground(px, py, &from) &&
            ground(cell_world(pilot.focus.x), cell_world(pilot.focus.y), &to)) {
            dl->AddLine(from, to, IM_COL32(240, 60, 60, 120), 1.5f);
        }
    }
    if (pilot.has_aim) {
        ImVec2 aim{};
        if (ground(cell_world(pilot.aim.x), cell_world(pilot.aim.y), &aim)) {
            const ImU32 color = pilot.mode == "route"
                                    ? IM_COL32(80, 220, 230, 230)
                                    : IM_COL32(255, 140, 40, 230);
            dl->AddCircle(aim, 6.0f, color, 16, 2.0f);
        }
    }
}

void draw(const sim::FrameSnapshot& snap,
          sim::Sim& sim,
          const HudCallbacks& cb) {
    if (sim.take_config_dirty()) {
        mark_settings_dirty();
    }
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
        ImGui::TextDisabled("F9 auto-play · F10 overlay · F11 map");
        if (!ImGui::BeginTabBar("##hud_tabs")) {
            ImGui::EndChild();
            ImGui::End();
            return;
        }
        if (ImGui::BeginTabItem("Flasks")) {
            auto pause_cfg = sim.pause_config();
            bool enabled = pause_cfg.enabled;
            float pct = pause_cfg.threshold * 100.0f;
            // The ID after ## stays fixed while the shown label changes.
            const char* pause_label =
                sim.character_config().es_counts_against_mana
                    ? "Auto-pause at low Life##pause"
                    : "Auto-pause at low Life+ES##pause";
            if (ImGui::Checkbox(pause_label, &enabled)) {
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
                    const auto flask_rule = flask_cfg.rule_for_slot(slot);
                    int mode = poe::flask_auto_combo_index(flask_rule.mode);
                    ImGui::TextUnformatted("Auto");
                    ImGui::SameLine();
                    ImGui::SetNextItemWidth(-1.0f);
                    if (ImGui::Combo("##auto", &mode,
                                     poe::kFlaskAutoModeCombo)) {
                        flask_cfg.set_mode(slot, poe::flask_auto_from_combo(mode));
                        sim.set_flask_config(flask_cfg);
                        mark_settings_dirty();
                    }
                    const auto auto_mode = poe::flask_auto_from_combo(mode);
                    if (poe::flask_auto_uses_enemies(auto_mode)) {
                        bool only_near = flask_rule.near_enemies;
                        if (ImGui::Checkbox("only while near enemies",
                                            &only_near)) {
                            flask_cfg.set_near_enemies(slot, only_near);
                            sim.set_flask_config(flask_cfg);
                            mark_settings_dirty();
                        }
                    }
                    if (poe::flask_auto_uses_threshold(auto_mode)) {
                        float thresh_pct = flask_rule.threshold * 100.0f;
                        const char* fmt =
                            auto_mode == poe::FlaskAutoMode::OnLowLife
                                ? "below %.0f%% unreserved life"
                                : "below %.0f%% unreserved mana";
                        ImGui::SetNextItemWidth(-1.0f);
                        if (ImGui::SliderFloat(
                                "##threshold", &thresh_pct,
                                poe::kFlaskAutoThresholdMin * 100.0f,
                                poe::kFlaskAutoThresholdMax * 100.0f, fmt)) {
                            flask_cfg.set_threshold(slot, thresh_pct / 100.0f);
                            sim.set_flask_config(flask_cfg);
                            mark_settings_dirty();
                        }
                        float retrigger = flask_rule.retrigger_s;
                        ImGui::SetNextItemWidth(-1.0f);
                        if (ImGui::SliderFloat("##retrigger", &retrigger,
                                               poe::kFlaskAutoRetriggerMin,
                                               poe::kFlaskAutoRetriggerMax,
                                               "at most every %.2f s")) {
                            flask_cfg.set_retrigger(slot, retrigger);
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
            auto skill_cfg = sim.skill_config();
            bool detonate = skill_cfg.detonate_mines;
            if (ImGui::Checkbox("detonate mines as soon as they are placed",
                                &detonate)) {
                skill_cfg.detonate_mines = detonate;
                sim.set_skill_config(skill_cfg);
                mark_settings_dirty();
            }
            if (!skills) {
                ImGui::TextDisabled("skill list unreadable");
            } else {
                const auto& mines = skills->detonate;
                const char* label = mines.name.empty() ? "Detonate mines"
                                                       : mines.name.c_str();
                if (!mines.granted) {
                    ImGui::TextDisabled(mines.armed ? "%s  armed, skill missing"
                                                    : "%s  not granted",
                                        label);
                } else if (mines.button) {
                    ImGui::Text("%s  mines out", label);
                } else if (mines.armed) {
                    ImGui::TextDisabled("%s  armed, suppressed", label);
                } else {
                    ImGui::TextDisabled("%s  no mines placed", label);
                }
                const bool can_press =
                    mines.granted && mines.skill != 0 && mines.control != 0;
                ImGui::SameLine();
                if (!can_press) {
                    ImGui::BeginDisabled();
                }
                if (ImGui::SmallButton("now") && cb.use_skill && can_press) {
                    cb.use_skill(SkillUse{mines.skill, mines.control,
                                          poe::off::kDetonateMinesAction});
                }
                if (!can_press) {
                    ImGui::EndDisabled();
                }
            }
            ImGui::Separator();
            draw_skills_auto(skills, cb.use_skill, sim);
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Auto-play")) {
            draw_auto_play(snap.explore, snap.pilot, skills, sim, cb.world_overlay);
            ImGui::EndTabItem();
        }

        if (ImGui::BeginTabItem("Settings")) {
            auto character_cfg = sim.character_config();
            bool es_mana = character_cfg.es_counts_against_mana;
            if (ImGui::Checkbox("Energy shield counts against mana", &es_mana)) {
                character_cfg.es_counts_against_mana = es_mana;
                sim.set_character_config(character_cfg);
                mark_settings_dirty();
            }
            if (ImGui::IsItemHovered()) {
                ImGui::SetTooltip(
                    "Rare. Your ES is spent against mana, not life: health is "
                    "Life alone and ES loss is not damage. Not used for enemies.");
            }

            auto activity_cfg = sim.activity_config();
            auto flask_cfg = sim.flask_config();
            int nearby_range = activity_cfg.nearby_grid_range;
            float jitter_ms = flask_cfg.jitter_sigma_s * 1000.0f;
            ImGui::Separator();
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
                "grid radius for nearby attackable hostiles and the radar");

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
