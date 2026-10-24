#include "ui/settings.hpp"

#include "game/log.hpp"
#include "sim/sim.hpp"

#include "imgui.h"
#include "imgui_internal.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <array>
#include <cstdlib>
#include <cstring>
#include <string>
#include <utility>
#include <vector>

namespace poe::ui {
namespace {

struct OverlaySettings {
    bool visible = true;
    bool map_visible = false;
    float map_alpha = 0.60f;
    bool map_camera = false;
    bool world_overlay = true;
    FlaskAutoConfig flask{};
    SkillAutoConfig skill{};
    LowLifePauseConfig pause{};
    CharacterConfig character{};
    ActivityConfig activity{};
    sim::PilotConfig pilot{};
    sim::ExploreConfig explore{};
};

sim::Sim* g_sim = nullptr;
bool* g_visible = nullptr;
bool* g_map_visible = nullptr;
float* g_map_alpha = nullptr;
bool* g_map_camera = nullptr;
bool* g_world_overlay = nullptr;
OverlaySettings g_loaded{};

constexpr int kMaxSavedSkills = 48;

struct SavedSkillRule {
    std::string id;
    int mode = 0;
    float interval = kSkillAutoIntervalDefault;
    bool wait_anim = true;
    bool only_near = true;
};

// Flask rules are per slot. A slot with no saved line keeps its type default.
struct SavedFlaskRule {
    int mode = 0;
    float threshold = kFlaskAutoThresholdDefault;
    float retrigger = kFlaskAutoRetriggerDefault;
    bool only_near = true;
    bool has_mode = false;
};

std::array<SavedSkillRule, kMaxSavedSkills> g_saved_skills{};
std::array<SavedFlaskRule, std::tuple_size_v<decltype(FlaskAutoConfig::slot)>>
    g_saved_flasks{};

std::wstring ini_path_wide() {
    wchar_t appdata[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        std::wstring dir(appdata);
        dir += L"\\poe-re";
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir + L"\\imgui.ini";
    }

    HMODULE mod = nullptr;
    GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       reinterpret_cast<LPCWSTR>(&ini_path_wide), &mod);
    wchar_t dll[MAX_PATH]{};
    if (mod == nullptr || GetModuleFileNameW(mod, dll, MAX_PATH) == 0) {
        return {};
    }
    std::wstring path(dll);
    const auto slash = path.find_last_of(L"\\/");
    if (slash == std::wstring::npos) {
        return {};
    }
    return path.substr(0, slash + 1) + L"imgui.ini";
}

void clear_all(ImGuiContext*, ImGuiSettingsHandler*) {
    g_loaded = OverlaySettings{};
    g_saved_skills = {};
    g_saved_flasks = {};
}

void* read_open(ImGuiContext*, ImGuiSettingsHandler*, const char* name) {
    if (std::strcmp(name, "Config") != 0) {
        return nullptr;
    }
    g_saved_skills = {};
    g_saved_flasks = {};
    g_loaded.flask = {};
    g_loaded.pilot.loot.rules.clear();
    return &g_loaded;
}

const char* value_after(const char* line, const char* key) {
    const std::size_t n = std::strlen(key);
    if (std::strncmp(line, key, n) != 0 || line[n] != '=') {
        return nullptr;
    }
    return line + n + 1;
}

bool parse_int(const char* s, int* out) {
    if (s == nullptr || *s == '\0') {
        return false;
    }
    char* end = nullptr;
    const long v = std::strtol(s, &end, 10);
    if (end == s) {
        return false;
    }
    *out = static_cast<int>(v);
    return true;
}

// Ini lines can carry a trailing CR or spaces.
std::string trimmed(const char* s) {
    std::string out = s;
    while (!out.empty() && (out.back() == '\r' || out.back() == ' ')) {
        out.pop_back();
    }
    return out;
}

bool parse_float(const char* s, float* out) {
    if (s == nullptr || *s == '\0') {
        return false;
    }
    char* end = nullptr;
    const float v = std::strtof(s, &end);
    if (end == s) {
        return false;
    }
    *out = v;
    return true;
}

void read_line(ImGuiContext*, ImGuiSettingsHandler*, void*, const char* line) {
    int v = 0;
    float f = 0.0f;
    if (parse_int(value_after(line, "Visible"), &v)) {
        g_loaded.visible = v != 0;
        return;
    }
    if (parse_int(value_after(line, "MapVisible"), &v)) {
        g_loaded.map_visible = v != 0;
        return;
    }
    if (parse_float(value_after(line, "MapAlpha"), &f)) {
        g_loaded.map_alpha = std::clamp(f, 0.20f, 1.0f);
        return;
    }
    if (parse_int(value_after(line, "MapCamera"), &v)) {
        g_loaded.map_camera = v != 0;
        return;
    }
    if (parse_int(value_after(line, "WorldOverlay"), &v)) {
        g_loaded.world_overlay = v != 0;
        return;
    }
    if (parse_int(value_after(line, "PauseEnabled"), &v)) {
        g_loaded.pause.enabled = v != 0;
        return;
    }
    if (parse_float(value_after(line, "PauseThreshold"), &f)) {
        g_loaded.pause.threshold = std::clamp(f, 0.05f, 0.80f);
        return;
    }
    if (parse_int(value_after(line, "EsCountsAgainstMana"), &v)) {
        g_loaded.character.es_counts_against_mana = v != 0;
        return;
    }
    if (parse_float(value_after(line, "JitterSigma"), &f)) {
        g_loaded.flask.jitter_sigma_s = std::clamp(f, 0.0f, 0.40f);
        return;
    }
    if (const char* attack = value_after(line, "AttackSkill")) {
        g_loaded.pilot.attack_id = trimmed(attack);
        return;
    }
    if (parse_int(value_after(line, "KeepRange"), &v)) {
        g_loaded.pilot.range_cells = sim::clamp_attack_range(v);
        return;
    }
    if (parse_float(value_after(line, "DpsWindow"), &f)) {
        g_loaded.pilot.dps_window_s = f;
        return;
    }
    if (parse_float(value_after(line, "AttackPause"), &f)) {
        g_loaded.pilot.attack_pause_s = f;
        return;
    }
    if (parse_float(value_after(line, "DangerSpace"), &f)) {
        g_loaded.pilot.danger_space = f;
        return;
    }
    if (parse_float(value_after(line, "DangerLeave"), &f)) {
        g_loaded.pilot.danger_leave = f;
        return;
    }
    if (parse_int(value_after(line, "LootEnabled"), &v)) {
        g_loaded.pilot.loot.enabled = v != 0;
        return;
    }
    if (parse_int(value_after(line, "LootRange"), &v)) {
        g_loaded.pilot.loot.range_cells = v;
        return;
    }
    if (std::strncmp(line, "Loot", 4) == 0) {
        char* idx_end = nullptr;
        const long idx = std::strtol(line + 4, &idx_end, 10);
        if (idx_end == line + 4 || idx < 0 || idx >= sim::kMaxLootRules) {
            return;
        }
        auto& rules = g_loaded.pilot.loot.rules;
        if (rules.size() <= static_cast<std::size_t>(idx)) {
            rules.resize(static_cast<std::size_t>(idx) + 1);
        }
        auto& rule = rules[static_cast<std::size_t>(idx)];
        if (std::strncmp(idx_end, "Name=", 5) == 0) {
            rule.name = trimmed(idx_end + 5);
        } else if (std::strncmp(idx_end, "Path=", 5) == 0) {
            rule.path = trimmed(idx_end + 5);
        } else if (std::strncmp(idx_end, "Rarity=", 7) == 0 &&
                   parse_int(idx_end + 7, &v)) {
            rule.min_rarity = v;
        }
        return;
    }
    if (std::strncmp(line, "Rarity", 6) == 0) {
        char* idx_end = nullptr;
        const long idx = std::strtol(line + 6, &idx_end, 10);
        if (idx_end == line + 6 || idx < 0 ||
            idx >= static_cast<long>(g_loaded.pilot.rules.size())) {
            return;
        }
        auto& rule = g_loaded.pilot.rules[static_cast<std::size_t>(idx)];
        if (std::strncmp(idx_end, "Policy=", 7) == 0 &&
            parse_int(idx_end + 7, &v)) {
            rule.policy = sim::target_policy_from_int(v);
            return;
        }
        if (std::strncmp(idx_end, "Budget=", 7) == 0 &&
            parse_float(idx_end + 7, &f)) {
            rule.budget_s = f;
        }
        return;
    }
    if (const char* travel = value_after(line, "TravelSkill")) {
        g_loaded.explore.travel_id = trimmed(travel);
        return;
    }
    if (const char* blink = value_after(line, "BlinkSkill")) {
        g_loaded.explore.blink_id = trimmed(blink);
        return;
    }
    if (parse_float(value_after(line, "ManualPause"), &f)) {
        g_loaded.explore.manual_pause_s =
            std::clamp(f, sim::kManualPauseMin, sim::kManualPauseMax);
        return;
    }
    if (parse_int(value_after(line, "ExploreRadius"), &v)) {
        g_loaded.explore.radius =
            std::clamp(v, sim::kExploreRadiusMin, sim::kExploreRadiusMax);
        return;
    }
    if (parse_int(value_after(line, "NearbyRange"), &v)) {
        g_loaded.activity.nearby_grid_range =
            std::clamp(v, kNearbyGridRangeMin, kNearbyGridRangeMax);
        return;
    }
    if (parse_int(value_after(line, "WaitForAnimation"), &v)) {
        g_loaded.skill.wait_for_animation = v != 0;
        return;
    }
    if (parse_int(value_after(line, "DetonateMines"), &v)) {
        g_loaded.skill.detonate_mines = v != 0;
        return;
    }
    if (parse_int(value_after(line, "MinManaEnabled"), &v)) {
        g_loaded.skill.require_min_mana = v != 0;
        return;
    }
    if (parse_float(value_after(line, "MinManaThreshold"), &f)) {
        g_loaded.skill.min_mana =
            std::clamp(f, kSkillAutoMinManaMin, kSkillAutoMinManaMax);
        return;
    }
    if (std::strncmp(line, "Skill", 5) == 0) {
        char* idx_end = nullptr;
        const long idx = std::strtol(line + 5, &idx_end, 10);
        if (idx_end == line + 5 || idx < 0 || idx >= kMaxSavedSkills) {
            return;
        }
        auto& slot = g_saved_skills[static_cast<std::size_t>(idx)];
        if (std::strncmp(idx_end, "Id=", 3) == 0) {
            slot.id = trimmed(idx_end + 3);
            return;
        }
        if (std::strncmp(idx_end, "Mode=", 5) == 0 &&
            parse_int(idx_end + 5, &v)) {
            slot.mode = v;
            return;
        }
        if (std::strncmp(idx_end, "Interval=", 9) == 0 &&
            parse_float(idx_end + 9, &f)) {
            slot.interval = f;
            return;
        }
        if (std::strncmp(idx_end, "WaitAnim=", 9) == 0 &&
            parse_int(idx_end + 9, &v)) {
            slot.wait_anim = v != 0;
            return;
        }
        if (std::strncmp(idx_end, "Near=", 5) == 0 &&
            parse_int(idx_end + 5, &v)) {
            slot.only_near = v != 0;
        }
        return;
    }
    if (std::strncmp(line, "Flask", 5) != 0) {
        return;
    }
    char* slot_end = nullptr;
    const long slot = std::strtol(line + 5, &slot_end, 10);
    if (slot_end == line + 5 || slot < 0 ||
        slot >= static_cast<long>(g_saved_flasks.size())) {
        return;
    }
    auto& saved = g_saved_flasks[static_cast<std::size_t>(slot)];
    if (std::strncmp(slot_end, "Mode=", 5) == 0 && parse_int(slot_end + 5, &v)) {
        saved.mode = v;
        saved.has_mode = true;
        return;
    }
    if (std::strncmp(slot_end, "Near=", 5) == 0 && parse_int(slot_end + 5, &v)) {
        saved.only_near = v != 0;
        saved.has_mode = true;
        return;
    }
    if (std::strncmp(slot_end, "Threshold=", 10) == 0 &&
        parse_float(slot_end + 10, &f)) {
        saved.threshold =
            std::clamp(f, kFlaskAutoThresholdMin, kFlaskAutoThresholdMax);
        saved.has_mode = true;
        return;
    }
    if (std::strncmp(slot_end, "Retrigger=", 10) == 0 &&
        parse_float(slot_end + 10, &f)) {
        saved.retrigger =
            std::clamp(f, kFlaskAutoRetriggerMin, kFlaskAutoRetriggerMax);
        saved.has_mode = true;
    }
}

void apply_all(ImGuiContext*, ImGuiSettingsHandler*) {
    g_loaded.skill.rules.clear();
    for (const auto& slot : g_saved_skills) {
        if (slot.id.empty()) {
            continue;
        }
        SkillAutoRule rule;
        rule.mode = skill_auto_sanitize(slot.mode);
        rule.interval_s = std::clamp(slot.interval, kSkillAutoIntervalMin,
                                     kSkillAutoIntervalMax);
        rule.wait_for_animation = slot.wait_anim;
        rule.near_enemies = slot.only_near;
        if (rule.mode == SkillAutoMode::Off &&
            rule.interval_s == kSkillAutoIntervalDefault &&
            rule.near_enemies && rule.wait_for_animation) {
            continue;
        }
        g_loaded.skill.rules[slot.id] = rule;
    }
    for (std::size_t n = 0; n < g_saved_flasks.size(); ++n) {
        const auto& saved = g_saved_flasks[n];
        if (!saved.has_mode) {
            continue;
        }
        auto& rule = g_loaded.flask.slot[n];
        rule.mode = flask_auto_sanitize(saved.mode);
        rule.threshold = saved.threshold;
        rule.retrigger_s = saved.retrigger;
        rule.near_enemies = saved.only_near;
        g_loaded.flask.known[n] = true;
    }
    if (g_visible != nullptr) {
        *g_visible = g_loaded.visible;
    }
    if (g_map_visible != nullptr) {
        *g_map_visible = g_loaded.map_visible;
    }
    if (g_map_alpha != nullptr) {
        *g_map_alpha = g_loaded.map_alpha;
    }
    if (g_map_camera != nullptr) {
        *g_map_camera = g_loaded.map_camera;
    }
    if (g_world_overlay != nullptr) {
        *g_world_overlay = g_loaded.world_overlay;
    }
    if (g_sim != nullptr) {
        g_sim->set_flask_config(g_loaded.flask);
        g_sim->set_skill_config(g_loaded.skill);
        g_sim->set_pause_config(g_loaded.pause);
        g_sim->set_character_config(g_loaded.character);
        g_sim->set_activity_config(g_loaded.activity);
        g_sim->set_pilot_config(g_loaded.pilot);
        g_sim->set_explore_config(g_loaded.explore);
    }
}

void write_all(ImGuiContext*,
               ImGuiSettingsHandler* handler,
               ImGuiTextBuffer* buf) {
    OverlaySettings s;
    if (g_visible != nullptr) {
        s.visible = *g_visible;
    }
    if (g_map_visible != nullptr) {
        s.map_visible = *g_map_visible;
    }
    if (g_map_alpha != nullptr) {
        s.map_alpha = std::clamp(*g_map_alpha, 0.20f, 1.0f);
    }
    if (g_map_camera != nullptr) {
        s.map_camera = *g_map_camera;
    }
    if (g_world_overlay != nullptr) {
        s.world_overlay = *g_world_overlay;
    }
    if (g_sim != nullptr) {
        s.flask = g_sim->flask_config();
        s.skill = g_sim->skill_config();
        s.pause = g_sim->pause_config();
        s.character = g_sim->character_config();
        s.activity = g_sim->activity_config();
        s.pilot = g_sim->pilot_config();
        s.explore = g_sim->explore_config();
    }
    buf->appendf("[%s][Config]\n", handler->TypeName);
    buf->appendf("Visible=%d\n", s.visible ? 1 : 0);
    buf->appendf("MapVisible=%d\n", s.map_visible ? 1 : 0);
    buf->appendf("MapAlpha=%.3f\n", s.map_alpha);
    buf->appendf("MapCamera=%d\n", s.map_camera ? 1 : 0);
    buf->appendf("WorldOverlay=%d\n", s.world_overlay ? 1 : 0);
    buf->appendf("PauseEnabled=%d\n", s.pause.enabled ? 1 : 0);
    buf->appendf("PauseThreshold=%.4f\n", s.pause.threshold);
    buf->appendf("EsCountsAgainstMana=%d\n",
                 s.character.es_counts_against_mana ? 1 : 0);
    buf->appendf("JitterSigma=%.4f\n", s.flask.jitter_sigma_s);
    buf->appendf("NearbyRange=%d\n", s.activity.nearby_grid_range);
    buf->appendf("ExploreRadius=%d\n", s.explore.radius);
    buf->appendf("ManualPause=%.2f\n", s.explore.manual_pause_s);
    buf->appendf("TravelSkill=%s\n", s.explore.travel_id.c_str());
    buf->appendf("BlinkSkill=%s\n", s.explore.blink_id.c_str());
    buf->appendf("AttackSkill=%s\n", s.pilot.attack_id.c_str());
    buf->appendf("KeepRange=%d\n", s.pilot.range_cells);
    buf->appendf("AttackPause=%.3f\n", s.pilot.attack_pause_s);
    buf->appendf("DpsWindow=%.3f\n", s.pilot.dps_window_s);
    buf->appendf("DangerSpace=%.3f\n", s.pilot.danger_space);
    buf->appendf("DangerLeave=%.3f\n", s.pilot.danger_leave);
    for (std::size_t i = 0; i < s.pilot.rules.size(); ++i) {
        buf->appendf("Rarity%zuPolicy=%d\n", i,
                     static_cast<int>(s.pilot.rules[i].policy));
        buf->appendf("Rarity%zuBudget=%.1f\n", i, s.pilot.rules[i].budget_s);
    }
    buf->appendf("WaitForAnimation=%d\n", s.skill.wait_for_animation ? 1 : 0);
    buf->appendf("DetonateMines=%d\n", s.skill.detonate_mines ? 1 : 0);
    buf->appendf("MinManaEnabled=%d\n", s.skill.require_min_mana ? 1 : 0);
    buf->appendf("MinManaThreshold=%.4f\n", s.skill.min_mana);
    for (int i = 0; i < static_cast<int>(s.flask.slot.size()); ++i) {
        if (!s.flask.known[static_cast<std::size_t>(i)]) {
            continue;
        }
        const auto& rule = s.flask.slot[static_cast<std::size_t>(i)];
        buf->appendf("Flask%dMode=%d\n", i, static_cast<int>(rule.mode));
        buf->appendf("Flask%dThreshold=%.4f\n", i, rule.threshold);
        buf->appendf("Flask%dRetrigger=%.4f\n", i, rule.retrigger_s);
        buf->appendf("Flask%dNear=%d\n", i, rule.near_enemies ? 1 : 0);
    }
    std::vector<std::pair<std::string, SkillAutoRule>> skills;
    skills.reserve(s.skill.rules.size());
    for (const auto& [id, rule] : s.skill.rules) {
        if (id.empty()) {
            continue;
        }
        if (skill_auto_sanitize(static_cast<int>(rule.mode)) ==
                SkillAutoMode::Off &&
            rule.interval_s == kSkillAutoIntervalDefault &&
            rule.near_enemies && rule.wait_for_animation) {
            continue;
        }
        skills.emplace_back(id, rule);
    }
    std::sort(skills.begin(), skills.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    const int n = static_cast<int>(skills.size());
    const int count = n < kMaxSavedSkills ? n : kMaxSavedSkills;
    for (int i = 0; i < count; ++i) {
        buf->appendf("Skill%dId=%s\n", i, skills[static_cast<std::size_t>(i)].first.c_str());
        buf->appendf("Skill%dMode=%d\n", i,
                     static_cast<int>(skills[static_cast<std::size_t>(i)].second.mode));
        buf->appendf("Skill%dInterval=%.4f\n", i,
                     skills[static_cast<std::size_t>(i)].second.interval_s);
        buf->appendf("Skill%dWaitAnim=%d\n", i,
                     skills[static_cast<std::size_t>(i)].second.wait_for_animation
                         ? 1
                         : 0);
        buf->appendf("Skill%dNear=%d\n", i,
                     skills[static_cast<std::size_t>(i)].second.near_enemies ? 1
                                                                            : 0);
    }
    buf->append("\n");
}

}  // namespace

const char* imgui_ini_path() {
    static const std::string path = utf8_from_wide(ini_path_wide().c_str());
    if (path.empty()) {
        return nullptr;
    }
    return path.c_str();
}

void install_settings(sim::Sim& sim, bool* visible, bool* map_visible,
                      float* map_alpha, bool* map_camera, bool* world_overlay) {
    g_sim = &sim;
    g_visible = visible;
    g_map_visible = map_visible;
    g_map_alpha = map_alpha;
    g_map_camera = map_camera;
    g_world_overlay = world_overlay;

    ImGuiSettingsHandler handler{};
    handler.TypeName = "PoeRe";
    handler.TypeHash = ImHashStr("PoeRe");
    handler.ClearAllFn = &clear_all;
    handler.ReadOpenFn = &read_open;
    handler.ReadLineFn = &read_line;
    handler.ApplyAllFn = &apply_all;
    handler.WriteAllFn = &write_all;
    ImGui::AddSettingsHandler(&handler);
    if (const char* ini = imgui_ini_path()) {
        dbg("settings ini %s", ini);
    }
}

void mark_settings_dirty() {
    if (GImGui != nullptr) {
        ImGui::MarkIniSettingsDirty();
    }
}

}  // namespace poe::ui
