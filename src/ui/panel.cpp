#include "ui/ui.hpp"
#include "ui/widgets.hpp"

#include "game/offsets.hpp"

#include "imgui.h"

#include <algorithm>
#include <cstdio>
#include <string>

namespace poe::ui {
namespace {

constexpr ImVec4 kEffectColor{0.55f, 0.72f, 0.38f, 1.0f};
constexpr ImVec4 kCooldownColor{0.72f, 0.45f, 0.22f, 1.0f};
constexpr ImVec4 kChargesColor{0.82f, 0.62f, 0.18f, 1.0f};

void bar(float fraction, const char* text, const ImVec4& color) {
    ImGui::PushStyleColor(ImGuiCol_PlotHistogram, color);
    ImGui::ProgressBar(std::clamp(fraction, 0.0f, 1.0f), ImVec2(-1.0f, 0.0f), text);
    ImGui::PopStyleColor();
}

// Remaining over total, or just the remaining seconds when the total is
// unknown.
void timer_bar(float remaining, float duration, const ImVec4& color) {
    char text[48];
    if (duration > 0.02f) {
        std::snprintf(text, sizeof(text), "%.1f / %.1fs", remaining, duration);
    } else {
        std::snprintf(text, sizeof(text), "%.1fs", remaining);
    }
    bar(duration > 0.02f ? remaining / duration : 1.0f, text, color);
}

void status(const char* why) {
    if (why != nullptr && why[0] != '\0') {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", why);
    }
}

// Pool with its reserved part dimmed at the right end.
void vital_bar(const char* label, const VitalPool& pool, const ImVec4& color) {
    ImGui::Text("%s", label);
    ImGui::SameLine(72.0f);
    char text[96];
    if (pool.reserved() > 0) {
        std::snprintf(text, sizeof(text), "%d / %d   unused %d  reserved %d",
                      pool.current, pool.max, pool.unused(), pool.reserved());
    } else {
        std::snprintf(text, sizeof(text), "%d / %d", pool.current, pool.max);
    }
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 size(ImGui::GetContentRegionAvail().x, ImGui::GetFrameHeight());
    const ImVec2 end(pos.x + size.x, pos.y + size.y);
    ImDrawList* dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(pos, end, ImGui::GetColorU32(ImGuiCol_FrameBg), 3.0f);
    const float max = pool.max > 0 ? static_cast<float>(pool.max) : 1.0f;
    if (const float w = size.x * static_cast<float>(pool.current) / max; w > 0.5f) {
        dl->AddRectFilled(pos, ImVec2(pos.x + w, end.y),
                          ImGui::ColorConvertFloat4ToU32(color), 3.0f);
    }
    if (const float w = size.x * static_cast<float>(pool.reserved()) / max; w > 0.5f) {
        const ImVec4 dim(color.x * 0.22f, color.y * 0.16f, color.z * 0.28f, 0.95f);
        dl->AddRectFilled(ImVec2(end.x - w, pos.y), end,
                          ImGui::ColorConvertFloat4ToU32(dim), 3.0f);
    }
    const ImVec2 ts = ImGui::CalcTextSize(text);
    dl->AddText(ImVec2(pos.x + (size.x - ts.x) * 0.5f, pos.y + (size.y - ts.y) * 0.5f),
                ImGui::GetColorU32(ImGuiCol_Text), text);
    ImGui::Dummy(size);
}

// ---- Flasks -------------------------------------------------------------

bool flasks_tab(const sim::FrameSnapshot& snap, sim::Config& cfg, sim::Sim& sim) {
    bool changed = ImGui::Checkbox(cfg.es_counts_against_mana
                                       ? "Pause at low life##pause"
                                       : "Pause at low life + energy shield##pause",
                                   &cfg.pause_at_low_health);
    tooltip("Opens the escape menu once when health falls this low, and again "
            "only after it has been above.");
    if (cfg.pause_at_low_health) {
        ImGui::SetNextItemWidth(-1.0f);
        changed |= percent_slider("##pause_threshold", &cfg.pause_threshold,
                                  sim::kPauseThreshold, "at %.0f%% of unreserved");
        if (snap.player && snap.player->life) {
            ImGui::TextDisabled("now %.0f%%",
                                snap.player->life->ehp_unreserved_ratio() * 100.0f);
        }
    }

    ImGui::SeparatorText("Flasks");
    tooltip("A flask is known by its base and mods (not their rolls): flasks "
            "alike are one flask, one setting, used from one slot at a time. "
            "Flasks kept up that apply one effect take turns.");
    if (!snap.flasks) {
        ImGui::TextDisabled("flask bar unreadable");
        return changed;
    }
    const auto& slots = snap.flasks->slots;
    for (const auto& slot : slots) {
        ImGui::PushID(slot.index);
        if (!slot.occupied) {
            ImGui::TextDisabled("[%d] empty", slot.index + 1);
            ImGui::PopID();
            continue;
        }
        ImGui::Text("[%d] %s", slot.index + 1, slot.name.c_str());
        tooltip(slot.key.empty() ? "mods unreadable" : slot.key.c_str());
        ImGui::SameLine();
        if (ImGui::SmallButton("use")) {
            sim.use_flask(slot.index);
        }
        char text[64];
        if (slot.effect_active) {
            std::snprintf(text, sizeof(text), "%d / %d   %.1fs", slot.charges,
                          slot.charges_max, slot.effect_remaining);
        } else {
            std::snprintf(text, sizeof(text), "%d / %d   %d uses", slot.charges,
                          slot.charges_max,
                          slot.per_use > 0 ? slot.charges / slot.per_use : 0);
        }
        bar(slot.charges_max > 0 ? static_cast<float>(slot.charges) /
                                       static_cast<float>(slot.charges_max)
                                 : 0.0f,
            text, slot.effect_active ? kEffectColor : kChargesColor);

        const auto first = std::find_if(slots.begin(), slots.end(), [&](const auto& s) {
            return s.index == slot.index || same_flask(s, slot);
        });
        if (slot.key.empty()) {
            ImGui::TextDisabled("mods unreadable");
            ImGui::PopID();
            continue;
        }
        if (first->index != slot.index) {
            ImGui::TextDisabled("same flask as [%d]", first->index + 1);
            ImGui::PopID();
            continue;
        }
        auto rule = sim::flask_rule(cfg, slot);
        bool edited = false;
        int mode = static_cast<int>(rule.mode);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.0f);
        if (ImGui::Combo("##mode", &mode, sim::kFlaskModeNames)) {
            rule.mode = static_cast<sim::FlaskMode>(mode);
            edited = true;
        }
        status(snap.flask_status[static_cast<std::size_t>(slot.index)]);
        if (rule.mode == sim::FlaskMode::KeepUp) {
            edited |= ImGui::Checkbox("only while enemies are near", &rule.near_enemies);
        }
        if (rule.mode == sim::FlaskMode::OnLowLife ||
            rule.mode == sim::FlaskMode::OnLowMana) {
            ImGui::SetNextItemWidth(-1.0f);
            edited |= percent_slider("##threshold", &rule.threshold,
                                     sim::kFlaskThreshold,
                                     rule.mode == sim::FlaskMode::OnLowLife
                                         ? "below %.0f%% unreserved life"
                                         : "below %.0f%% unreserved mana");
            ImGui::SetNextItemWidth(-1.0f);
            edited |= ImGui::SliderFloat("##retrigger", &rule.retrigger_s,
                                         sim::kFlaskRetrigger.min,
                                         sim::kFlaskRetrigger.max,
                                         "at most every %.2f s");
        }
        if (edited) {
            sim::edit_flask_rule(cfg, slot) = rule;
            changed = true;
        }
        ImGui::PopID();
    }
    return changed;
}

// ---- Skills -------------------------------------------------------------

const char* skill_why(const sim::FrameSnapshot& snap, const std::string& id) {
    for (const auto& s : snap.skill_status) {
        if (s.id == id) {
            return s.why;
        }
    }
    return "";
}

bool skills_tab(const sim::FrameSnapshot& snap, sim::Config& cfg, sim::Sim& sim) {
    bool changed = ImGui::Checkbox("Hold automatic skills at low mana",
                                   &cfg.hold_at_low_mana);
    tooltip("So a cheap skill cannot keep mana below what the main attack costs.");
    if (cfg.hold_at_low_mana) {
        ImGui::SetNextItemWidth(-1.0f);
        changed |= percent_slider("##min_mana", &cfg.min_mana, sim::kMinMana,
                                  "below %.0f%% unreserved mana");
    }
    changed |= ImGui::Checkbox("Detonate mines as soon as they are placed",
                               &cfg.detonate_mines);
    if (snap.skills) {
        const auto& mines = snap.skills->detonate;
        status(!mines.granted  ? "not granted"
               : mines.button  ? "mines out"
               : mines.armed   ? "armed"
                               : "no mines placed");
    }

    ImGui::SeparatorText("Bound skills");
    if (!snap.skills) {
        ImGui::TextDisabled("skills unreadable");
        return changed;
    }
    for (const auto& s : snap.skills->skills) {
        if (s.id_name.empty() || s.id == off::kSkillIdMove) {
            continue;
        }
        ImGui::PushID(s.bound_slot);
        ImGui::Text("[%d] %s", s.bound_slot + 1, skill_label(s));
        const bool toggle = s.aura && !s.warcry;
        if (toggle) {
            status(s.effect_active ? "aura on" : "aura off");
        } else if (s.warcry) {
            ImGui::SameLine();
            ImGui::TextDisabled("warcry, %u exerts", s.effect_charges);
        }
        ImGui::SameLine();
        if (ImGui::SmallButton(toggle ? (s.effect_active ? "off" : "on") : "use")) {
            sim.use_skill(skill_use(s));
        }
        if (!toggle && !s.warcry && s.effect_active && s.effect_remaining > 0.02f) {
            timer_bar(s.effect_remaining, s.effect_duration, kEffectColor);
        }
        if (s.on_cooldown || s.cooldown_remaining > 0.02f) {
            timer_bar(s.cooldown_remaining, s.cooldown_duration, kCooldownColor);
        }

        auto rule = sim::skill_rule(cfg, s.id_name);
        bool edited = false;
        int mode = static_cast<int>(rule.mode);
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.0f);
        if (ImGui::Combo("##mode", &mode, sim::kSkillModeNames)) {
            rule.mode = static_cast<sim::SkillMode>(mode);
            edited = true;
        }
        status(skill_why(snap, s.id_name));
        if (rule.mode != sim::SkillMode::Off) {
            if ((rule.mode == sim::SkillMode::KeepUp && !toggle) ||
                rule.mode == sim::SkillMode::OnInterval) {
                edited |= ImGui::Checkbox("only while enemies are near",
                                          &rule.near_enemies);
                ImGui::SameLine();
            }
            edited |= ImGui::Checkbox("don't interrupt", &rule.wait_for_animation);
            tooltip("Wait while another skill is being used.");
        }
        if (rule.mode == sim::SkillMode::OnInterval ||
            rule.mode == sim::SkillMode::OnRares) {
            ImGui::SetNextItemWidth(-1.0f);
            edited |= ImGui::SliderFloat(
                "##interval", &rule.interval_s, sim::kSkillInterval.min,
                sim::kSkillInterval.max,
                rule.mode == sim::SkillMode::OnRares ? "until seen, every %.1f s"
                                                     : "every %.1f s");
        }
        if (rule.mode == sim::SkillMode::OnRares) {
            ImGui::TextDisabled("aimed at the monster; recast as the curse ends");
        }
        if (edited) {
            sim::edit_skill_rule(cfg, s.id_name) = rule;
            changed = true;
        }
        ImGui::PopID();
    }
    return changed;
}

