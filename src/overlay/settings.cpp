#include "overlay/settings.hpp"

#include "overlay/hud.hpp"
#include "overlay/log.hpp"

#include "imgui.h"
#include "imgui_internal.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <string>

namespace poe::overlay {
namespace {

struct OverlaySettings {
    bool visible = true;
    FlaskAutoConfig flask{};
    LowLifePauseConfig pause{};
    ActivityConfig activity{};
};

Hud* g_hud = nullptr;
bool* g_visible = nullptr;
OverlaySettings g_loaded{};
bool g_saw_require_activity = false;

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
    g_saw_require_activity = false;
}

void* read_open(ImGuiContext*, ImGuiSettingsHandler*, const char* name) {
    if (std::strcmp(name, "Config") != 0) {
        return nullptr;
    }
    g_saw_require_activity = false;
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
    if (parse_int(value_after(line, "NearbyRange"), &v)) {
        g_loaded.activity.nearby_grid_range =
            std::clamp(v, kNearbyGridRangeMin, kNearbyGridRangeMax);
        return;
    }
    if (parse_int(value_after(line, "RequireActivity"), &v)) {
        g_loaded.flask.require_activity = v != 0;
        g_saw_require_activity = true;
        return;
    }
    if (std::strncmp(line, "Flask", 5) != 0) {
        return;
    }
    char* slot_end = nullptr;
    const long slot = std::strtol(line + 5, &slot_end, 10);
    if (slot_end == line + 5 || slot < 0 || slot > 4) {
        return;
    }
    const auto i = static_cast<std::size_t>(slot);
    if (std::strncmp(slot_end, "Activity=", 9) == 0 &&
        parse_int(slot_end + 9, &v)) {
        if (!g_saw_require_activity && v == 0) {
            g_loaded.flask.require_activity = false;
        }
        return;
    }
    if (std::strncmp(slot_end, "Threshold=", 10) == 0 &&
        parse_float(slot_end + 10, &f)) {
        g_loaded.flask.threshold[i] =
            std::clamp(f, kFlaskAutoThresholdMin, kFlaskAutoThresholdMax);
        return;
    }
    if (*slot_end == '=' && parse_int(slot_end + 1, &v)) {
        g_loaded.flask.slot[i] = flask_auto_sanitize(v);
    }
}

void apply_all(ImGuiContext*, ImGuiSettingsHandler*) {
    if (g_visible != nullptr) {
        *g_visible = g_loaded.visible;
    }
    if (g_hud != nullptr) {
        g_hud->set_flask_config(g_loaded.flask);
        g_hud->set_pause_config(g_loaded.pause);
        g_hud->set_activity_config(g_loaded.activity);
    }
}

void write_all(ImGuiContext*,
               ImGuiSettingsHandler* handler,
               ImGuiTextBuffer* buf) {
    OverlaySettings s;
    if (g_visible != nullptr) {
        s.visible = *g_visible;
    }
    if (g_hud != nullptr) {
        s.flask = g_hud->flask_config();
        s.pause = g_hud->pause_config();
        s.activity = g_hud->activity_config();
    }
    buf->appendf("[%s][Config]\n", handler->TypeName);
    buf->appendf("Visible=%d\n", s.visible ? 1 : 0);
    buf->appendf("PauseEnabled=%d\n", s.pause.enabled ? 1 : 0);
    buf->appendf("PauseThreshold=%.4f\n", s.pause.threshold);
    buf->appendf("JitterSigma=%.4f\n", s.flask.jitter_sigma_s);
    buf->appendf("NearbyRange=%d\n", s.activity.nearby_grid_range);
    buf->appendf("RequireActivity=%d\n", s.flask.require_activity ? 1 : 0);
    for (int i = 0; i < 5; ++i) {
        buf->appendf("Flask%d=%d\n", i,
                     static_cast<int>(s.flask.slot[static_cast<std::size_t>(i)]));
        buf->appendf("Flask%dThreshold=%.4f\n", i,
                     s.flask.threshold[static_cast<std::size_t>(i)]);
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

void install_settings(Hud& hud, bool* visible) {
    g_hud = &hud;
    g_visible = visible;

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

}  // namespace poe::overlay
