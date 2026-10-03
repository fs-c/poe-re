#include "ui/settings.hpp"

#include "host/log.hpp"
#include "sim/sim.hpp"

#include "sim/skill_auto.hpp"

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
using poe::overlay::dbg;
namespace {

struct OverlaySettings {
    bool visible = true;
    bool map_visible = false;
    float map_alpha = 0.60f;
    bool map_camera = false;
    FlaskAutoConfig flask{};
    SkillAutoConfig skill{};
    LowLifePauseConfig pause{};
    ActivityConfig activity{};
    sim::CombatConfig combat{};
    sim::ExploreConfig explore{};
};

sim::Sim* g_sim = nullptr;
bool* g_visible = nullptr;
bool* g_map_visible = nullptr;
float* g_map_alpha = nullptr;
bool* g_map_camera = nullptr;
OverlaySettings g_loaded{};

constexpr int kMaxSavedSkills = 48;
constexpr int kMaxSavedFlasks = 32;

struct SavedSkillRule {
    std::string id;
    int mode = 0;
    float interval = kSkillAutoIntervalDefault;
    bool wait_anim = true;
    bool only_near = true;
    bool near_set = false;
};

struct SavedFlaskRule {
    std::string id;
    int mode = 0;
    float threshold = kFlaskAutoThresholdDefault;
    float retrigger = kFlaskAutoRetriggerDefault;
    bool only_near = true;
    bool near_set = false;
    bool has_id = false;
};

std::array<SavedSkillRule, kMaxSavedSkills> g_saved_skills{};
std::array<SavedFlaskRule, kMaxSavedFlasks> g_saved_flasks{};
bool g_saved_require_activity = true;

std::string utf8_from_wide(const wchar_t* wide) {
    if (wide == nullptr || wide[0] == L'\0') {
        return {};
    }
    const int bytes =
        WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr);
    if (bytes <= 1) {
        return {};
    }
    std::string out(static_cast<std::size_t>(bytes - 1), '\0');
    WideCharToMultiByte(CP_UTF8, 0, wide, -1, out.data(), bytes, nullptr,
                        nullptr);
    return out;
}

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
    g_saved_require_activity = true;
}