// ---- Auto-play ----------------------------------------------------------

// Every task on offer, best first: what it is worth, takes and risks, its
// rate, and why it won or was not wanted.
void decision_table(const sim::DecisionTrace& d) {
    ImGui::TextDisabled("decision: %s (%s)", d.why, sim::lock_name(d.lock));
    tooltip("Worth is in seconds of exploring. Rate is (worth - risk) / time; the "
            "task on keeps going until another's rate beats its own by a margin.");
    std::vector<std::size_t> order(d.tasks.size());
    for (std::size_t i = 0; i < order.size(); ++i) {
        order[i] = i;
    }
    std::stable_sort(order.begin(), order.end(), [&](std::size_t a, std::size_t b) {
        const auto& x = d.tasks[a];
        const auto& y = d.tasks[b];
        return (x.why_not == nullptr) != (y.why_not == nullptr) ? x.why_not == nullptr
                                                                : x.rate > y.rate;
    });
    if (!ImGui::BeginTable("decision", 7,
                           ImGuiTableFlags_SizingFixedFit | ImGuiTableFlags_RowBg)) {
        return;
    }
    for (const char* name : {"", "task", "worth", "time", "risk", "rate", ""}) {
        ImGui::TableSetupColumn(name);
    }
    ImGui::TableHeadersRow();
    for (const std::size_t i : order) {
        const auto& t = d.tasks[i];
        const bool chosen = static_cast<int>(i) == d.chosen;
        ImGui::TableNextRow();
        ImGui::TableNextColumn();
        ImGui::TextUnformatted(chosen ? ">" : "");
        ImGui::TableNextColumn();
        const ImVec4 color = chosen              ? ImVec4(1.0f, 1.0f, 1.0f, 1.0f)
                             : t.why_not != nullptr ? ImVec4(0.5f, 0.5f, 0.5f, 1.0f)
                                                    : ImVec4(0.75f, 0.75f, 0.75f, 1.0f);
        ImGui::TextColored(color, "%s %s", sim::task_kind_name(t.key.kind), t.label.c_str());
        if (t.why_not != nullptr) {
            ImGui::TableNextColumn();
            ImGui::TableNextColumn();
            ImGui::TableNextColumn();
            ImGui::TableNextColumn();
            ImGui::TableNextColumn();
            ImGui::TextDisabled("%s", t.why_not);
            continue;
        }
        ImGui::TableNextColumn();
        ImGui::TextColored(color, "%.1f", t.worth);
        ImGui::TableNextColumn();
        ImGui::TextColored(color, "%.1fs", t.cost_s);
        ImGui::TableNextColumn();
        ImGui::TextColored(color, "%.1f", t.risk);
        ImGui::TableNextColumn();
        ImGui::TextColored(color, "%.2f", t.rate);
        ImGui::TableNextColumn();
        if (t.tier == sim::Tier::Safety) {
            ImGui::TextDisabled("safety");
        }
    }
    ImGui::EndTable();
}

