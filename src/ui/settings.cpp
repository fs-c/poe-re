#include "ui/ui.hpp"

#include "base/event_log.hpp"

#include "imgui.h"
#include "imgui_internal.h"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <charconv>
#include <cstdio>
#include <string>
#include <string_view>
#include <set>
#include <type_traits>
#include <unordered_map>

namespace poe::ui {
namespace {

// AutoPlayConfig's fields (sim::visit_fields) by their ini keys.
template <typename F>
struct IniAutoPlay {
    F& f;

    template <typename T>
    void operator()(const char* key, const char*, T& v) {
        f(key, v);
    }
    void targets(std::array<sim::RarityRule, 4>& rules) {
        for (std::size_t i = 0; i < rules.size(); ++i) {
            char key[32];
            std::snprintf(key, sizeof(key), "Rarity%zuPolicy", i);
            f(key, rules[i].policy);
            std::snprintf(key, sizeof(key), "Rarity%zuBudget", i);
            f(key, rules[i].worth);
        }
    }
    void loot_rules(std::vector<sim::LootRule>& rules) {
        f.list("Loot", rules, [](auto& g, sim::LootRule& r) {
            g("Name", r.name);
            g("Path", r.path);
            g("Rarity", r.min_rarity);
            g("Worth", r.worth);
        });
    }
    // By the kind's name, so new kinds leave the others' rules be.
    void activate(std::array<sim::ActivateRule, kMapPoiKinds>& rules) {
        for (std::size_t i = 0; i < rules.size(); ++i) {
            const auto kind = static_cast<MapPoiKind>(i);
            if (!activatable(kind)) {
                continue;
            }
            std::string name;
            for (const char* c = poi_name(kind); *c != '\0'; ++c) {
                if (*c != ' ') {
                    name += *c;
                }
            }
            char key[48];
            std::snprintf(key, sizeof(key), "Activate-%s-Policy", name.c_str());
            f(key, rules[i].policy);
            std::snprintf(key, sizeof(key), "Activate-%s-Stay", name.c_str());
            f(key, rules[i].stay_s);
            std::snprintf(key, sizeof(key), "Activate-%s-Worth", name.c_str());
            f(key, rules[i].worth);
        }
    }
};

// Every saved value, by its ini key. The one list both reads and writes.
template <typename F>
void fields(F& f, sim::Config& c, View& v) {
    f("Visible", v.panel);
    f("MapVisible", v.map);
    auto& m = v.map_opts;
    f("MapLayout", m.layout);
    for (int i = 0; i < kMapLayouts; ++i) {
        // Window, Overlay.
        const char* layout = i == 0 ? "MapWindow" : "MapOverlay";
        auto& look = m.looks[i];
        char key[32];
        std::snprintf(key, sizeof(key), "%sTurn", layout);
        f(key, look.turn);
        std::snprintf(key, sizeof(key), "%sZoom", layout);
        f(key, look.zoom);
        std::snprintf(key, sizeof(key), "%sBackdrop", layout);
        f(key, look.backdrop);
        std::snprintf(key, sizeof(key), "%sFill", layout);
        f(key, look.fill);
        std::snprintf(key, sizeof(key), "%sOutline", layout);
        f(key, look.outline);
    }
    f("MapOutlineColor", m.outline_rgb);
    f("MapOutlineWidth", m.outline_width);
    f("MapMarks", m.marks);
    f("MapBorder", m.border);
    f("MapStatus", m.status);
    f("MapCoverage", m.coverage);
    f("MapAreas", m.areas);
    f("MapRoute", m.route);
    f("MapAutoPlay", m.autoplay);
    f("MapRanges", m.ranges);
    f("MapMonsters", m.monsters);
    f("MapPois", m.pois);
    f("MapLabels", m.labels);
    f("WorldOverlay", v.world);
    f("CellGrid", v.cell_grid);
    f("PauseEnabled", c.pause_at_low_health);
    f("PauseThreshold", c.pause_threshold);
    f("EsCountsAgainstMana", c.es_counts_against_mana);
    f("NearbyRange", c.near_range);
    f("JitterSigma", c.jitter_s);
    f("MinManaEnabled", c.hold_at_low_mana);
    f("MinManaThreshold", c.min_mana);
    f("DetonateMines", c.detonate_mines);
    f("EventLogCapMb", c.event_log_cap_mb);
    IniAutoPlay<F> a{f};
    sim::visit_fields(c.auto_play, a);
    f.list("Flask", c.flasks, [](auto& g, sim::FlaskRule& r) {
        g("Key", r.key);
        g("Mode", r.mode);
        g("Threshold", r.threshold);
        g("Retrigger", r.retrigger_s);
        g("Near", r.near_enemies);
    });
    f.list("Skill", c.skills, [](auto& g, sim::SkillRule& r) {
        g("Id", r.id);
        g("Mode", r.mode);
        g("Interval", r.interval_s);
        g("WaitAnim", r.wait_for_animation);
        g("Near", r.near_enemies);
    });
}

struct Writer {
    ImGuiTextBuffer* buf;
    std::string prefix;  // a list item's, e.g. "Skill3"