void* read_open(ImGuiContext*, ImGuiSettingsHandler*, const char* name) {
    if (std::strcmp(name, "Config") != 0) {
        return nullptr;
    }
    g_saved_skills = {};
    g_saved_flasks = {};
    g_saved_require_activity = true;
    g_loaded.flask = {};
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
    if (parse_int(value_after(line, "PauseEnabled"), &v)) {
        g_loaded.pause.enabled = v != 0;
        return;
    }
    if (parse_float(value_after(line, "PauseThreshold"), &f)) {
        g_loaded.pause.threshold = std::clamp(f, 0.05f, 0.80f);
        return;
    }
    if (parse_float(value_after(line, "JitterSigma"), &f)) {
        g_loaded.flask.jitter_sigma_s = std::clamp(f, 0.0f, 0.40f);
        return;
    }
    if (const char* attack = value_after(line, "AttackSkill")) {
        std::string id = attack;
        while (!id.empty() && (id.back() == '\r' || id.back() == ' ')) {
            id.pop_back();
        }
        g_loaded.combat.attack_id = std::move(id);
        return;
    }
    if (parse_int(value_after(line, "PlayStyle"), &v)) {
        g_loaded.combat.style = sim::play_style_from_int(v);
        return;
    }
    if (const char* heavy = value_after(line, "HeavySkill")) {
        std::string id = heavy;
        while (!id.empty() && (id.back() == '\r' || id.back() == ' ')) {
            id.pop_back();
        }
        g_loaded.combat.heavy_skill_id = std::move(id);
        return;
    }
    if (parse_int(value_after(line, "KeepRange"), &v)) {
        g_loaded.combat.range_cells = sim::clamp_keep_range(v);
        return;
    }
    if (parse_int(value_after(line, "RfAura"), &v)) {
        g_loaded.combat.aura_cells = sim::clamp_rf_aura(v);
        return;
    }
    if (parse_int(value_after(line, "Weave"), &v)) {
        g_loaded.combat.weave = v != 0;
        return;
    }
    if (parse_int(value_after(line, "PoiDistance"), &v)) {
        g_loaded.explore.poi_distance =
            std::clamp(v, sim::kPoiDistanceMin, sim::kPoiDistanceMax);
        return;
    }
    if (parse_int(value_after(line, "NearbyRange"), &v)) {
        g_loaded.activity.nearby_grid_range =
            std::clamp(v, kNearbyGridRangeMin, kNearbyGridRangeMax);
        return;
    }
    if (parse_int(value_after(line, "RequireActivity"), &v)) {
        g_saved_require_activity = v != 0;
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
            slot.id = idx_end + 3;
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
            slot.near_set = true;
        }
        return;
    }
    if (std::strncmp(line, "Flask", 5) != 0) {
        return;
    }
    char* slot_end = nullptr;
    const long slot = std::strtol(line + 5, &slot_end, 10);
    if (slot_end == line + 5 || slot < 0 || slot >= kMaxSavedFlasks) {
        return;
    }
    const auto i = static_cast<std::size_t>(slot);
    auto& saved = g_saved_flasks[i];
    if (std::strncmp(slot_end, "Id=", 3) == 0) {
        saved.id = slot_end + 3;
        while (!saved.id.empty() &&
               (saved.id.back() == '\r' || saved.id.back() == ' ')) {
            saved.id.pop_back();
        }
        saved.has_id = !saved.id.empty();
        return;
    }
    if (std::strncmp(slot_end, "Mode=", 5) == 0 && parse_int(slot_end + 5, &v)) {
        saved.mode = v;
        return;
    }
    if (std::strncmp(slot_end, "Near=", 5) == 0 && parse_int(slot_end + 5, &v)) {
        saved.only_near = v != 0;
        saved.near_set = true;
        return;
    }
    if (std::strncmp(slot_end, "Threshold=", 10) == 0 &&
        parse_float(slot_end + 10, &f)) {
        saved.threshold =
            std::clamp(f, kFlaskAutoThresholdMin, kFlaskAutoThresholdMax);
        if (slot <= 4) {
            g_loaded.flask.legacy_threshold[i] = saved.threshold;
        }
        return;
    }
    if (std::strncmp(slot_end, "Retrigger=", 10) == 0 &&
        parse_float(slot_end + 10, &f)) {
        saved.retrigger =
            std::clamp(f, kFlaskAutoRetriggerMin, kFlaskAutoRetriggerMax);
        if (slot <= 4) {
            g_loaded.flask.legacy_retrigger[i] = saved.retrigger;
        }
        return;
    }
    if (*slot_end == '=' && slot <= 4 && parse_int(slot_end + 1, &v)) {
        g_loaded.flask.legacy_slot[i] = flask_auto_sanitize(v);
        g_loaded.flask.legacy_pending = true;
    }
}