void auto_play_debug(const sim::FrameSnapshot& snap) {
    const auto& explore = snap.explore;
    const auto& pilot = snap.pilot;
    if (explore.stop_total > 0) {
        ImGui::TextDisabled("stop %d of %d · %d left · %d cells open",
                            explore.stop_current, explore.stop_total,
                            explore.stops_left, explore.open_left);
        ImGui::TextDisabled("tour %d (%s)", explore.tour, explore.tour_reason.c_str());
        tooltip("The tour is planned when auto-play is started, and again (at "
                "most every 10s) after a detour. "
                "Doors count as open; they are opened on the way. Stops seen on "
                "the way are dropped.");
        if (explore.leg_left > 0.0f) {
            ImGui::TextDisabled("leg: %.0f cells to go · stuck %d", explore.leg_left,
                                explore.stuck);
        }
    }
    ImGui::TextDisabled("%s%s%s", sim::pilot_mode_name(pilot.mode),
                        pilot.note.empty() ? "" : " · ", pilot.note.c_str());
    if (const auto& f = pilot.focus) {
        ImGui::TextDisabled("target #%d %s · %.0f%%", f->id, kRarityNames[f->rarity],
                            f->life * 100.0f);
        if (f->elapsed_s >= 0.0f) {
            ImGui::SameLine();
            if (f->worth > 0.0f) {
                ImGui::TextDisabled("· %.1f of %.0fs", f->elapsed_s, f->worth);
            } else {
                ImGui::TextDisabled("· %.1fs", f->elapsed_s);
            }
        }
        if (f->eta_s >= 0.0f && f->eta_s < 1e5f) {
            ImGui::SameLine();
            ImGui::TextDisabled("· %.1fs to go", f->eta_s);
        }
    }
    ImGui::TextDisabled("damage taken %.0f%%/s · dps %.0f", pilot.danger * 100.0f,
                        pilot.dps);
    ImGui::TextDisabled("%s · health %.0f%% · threat %.1f · crowd %.1f · ways out blocked %.0f%%",
                        pilot.careful ? "careful" : "at ease", pilot.health * 100.0f,
                        pilot.threat, pilot.crowd, pilot.enclosed * 100.0f);
    tooltip("Combat's stance and what it goes by. Careful: no fight is started with "
            "a monster out of range, worths halve, errands into a crowd are a risk. "
            "Threat is what an errand (loot, a chest) risks per second it takes.");
    if (pilot.did == sim::Intent::Do::Wait || pilot.did == sim::Intent::Do::Route) {
        ImGui::TextDisabled("handed the game: nothing");
    } else {
        ImGui::TextDisabled("handed the game: %s at %d,%d", sim::intent_name(pilot.did),
                            pilot.did_at.x, pilot.did_at.y);
    }
    ImGui::TextDisabled("attack %s · blink %s · travel %s%s",
                        pilot.attack_ready ? "ready" : "waiting",
                        !pilot.model.blink.usable ? "off"
                        : pilot.blink_ready       ? "ready"
                                                  : "cooldown",
                        !pilot.model.travel.usable ? "off"
                        : pilot.travel_ready       ? "ready"
                                                   : "cooldown",
                        pilot.travelling ? " · travelling" : "");
    int kill = 0;
    int way = 0;
    int gave_up = 0;
    for (const auto& t : pilot.tracks) {
        gave_up += t.gave_up ? 1 : 0;
        kill += !t.gave_up && t.policy == sim::TargetPolicy::Kill ? 1 : 0;
        way += !t.gave_up && t.policy == sim::TargetPolicy::OnTheWay ? 1 : 0;
    }
    ImGui::TextDisabled("tracking %d to kill · %d on the way · %d given up", kill,
                        way, gave_up);
    ImGui::TextDisabled("aim %.0f · walk %.0f cells/s", pilot.model.aim_cap,
                        pilot.model.walk.speed);
    if (pilot.model.travel.usable) {
        ImGui::SameLine();
        ImGui::TextDisabled("· travel %.0f cells/s, reach %.0f, recovery %.2fs",
                            pilot.model.travel.speed, pilot.model.travel.reach,
                            pilot.model.travel.recovery_s);
    }
    if (pilot.model.blink.usable) {
        ImGui::SameLine();
        ImGui::TextDisabled("· blink %.0f every %.1fs", pilot.model.blink.reach,
                            pilot.model.blink.cooldown_s);
    }
    ImGui::TextDisabled("%s", pilot.move_estimates.c_str());
    decision_table(pilot.decision);
}