    void operator()(const char* key, bool& v) { line(key, v ? "1" : "0"); }
    void operator()(const char* key, int& v) { line(key, std::to_string(v)); }
    void operator()(const char* key, float& v) {
        char text[32];
        std::snprintf(text, sizeof(text), "%.4f", v);
        line(key, text);
    }
    void operator()(const char* key, std::string& v) { line(key, v); }
    template <typename E>
        requires std::is_enum_v<E>
    void operator()(const char* key, E& v) {
        line(key, std::to_string(static_cast<int>(v)));
    }
    template <typename T, typename Item>
    void list(const char* name, std::vector<T>& items, Item&& item) {
        for (std::size_t i = 0; i < items.size(); ++i) {
            Writer w{buf, prefix + name + std::to_string(i)};
            item(w, items[i]);
        }
    }

    void line(const char* key, const std::string& value) {
        buf->appendf("%s%s=%s\n", prefix.c_str(), key, value.c_str());
    }
};

// The list items each line read named ("Loot" 3), so that items missing in
// between (an index skipped in the ini) are dropped, not left as defaults.
std::unordered_map<std::string, std::set<std::size_t>> g_read_items;

// Parses the one line it was given into the field its key names.
struct Reader {
    std::string_view key;
    std::string_view value;

    void operator()(const char* name, bool& v) {
        int i = 0;
        if (key == name && parse(i)) {
            v = i != 0;
        }
    }
    void operator()(const char* name, int& v) {
        if (key == name) {
            parse(v);
        }
    }
    void operator()(const char* name, float& v) {
        if (key == name) {
            parse(v);
        }
    }
    void operator()(const char* name, std::string& v) {
        if (key == name) {
            v = value;
        }
    }
    template <typename E>
        requires std::is_enum_v<E>
    void operator()(const char* name, E& v) {
        int i = 0;
        if (key == name && parse(i)) {
            v = static_cast<E>(i);
        }
    }
    // "<name><index><field>=value", e.g. "Skill3Mode=1". Missing items in
    // between are default rules, dropped later when they have no key.
    template <typename T, typename Item>
    void list(const char* name, std::vector<T>& items, Item&& item) {
        const std::string_view n(name);
        if (!key.starts_with(n)) {
            return;
        }
        const auto rest = key.substr(n.size());
        std::size_t index = 0;
        const auto [end, ec] = std::from_chars(rest.data(), rest.data() + rest.size(), index);
        if (ec != std::errc{} || end == rest.data() || index >= sim::kMaxRules) {
            return;
        }
        if (items.size() <= index) {
            items.resize(index + 1);
        }
        g_read_items[std::string(n)].insert(index);
        Reader r{rest.substr(static_cast<std::size_t>(end - rest.data())), value};
        item(r, items[index]);
    }

    template <typename T>
    bool parse(T& out) const {
        const auto [end, ec] = std::from_chars(value.data(), value.data() + value.size(), out);
        return ec == std::errc{} && end != value.data();
    }
};

sim::Sim* g_sim = nullptr;
View* g_view = nullptr;
// What the ini holds, between reading it and applying it.
sim::Config g_loaded_cfg;
View g_loaded_view;

std::wstring ini_path() {
    wchar_t appdata[MAX_PATH]{};
    const DWORD n = GetEnvironmentVariableW(L"APPDATA", appdata, MAX_PATH);
    if (n > 0 && n < MAX_PATH) {
        std::wstring dir = std::wstring(appdata) + L"\\poe-re";
        CreateDirectoryW(dir.c_str(), nullptr);
        return dir + L"\\imgui.ini";
    }
    // Beside the DLL.
    HMODULE mod = nullptr;
    wchar_t dll[MAX_PATH]{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&ini_path), &mod) ||
        GetModuleFileNameW(mod, dll, MAX_PATH) == 0) {
        return {};
    }
    std::wstring path(dll);
    return path.substr(0, path.find_last_of(L"\\/") + 1) + L"imgui.ini";
}