void apply_all(ImGuiContext*, ImGuiSettingsHandler*) {
    g_loaded.skill.rules.clear();
    g_loaded.flask.rules.clear();
    for (const auto& slot : g_saved_skills) {
        if (slot.id.empty()) {
            continue;
        }
        SkillAutoRule rule;
        rule.mode = skill_auto_sanitize(slot.mode);
        rule.interval_s = std::clamp(slot.interval, kSkillAutoIntervalMin,
                                     kSkillAutoIntervalMax);
        rule.wait_for_animation = slot.wait_anim;
        rule.near_enemies =
            slot.near_set ? slot.only_near : g_saved_require_activity;
        if (rule.mode == SkillAutoMode::Off &&
            rule.interval_s == kSkillAutoIntervalDefault &&
            rule.near_enemies && rule.wait_for_animation) {
            continue;
        }
        g_loaded.skill.rules[slot.id] = rule;
    }
    for (const auto& slot : g_saved_flasks) {
        if (!slot.has_id || slot.id.empty()) {
            continue;
        }
        FlaskAutoRule rule;
        rule.mode = flask_auto_sanitize(slot.mode);
        rule.threshold = std::clamp(slot.threshold, kFlaskAutoThresholdMin,
                                    kFlaskAutoThresholdMax);
        rule.retrigger_s = std::clamp(slot.retrigger, kFlaskAutoRetriggerMin,
                                      kFlaskAutoRetriggerMax);
        rule.near_enemies =
            slot.near_set ? slot.only_near : g_saved_require_activity;
        if (rule.mode == FlaskAutoMode::Off &&
            rule.threshold == kFlaskAutoThresholdDefault &&
            rule.retrigger_s == kFlaskAutoRetriggerDefault &&
            rule.near_enemies) {
            continue;
        }
        g_loaded.flask.rules[slot.id] = rule;
    }
    if (g_loaded.flask.legacy_pending) {
        g_loaded.flask.legacy_near_enemies = g_saved_require_activity;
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
    if (g_sim != nullptr) {
        g_sim->set_flask_config(g_loaded.flask);
        g_sim->set_skill_config(g_loaded.skill);
        g_sim->set_pause_config(g_loaded.pause);
        g_sim->set_activity_config(g_loaded.activity);
        g_sim->set_combat_config(g_loaded.combat);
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
    if (g_sim != nullptr) {
        s.flask = g_sim->flask_config();
        s.skill = g_sim->skill_config();
        s.pause = g_sim->pause_config();
        s.activity = g_sim->activity_config();
        s.combat = g_sim->combat_config();
        s.explore = g_sim->explore_config();
    }
    buf->appendf("[%s][Config]\n", handler->TypeName);
    buf->appendf("Visible=%d\n", s.visible ? 1 : 0);
    buf->appendf("MapVisible=%d\n", s.map_visible ? 1 : 0);
    buf->appendf("MapAlpha=%.3f\n", s.map_alpha);
    buf->appendf("MapCamera=%d\n", s.map_camera ? 1 : 0);
    buf->appendf("PauseEnabled=%d\n", s.pause.enabled ? 1 : 0);
    buf->appendf("PauseThreshold=%.4f\n", s.pause.threshold);
    buf->appendf("JitterSigma=%.4f\n", s.flask.jitter_sigma_s);
    buf->appendf("NearbyRange=%d\n", s.activity.nearby_grid_range);
    buf->appendf("PoiDistance=%d\n", s.explore.poi_distance);
    buf->appendf("AttackSkill=%s\n", s.combat.attack_id.c_str());
    buf->appendf("PlayStyle=%d\n", static_cast<int>(s.combat.style));
    buf->appendf("HeavySkill=%s\n", s.combat.heavy_skill_id.c_str());
    buf->appendf("KeepRange=%d\n", s.combat.range_cells);
    buf->appendf("RfAura=%d\n", s.combat.aura_cells);
    buf->appendf("Weave=%d\n", s.combat.weave ? 1 : 0);
    buf->appendf("WaitForAnimation=%d\n", s.skill.wait_for_animation ? 1 : 0);
    buf->appendf("DetonateMines=%d\n", s.skill.detonate_mines ? 1 : 0);
    buf->appendf("MinManaEnabled=%d\n", s.skill.require_min_mana ? 1 : 0);
    buf->appendf("MinManaThreshold=%.4f\n", s.skill.min_mana);
    if (s.flask.legacy_pending) {
        buf->appendf("RequireActivity=%d\n",
                     s.flask.legacy_near_enemies ? 1 : 0);
        for (int i = 0; i < 5; ++i) {
            const auto n = static_cast<std::size_t>(i);
            buf->appendf("Flask%d=%d\n", i, static_cast<int>(s.flask.legacy_slot[n]));
            buf->appendf("Flask%dThreshold=%.4f\n", i, s.flask.legacy_threshold[n]);
            buf->appendf("Flask%dRetrigger=%.4f\n", i, s.flask.legacy_retrigger[n]);
        }
    }
    std::vector<std::pair<std::string, FlaskAutoRule>> flasks;
    flasks.reserve(s.flask.rules.size());
    for (const auto& [id, rule] : s.flask.rules) {
        if (id.empty()) {
            continue;
        }
        const auto mode = flask_auto_sanitize(static_cast<int>(rule.mode));
        if (mode == FlaskAutoMode::Off &&
            rule.threshold == kFlaskAutoThresholdDefault &&
            rule.retrigger_s == kFlaskAutoRetriggerDefault &&
            rule.near_enemies) {
            continue;
        }
        flasks.emplace_back(id, rule);
    }
    std::sort(flasks.begin(), flasks.end(),
              [](const auto& a, const auto& b) { return a.first < b.first; });
    const int flask_n = static_cast<int>(flasks.size());
    const int flask_count =
        flask_n < kMaxSavedFlasks ? flask_n : kMaxSavedFlasks;
    for (int i = 0; i < flask_count; ++i) {
        const auto& [id, rule] = flasks[static_cast<std::size_t>(i)];
        buf->appendf("Flask%dId=%s\n", i, id.c_str());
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
                      float* map_alpha, bool* map_camera) {
    g_sim = &sim;
    g_visible = visible;
    g_map_visible = map_visible;
    g_map_alpha = map_alpha;
    g_map_camera = map_camera;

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