bool loot_section(const sim::FrameSnapshot& snap, sim::AutoPlayConfig& a) {
    bool changed = ImGui::Checkbox("Pick up loot", &a.loot);
    tooltip("Left-clicks wanted items on the ground when they are worth the walk. "
            "Two pickups in a row that fail (inventory full, item out of reach) "
            "stop looting until auto-play is started again.");
    ImGui::TextDisabled("An item is wanted when a row matches it: its name and "
                        "metadata (empty is anything, * and ? wildcards) and its "
                        "rarity at least the one set. It is worth the most a "
                        "matching row says, in seconds of exploring: picked up "
                        "when the walk there and back takes less.");
    int remove = -1;
    if (ImGui::BeginTable("loot_rules", 5, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Name");
        ImGui::TableSetupColumn("Metadata");
        ImGui::TableSetupColumn("Rarity", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Worth", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableHeadersRow();
        const auto text = [&](const char* id, const char* hint, std::string& value) {
            char buf[128];
            std::snprintf(buf, sizeof(buf), "%s", value.c_str());
            ImGui::SetNextItemWidth(-1.0f);
            if (!ImGui::InputTextWithHint(id, hint, buf, sizeof(buf))) {
                return false;
            }
            value = buf;
            return true;
        };
        for (std::size_t i = 0; i < a.loot_rules.size(); ++i) {
            auto& rule = a.loot_rules[i];
            ImGui::PushID(static_cast<int>(i));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            changed |= text("##name", "*Chaos Orb*", rule.name);
            ImGui::TableNextColumn();
            changed |= text("##path", "*Currency*", rule.path);
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.0f);
            changed |= ImGui::Combo("##rarity", &rule.min_rarity,
                                    "Normal\0Magic\0Rare\0Unique\0");
            ImGui::TableNextColumn();
            ImGui::SetNextItemWidth(ImGui::GetFontSize() * 5.0f);
            changed |= ImGui::SliderFloat("##worth", &rule.worth, sim::kWorth.min,
                                          sim::kWorth.max, "%.0f");
            ImGui::TableNextColumn();
            if (ImGui::SmallButton("x")) {
                remove = static_cast<int>(i);
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    if (remove >= 0) {
        a.loot_rules.erase(a.loot_rules.begin() + remove);
        changed = true;
    }
    if (a.loot_rules.size() < sim::kMaxRules && ImGui::Button("Add row")) {
        a.loot_rules.push_back({});
        changed = true;
    }
    if (ImGui::TreeNode("On the ground nearby")) {
        if (snap.activity.ground_items.empty()) {
            ImGui::TextDisabled("nothing");
        }
        for (const auto& item : snap.activity.ground_items) {
            const auto worth = sim::loot_worth(a, item);
            ImGui::TextColored(ImGui::ColorConvertU32ToFloat4(rarity_color(item.rarity)),
                               "%s", item.name.c_str());
            if (worth) {
                ImGui::SameLine();
                ImGui::TextDisabled("(worth %.0f)", *worth);
            }
            tooltip(item.path.c_str());
        }
        ImGui::TreePop();
    }
    return changed;
}

bool activate_section(sim::AutoPlayConfig& a) {
    bool changed = false;
    ImGui::TextDisabled("On: gone to when its worth (in seconds of exploring) is "
                        "more than the seconds of the detour there and back onto "
                        "the route; never during a fight. Stay: after the click, stayed by "
                        "until it is open and its monsters are dead (all of them "
                        "fought, whatever the rarity rules), or for this long at "
                        "most.");
    for (std::size_t i = 0; i < a.activate.size(); ++i) {
        const auto kind = static_cast<MapPoiKind>(i);
        if (!activatable(kind)) {
            continue;
        }
        auto& rule = a.activate[i];
        ImGui::PushID(static_cast<int>(i));
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 8.0f);
        int policy = static_cast<int>(rule.policy);
        if (ImGui::Combo("##policy", &policy, sim::kActivatePolicyNames)) {
            rule.policy = static_cast<sim::ActivatePolicy>(policy);
            changed = true;
        }
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 6.0f);
        changed |= ImGui::SliderFloat("##worth", &rule.worth, sim::kWorth.min,
                                      sim::kWorth.max, "worth %.0f");
        ImGui::SameLine();
        ImGui::SetNextItemWidth(ImGui::GetFontSize() * 9.0f);
        changed |= ImGui::SliderInt("##stay", &rule.stay_s, sim::kActivateStay.min,
                                    sim::kActivateStay.max,
                                    rule.stay_s == 0 ? "don't stay" : "stay up to %d s");
        tooltip("How long to stay by it once clicked, fighting what it lets out. "
                "0 clicks it and moves on.");
        ImGui::SameLine();
        ImGui::TextUnformatted(poi_name(kind));
        ImGui::PopID();
    }
    return changed;
}

bool auto_play_tab(const sim::FrameSnapshot& snap, sim::Config& cfg, sim::Sim& sim) {
    const auto& explore = snap.explore;
    if (ImGui::Button(explore.running ? "Stop (F9)" : "Explore (F9)")) {
        sim.toggle_auto_play();
    }
    tooltip("Walks until the game has shown every reachable part of the area: it "
            "tells the client about everything within a square of 250 cells "
            "either way of the player. Fights on the way. Starting again resumes; "
            "ground walked by hand counts.");
    ImGui::SameLine();
    const bool learning = !snap.pilot.learn.empty();
    if (ImGui::Button(learning ? "Stop learning" : "Learn movement")) {
        sim.toggle_learning();
    }
    tooltip("Tries the travel skill and the blink from where you stand: aimed "
            "short of and past how far they go, and the travel skill again at "
            "set times after a travel use or a blink. Walks to open ground for "
            "them, fights what comes, stops when done. Each try is a \"travel\" "
            "or \"blink\" event with \"trial\": true, learned from now and at "
            "later loads. Best in a cleared area.");
    if (learning) {
        ImGui::TextDisabled("learning %s", snap.pilot.learn.c_str());
    } else if (!explore.note.empty()) {
        ImGui::SameLine();
        ImGui::TextDisabled("%s", explore.note.c_str());
    }
    auto& a = cfg.auto_play;
    bool changed = false;
    if (ImGui::CollapsingHeader("Debug")) {
        auto_play_debug(snap);
    }

    const SkillsSnapshot* skills = snap.skills ? &*snap.skills : nullptr;
    ImGui::PushItemWidth(-ImGui::GetFontSize() * 7.0f);
    ImGui::SeparatorText("Exploration");
    changed |= ImGui::SliderFloat("Input pause", &a.manual_pause_s,
                                  sim::kManualPause.min, sim::kManualPause.max,
                                  "%.1f s");
    tooltip("A click or key press in the game hands control to you; auto-play "
            "waits this long after your last input.");

    ImGui::SeparatorText("Movement");
    changed |= pick_skill("Travel", skills, a.travel_id,
                          [](const SkillSnapshot& s) { return s.travel; });
    tooltip("Moves along the ground (Shield Charge, Leap Slam). Used along long "
            "straight stretches, and the route is planned with it.");
    changed |= pick_skill("Blink", skills, a.blink_id,
                          [](const SkillSnapshot& s) { return s.blink; });
    tooltip("Teleports (Frostblink, Flame Dash). Cast whenever it is ready, also "
            "as the travel skill ends to skip its recovery.");

    ImGui::SeparatorText("Combat");
    changed |= pick_skill("Attack", skills, a.attack_id,
                          [](const SkillSnapshot&) { return true; });
    changed |= ImGui::SliderInt("Range", &a.range, sim::kAttackRange.min,
                                sim::kAttackRange.max, "%d cells");
    tooltip("Attacks go out within this; staying by a target keeps inside it.");
    changed |= ImGui::SliderFloat("Glide", &a.glide_s, sim::kGlide.min, sim::kGlide.max,
                                  "%.2f s", ImGuiSliderFlags_Logarithmic);
    tooltip("After each attack's hit, how long it moves (away from the crowd, in "
            "range of the target) before the next attack goes out. The move cuts "
            "the attack's backswing, so a short glide costs little damage. 0: the "
            "next attack goes out as soon as the hit lands.");
    changed |= ImGui::SliderFloat("DPS window", &a.dps_window_s, sim::kDpsWindow.min,
                                  sim::kDpsWindow.max, "%.1f s",
                                  ImGuiSliderFlags_Logarithmic);
    tooltip("How long the damage dealt to a target is averaged over to estimate "
            "its kill time. Raise it for spiky damage. Nothing is estimated (or "
            "given up on that estimate) before a full window since the first hit.");

    ImGui::SeparatorText("Targets");
    if (ImGui::BeginTable("targets", 3, ImGuiTableFlags_SizingStretchProp)) {
        ImGui::TableSetupColumn("Rarity", ImGuiTableColumnFlags_WidthFixed);
        ImGui::TableSetupColumn("Policy");
        ImGui::TableSetupColumn("Worth");
        for (std::size_t r = 0; r < a.targets.size(); ++r) {
            auto& rule = a.targets[r];
            ImGui::PushID(static_cast<int>(r));
            ImGui::TableNextRow();
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(kRarityNames[r]);
            ImGui::TableNextColumn();
            int policy = static_cast<int>(rule.policy);
            ImGui::SetNextItemWidth(-1.0f);
            if (ImGui::Combo("##policy", &policy, sim::kTargetPolicyNames)) {
                rule.policy = static_cast<sim::TargetPolicy>(policy);
                changed = true;
            }
            ImGui::TableNextColumn();
            if (rule.policy == sim::TargetPolicy::Kill) {
                ImGui::SetNextItemWidth(-1.0f);
                changed |= ImGui::SliderFloat("##worth", &rule.worth, sim::kWorth.min,
                                              sim::kWorth.max,
                                              rule.worth <= 0.0f ? "no limit" : "%.1f");
                tooltip("In seconds of exploring: gone out of the way for when that "
                        "and the kill take less (with its pack, see below), and "
                        "given up once it has taken this long, or once how fast it "
                        "is dying says it will. Halved while taking a lot of damage.");
            }
            ImGui::PopID();
        }
        ImGui::EndTable();
    }
    changed |= ImGui::SliderInt("Pack radius", &a.pack_radius, sim::kPackRadius.min,
                                sim::kPackRadius.max,
                                a.pack_radius == 0 ? "each alone" : "%d cells");
    tooltip("The Kill monsters within this of one are its pack: going out of the way "
            "for it is worth all their worths together, against the detour and all "
            "their kill times. A lone monster may not be worth the walk where a pack "
            "of them is. 0 prices each monster alone.");

    ImGui::SeparatorText("Danger");
    changed |= percent_slider("Flee below", &a.flee_health, sim::kHealth, "%.0f%% health");
    tooltip("Stops attacking and gets away from the monsters, back the way it came, "
            "also when the damage coming in would empty health within 2s.");
    changed |= percent_slider("Until back at", &a.recover_health, sim::kHealth,
                              "%.0f%% health");
    tooltip("Fleeing ends here once nothing is hitting, or after 4s without a hit "
            "above the flee mark.");
    changed |= percent_slider("Careful below", &a.careful_health, sim::kHealth,
                              "%.0f%% health");
    tooltip("Fights hit and run: steps back from anything close before attacking "
            "again, keeps to the far end of its range, starts no new fights, "
            "worths halve, travel skills are not cast through monsters.");
    changed |= percent_slider("Careful from", &a.danger_space, sim::kDanger,
                              "%.0f%%/s damage");
    tooltip("Of health max per second, over the last second: careful from here too.");

    if (ImGui::CollapsingHeader("Looting")) {
        changed |= loot_section(snap, a);
    }
    if (ImGui::CollapsingHeader("Chests and strongboxes")) {
        changed |= activate_section(a);
    }
    ImGui::PopItemWidth();
    return changed;
}

// ---- Settings -----------------------------------------------------------

bool settings_tab(const sim::FrameSnapshot& snap, sim::Config& cfg, View& view) {
    bool changed = ImGui::Checkbox("Energy shield counts against mana",
                                   &cfg.es_counts_against_mana);
    tooltip("Your energy shield is spent against mana, not life: health is life "
            "alone, and energy shield loss is not damage.");
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    changed |= ImGui::SliderInt("Near range", &cfg.near_range, sim::kNearRange.min,
                                sim::kNearRange.max, "%d cells");
    tooltip("Enemies this close are near: for flasks and skills that only go out "
            "while enemies are near, and for curses on rare monsters.");
    float jitter_ms = cfg.jitter_s * 1000.0f;
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    if (ImGui::SliderFloat("Keep-up jitter", &jitter_ms, sim::kJitter.min * 1000.0f,
                           sim::kJitter.max * 1000.0f, "%.0f ms")) {
        cfg.jitter_s = jitter_ms / 1000.0f;
        changed = true;
    }
    tooltip("Flask and skill buffs are recast within N(0, this) of when they "
            "end, cut at three times it.");

    ImGui::SeparatorText("Event log");
    ImGui::TextDisabled("Always written: a reload resumes from it.");
    tooltip("Everything observed (areas, every entity appearing and going, deaths, "
            "the player's position, vitals, actions and buffs, items, chests, doors, "
            "your keys and clicks, auto-play, the debug log) as JSON lines in "
            "events/ beside the DLL, for tools/events.py.");
    ImGui::SetNextItemWidth(ImGui::GetFontSize() * 12.0f);
    changed |= ImGui::SliderInt("Keep at most", &cfg.event_log_cap_mb,
                                sim::kEventLogCap.min, sim::kEventLogCap.max, "%d MB",
                                ImGuiSliderFlags_Logarithmic);
    tooltip("The oldest files are deleted to stay under this.");
    if (!snap.event_log.empty()) {
        ImGui::TextDisabled("%s", snap.event_log.c_str());
    }

    ImGui::SeparatorText("Overlay");
    bool view_changed = ImGui::Checkbox("Draw auto-play in the game world", &view.world);
    tooltip("Rings on the ground (attack range, how far monsters are seen), marks "
            "on tracked monsters (red kill, orange on the way, grey given up) and "
            "the route ahead.");
    view_changed |= ImGui::Checkbox("Show cell grid", &view.cell_grid);
    tooltip("Outlines the location cells around the player (the unit all distances "
            "here are in; 23 to a terrain tile), in the game world and, when zoomed "
            "in far enough, on the map. The player's own cell is filled.");
    if (view_changed) {
        mark_settings_dirty();
    }
    ImGui::TextDisabled("F9 auto-play · F10 this window · F11 map · Shift+F11 map layout");
    return changed;
}

// ---- Debug --------------------------------------------------------------

void debug_tab(const sim::FrameSnapshot& snap, sim::Sim& sim) {
    if (ImGui::Button(snap.paused ? "Unpause" : "Pause")) {
        sim.toggle_pause();
    }
    ImGui::SameLine();
    ImGui::TextDisabled("%s", snap.action_note.c_str());
    const auto& t = snap.times;
    ImGui::TextDisabled("tick %.1f ms (peak %.1f) · player %.1f · activity %.1f · "
                        "explore %.1f · pilot %.1f · publish %.1f",
                        t.total, t.peak, t.player, t.activity, t.explore, t.pilot,
                        t.publish);

    if (ImGui::CollapsingHeader("Player", ImGuiTreeNodeFlags_DefaultOpen)) {
        if (snap.player && snap.player->life) {
            const auto& life = *snap.player->life;
            vital_bar("Life", life.life, ImVec4(0.78f, 0.18f, 0.16f, 1.0f));
            vital_bar("Mana", life.mana, ImVec4(0.22f, 0.42f, 0.88f, 1.0f));
            vital_bar("ES", life.es, ImVec4(0.35f, 0.72f, 0.86f, 1.0f));
        } else {
            ImGui::TextDisabled("life unreadable");
        }
    }
    if (ImGui::CollapsingHeader("Activity")) {
        const auto& a = snap.activity;
        const auto asleep = std::count_if(a.monsters.begin(), a.monsters.end(),
                                          [](const Monster& m) { return m.asleep; });
        ImGui::TextDisabled("cell %d,%d · id %d · %d awake · %zu monsters (%d asleep) · "
                            "%zu items · %zu pois",
                            a.pos.x, a.pos.y, a.player_id, a.awake, a.monsters.size(),
                            static_cast<int>(asleep), a.ground_items.size(), a.pois.size());
        if (!a.incomplete.empty()) {
            ImGui::TextDisabled("incomplete: %s", a.incomplete.c_str());
        }
        if (a.walk) {
            ImGui::TextDisabled("walk grid %dx%d tiles, %dx%d cells", a.walk->tile_cols,
                                a.walk->tile_rows, a.walk->width, a.walk->height);
        }
    }
    if (ImGui::CollapsingHeader("Skills")) {
        if (!snap.skills) {
            ImGui::TextDisabled("unreadable");
        } else {
            const auto& sk = *snap.skills;
            ImGui::TextDisabled("action %s · skill id 0x%04X · anim %.2f/%.2f",
                                sk.using_skill        ? "using a skill"
                                : sk.current_action != 0 ? "other"
                                                         : "none",
                                static_cast<unsigned>(sk.current_skill_id & 0xFFFF),
                                sk.anim_elapsed, sk.anim_duration);
            for (const auto& s : sk.skills) {
                ImGui::TextDisabled(
                    "[%d] %s id 0x%04X key 0x%04X%s%s%s%s%s cd %.1f/%.1f (%.1fs)",
                    s.bound_slot + 1, s.id_name.c_str(),
                    static_cast<unsigned>(s.id & 0xFFFF), s.key,
                    s.granted ? "" : " ungranted", s.suppressed ? " suppressed" : "",
                    s.aura ? " aura" : "", s.warcry ? " warcry" : "",
                    s.blink ? " blink" : s.travel ? " travel" : "",
                    s.cooldown_remaining, s.cooldown_duration, s.cooldown_base);
            }
        }
    }
    if (ImGui::CollapsingHeader("Flasks")) {
        if (!snap.flasks) {
            ImGui::TextDisabled("unreadable");
        } else {
            for (const auto& slot : snap.flasks->slots) {
                if (!slot.occupied) {
                    continue;
                }
                ImGui::TextDisabled("[%d] %s%s · def %p · %s", slot.index + 1,
                                    slot.base_name.c_str(),
                                    slot.tincture ? " (tincture)" : "",
                                    reinterpret_cast<void*>(slot.buff_def),
                                    slot.effect_active ? "effect up" : "effect down");
                for (const auto* list : {&slot.mods.implicits, &slot.mods.explicits}) {
                    for (const auto& m : *list) {
                        std::string values;
                        for (const auto v : m.values) {
                            values += " " + std::to_string(v);
                        }
                        ImGui::TextDisabled("    %s%s%s", list == &slot.mods.implicits ? "implicit " : "",
                                            m.id.c_str(), values.c_str());
                    }
                }
            }
        }
    }
    if (ImGui::CollapsingHeader("Status effects")) {
        if (!snap.buffs) {
            ImGui::TextDisabled("unreadable");
        } else {
            for (const auto& b : snap.buffs->buffs) {
                if (b.hidden || b.invisible) {
                    continue;
                }
                ImGui::TextUnformatted(b.name.empty() ? "<unnamed>" : b.name.c_str());
                if (b.charges > 1) {
                    ImGui::SameLine();
                    ImGui::TextDisabled("x%u", b.charges);
                }
                if (b.timed()) {
                    timer_bar(b.timer, b.max_time, kEffectColor);
                }
            }
        }
    }
}

void status_bar(const sim::FrameSnapshot& snap) {
    const ImVec2 p = ImGui::GetCursorScreenPos();
    const ImVec2 avail = ImGui::GetContentRegionAvail();
    ImGui::GetWindowDrawList()->AddRectFilled(
        p, ImVec2(p.x + avail.x, p.y + avail.y), ImGui::GetColorU32(ImGuiCol_MenuBarBg));
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() + ImGui::GetStyle().ItemInnerSpacing.x);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(snap.status.c_str());
    if (snap.activity.valid) {
        ImGui::SameLine(0.0f, 10.0f);
        ImGui::Text("%d, %d", snap.activity.pos.x, snap.activity.pos.y);
    }
    if (snap.player && snap.player->life) {
        const auto pool = [](const VitalPool& p, const ImVec4& color) {
            ImGui::SameLine(0.0f, 8.0f);
            ImGui::TextColored(color, "%d/%d", p.current, p.max);
        };
        pool(snap.player->life->life, ImVec4(0.90f, 0.42f, 0.38f, 1.0f));
        pool(snap.player->life->mana, ImVec4(0.45f, 0.62f, 0.95f, 1.0f));
        pool(snap.player->life->es, ImVec4(0.50f, 0.82f, 0.92f, 1.0f));
    }
}

}  // namespace