// What the ini would hold now: compared once a frame with what it held.
std::string g_saved;

std::string settings_text(sim::Config cfg, View view) {
    ImGuiTextBuffer buf;
    Writer w{&buf, ""};
    fields(w, cfg, view);
    return buf.c_str();
}

// Only the items of `items` whose index a line named.
template <typename T>
void keep_read(std::vector<T>& items, const char* name) {
    const auto& read = g_read_items[name];
    std::vector<T> kept;
    for (std::size_t i = 0; i < items.size(); ++i) {
        if (read.contains(i)) {
            kept.push_back(std::move(items[i]));
        }
    }
    items = std::move(kept);
}

void clear_all(ImGuiContext*, ImGuiSettingsHandler*) {
    g_loaded_cfg = {};
    g_loaded_view = {};
    g_read_items.clear();
}

void* read_open(ImGuiContext*, ImGuiSettingsHandler*, const char* name) {
    return std::string_view(name) == "Config" ? &g_loaded_cfg : nullptr;
}

void read_line(ImGuiContext*, ImGuiSettingsHandler*, void*, const char* line) {
    std::string_view text(line);
    while (!text.empty() && (text.back() == '\r' || text.back() == ' ')) {
        text.remove_suffix(1);
    }
    const auto eq = text.find('=');
    if (eq == std::string_view::npos) {
        return;
    }
    Reader r{text.substr(0, eq), text.substr(eq + 1)};
    fields(r, g_loaded_cfg, g_loaded_view);
}

void apply_all(ImGuiContext*, ImGuiSettingsHandler*) {
    keep_read(g_loaded_cfg.auto_play.loot_rules, "Loot");
    keep_read(g_loaded_cfg.flasks, "Flask");
    keep_read(g_loaded_cfg.skills, "Skill");
    sanitize(g_loaded_view);
    *g_view = g_loaded_view;
    g_sim->set_config(g_loaded_cfg);
    g_saved = settings_text(g_sim->config(), *g_view);
}

void write_all(ImGuiContext*, ImGuiSettingsHandler* handler, ImGuiTextBuffer* buf) {
    auto cfg = g_sim->config();
    auto view = *g_view;
    buf->appendf("[%s][Config]\n", handler->TypeName);
    Writer w{buf, ""};
    fields(w, cfg, view);
    buf->append("\n");
    g_saved = settings_text(cfg, view);
}

}  // namespace

void install_settings(sim::Sim& sim, View& view) {
    g_sim = &sim;
    g_view = &view;
    static const std::string path = utf8_from_wide(ini_path());
    ImGui::GetIO().IniFilename = path.empty() ? nullptr : path.c_str();
    ImGuiSettingsHandler handler{};
    handler.TypeName = "PoeRe";
    handler.TypeHash = ImHashStr("PoeRe");
    handler.ClearAllFn = &clear_all;
    handler.ReadOpenFn = &read_open;
    handler.ReadLineFn = &read_line;
    handler.ApplyAllFn = &apply_all;
    handler.WriteAllFn = &write_all;
    ImGui::AddSettingsHandler(&handler);
    auto e = events().event("host");
    e.add("what", "settings").add("ok", !path.empty()).add("path", path);
    events().write(std::move(e));
}

void save_settings_when_changed() {
    if (GImGui == nullptr || g_sim == nullptr) {
        return;
    }
    if (auto now = settings_text(g_sim->config(), *g_view); now != g_saved) {
        g_saved = std::move(now);
        ImGui::MarkIniSettingsDirty();
    }
}

void sanitize(View& view) {
    auto& m = view.map_opts;
    const auto in = [](auto& v, auto lo, auto hi) { v = std::clamp(v, lo, hi); };
    if (static_cast<int>(m.layout) < 0 || static_cast<int>(m.layout) >= kMapLayouts) {
        m.layout = MapLayout::Window;
    }
    for (auto& look : m.looks) {
        if (static_cast<int>(look.turn) < 0 ||
            static_cast<int>(look.turn) > static_cast<int>(MapTurn::Perspective)) {
            look.turn = MapTurn::North;
        }
        in(look.zoom, kZoomFit.min, kZoomFit.max);
        in(look.backdrop, 0.0f, 1.0f);
        in(look.fill, 0.0f, 1.0f);
        in(look.outline, 0.0f, 1.0f);
    }
    in(m.outline_rgb, 0, 0xFFFFFF);
    in(m.outline_width, 1.0f, 4.0f);
    in(m.marks, 0.5f, 3.0f);
}

}  // namespace poe::ui