void draw_panel(const sim::FrameSnapshot& snap, sim::Sim& sim, View& view) {
    ImGui::SetNextWindowSize(ImVec2(420.0f, 720.0f), ImGuiCond_FirstUseEver);
    ImGui::SetNextWindowPos(ImVec2(20.0f, 20.0f), ImGuiCond_FirstUseEver);
    const bool open = ImGui::Begin("poe-re", &view.panel, ImGuiWindowFlags_NoScrollbar);
    if (!view.panel) {
        mark_settings_dirty();  // closed with its button
    }
    if (!open) {
        ImGui::End();
        return;
    }
    auto cfg = sim.config();
    bool changed = false;
    const float status_h = ImGui::GetFrameHeight() + ImGui::GetStyle().ItemSpacing.y;
    if (ImGui::BeginChild("##body", ImVec2(0.0f, -status_h)) &&
        ImGui::BeginTabBar("##tabs")) {
        if (ImGui::BeginTabItem("Flasks")) {
            changed |= flasks_tab(snap, cfg, sim);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Skills")) {
            changed |= skills_tab(snap, cfg, sim);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Auto-play")) {
            changed |= auto_play_tab(snap, cfg, sim);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Map")) {
            if (map_tab(snap, view)) {
                mark_settings_dirty();
            }
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Settings")) {
            changed |= settings_tab(snap, cfg, view);
            ImGui::EndTabItem();
        }
        if (ImGui::BeginTabItem("Debug")) {
            debug_tab(snap, sim);
            ImGui::EndTabItem();
        }
        ImGui::EndTabBar();
    }
    ImGui::EndChild();
    status_bar(snap);
    ImGui::End();
    if (changed) {
        sim.set_config(std::move(cfg));
        mark_settings_dirty();
    }
}

}  // namespace poe::ui
