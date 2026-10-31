#include "sim/recorder.hpp"

#include "game/log.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cmath>
#include <cstdio>
#include <mutex>
#include <string>
#include <string_view>

namespace poe::sim {
namespace {

using Clock = std::chrono::steady_clock;

// The file being written, shared with the debug-log sink (any thread).
std::mutex g_mu;
std::FILE* g_file = nullptr;
Clock::time_point g_start{};

constexpr auto kFlushEvery = std::chrono::seconds(1);
constexpr auto kWorldEvery = std::chrono::milliseconds(250);
constexpr auto kMoveEvery = std::chrono::milliseconds(50);

void put(std::string& out, std::string_view s) {
    out += '"';
    for (const char c : s) {
        const auto u = static_cast<unsigned char>(c);
        if (c == '"' || c == '\\') {
            out += '\\';
            out += c;
        } else if (u < 0x20) {
            char buf[8];
            std::snprintf(buf, sizeof(buf), "\\u%04x", u);
            out += buf;
        } else {
            out += c;
        }
    }
    out += '"';
}

void put(std::string& out, double v) {
    char buf[32];
    std::snprintf(buf, sizeof(buf), "%.3f", std::isfinite(v) ? v : 1e9);
    // Trailing zeros say nothing.
    std::string_view s(buf);
    if (s.find('.') != std::string_view::npos) {
        while (s.back() == '0') {
            s.remove_suffix(1);
        }
        if (s.back() == '.') {
            s.remove_suffix(1);
        }
    }
    out += s;
}

void put(std::string& out, int v) {
    out += std::to_string(v);
}

void put(std::string& out, GridPoint p) {
    out += '[';
    put(out, p.x);
    out += ',';
    put(out, p.y);
    out += ']';
}

void write_line(std::string& line) {
    line += '\n';
    std::lock_guard<std::mutex> lock(g_mu);
    if (g_file != nullptr) {
        std::fwrite(line.data(), 1, line.size(), g_file);
    }
}

void sink(const char* text) {
    std::string line = "{\"type\":\"log\",\"t\":";
    put(line, std::chrono::duration<double>(Clock::now() - g_start).count());
    line += ",\"line\":";
    put(line, text);
    line += '}';
    write_line(line);
}

const char* did_name(Intent::Do d) {
    switch (d) {
        case Intent::Do::Wait:
            return "wait";
        case Intent::Do::Move:
            return "move";
        case Intent::Do::Cast:
            return "cast";
        case Intent::Do::Interact:
            return "interact";
        case Intent::Do::Route:
            return "route";
    }
    return "?";
}

const char* stop_state_name(StopState s) {
    switch (s) {
        case StopState::Pending:
            return "pending";
        case StopState::Reached:
            return "reached";
        case StopState::Passed:
            return "passed";
        case StopState::Skipped:
            return "skipped";
    }
    return "?";
}

std::wstring dll_dir() {
    HMODULE mod = nullptr;
    wchar_t path[MAX_PATH]{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&dll_dir), &mod)) {
        return {};
    }
    const DWORD n = GetModuleFileNameW(mod, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        return {};
    }
    std::wstring dir(path, n);
    return dir.substr(0, dir.find_last_of(L"\\/"));
}

std::string utf8(const std::wstring& w) {
    const int n = WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()),
                                      nullptr, 0, nullptr, nullptr);
    std::string out(static_cast<std::size_t>(n), '\0');
    WideCharToMultiByte(CP_UTF8, 0, w.c_str(), static_cast<int>(w.size()), out.data(), n,
                        nullptr, nullptr);
    return out;
}

}  // namespace

Recorder::~Recorder() {
    close();
}

double Recorder::seconds(Clock::time_point at) const {
    return std::chrono::duration<double>(at - start_).count();
}

void Recorder::open(const AutoPlayConfig& cfg, Clock::time_point now) {
    const std::wstring dir = dll_dir();
    if (dir.empty()) {
        return;
    }
    const std::wstring rec_dir = dir + L"\\recordings";
    CreateDirectoryW(rec_dir.c_str(), nullptr);
    SYSTEMTIME st{};
    GetLocalTime(&st);
    wchar_t name[64];
    std::swprintf(name, 64, L"%04u%02u%02u-%02u%02u%02u", st.wYear, st.wMonth, st.wDay,
                  st.wHour, st.wMinute, st.wSecond);
    stem_ = rec_dir + L"\\" + name;
    std::FILE* f = _wfopen((stem_ + L".jsonl").c_str(), L"wb");
    if (f == nullptr) {
        dbg("recorder: cannot write %s", utf8(stem_).c_str());
        return;
    }
    std::setvbuf(f, nullptr, _IOFBF, 1 << 16);
    start_ = now;
    flushed_ = now;
    world_at_ = {};
    move_at_ = {};
    pois_.clear();
    areas_ = 0;
    walk_w_ = 0;
    walk_h_ = 0;
    tour_ = -1;
    path_ = utf8(stem_ + L".jsonl");
    {
        std::lock_guard<std::mutex> lock(g_mu);
        g_file = f;
        g_start = now;
    }
    file_ = f;

    std::string line = "{\"type\":\"start\",\"t\":0,\"when\":";
    char when[32];
    std::snprintf(when, sizeof(when), "%04u-%02u-%02u %02u:%02u:%02u", st.wYear, st.wMonth,
                  st.wDay, st.wHour, st.wMinute, st.wSecond);
    put(line, when);
    line += ",\"config\":{\"radius\":";
    put(line, cfg.radius);
    line += ",\"range\":";
    put(line, cfg.range);
    line += ",\"attack\":";
    put(line, cfg.attack_id);
    line += ",\"travel\":";
    put(line, cfg.travel_id);
    line += ",\"blink\":";
    put(line, cfg.blink_id);
    line += ",\"glide\":";
    put(line, cfg.glide_s);
    line += ",\"danger_space\":";
    put(line, cfg.danger_space);
    line += ",\"flee_health\":";
    put(line, cfg.flee_health);
    line += ",\"recover_health\":";
    put(line, cfg.recover_health);
    line += ",\"careful_health\":";
    put(line, cfg.careful_health);
    line += ",\"targets\":[";
    for (std::size_t i = 0; i < cfg.targets.size(); ++i) {
        line += i > 0 ? ",[" : "[";
        put(line, static_cast<int>(cfg.targets[i].policy));
        line += ',';
        put(line, cfg.targets[i].worth);
        line += ']';
    }
    line += "],\"pack_radius\":";
    put(line, cfg.pack_radius);
    line += ",\"loot\":";
    line += cfg.loot ? "true" : "false";
    line += ",\"loot_rules\":[";
    for (std::size_t i = 0; i < cfg.loot_rules.size(); ++i) {
        const auto& r = cfg.loot_rules[i];
        line += i > 0 ? ",[" : "[";
        put(line, r.name);
        line += ',';
        put(line, r.path);
        line += ',';
        put(line, r.min_rarity);
        line += ',';
        put(line, r.worth);
        line += ']';
    }
    line += "],\"activate\":{";
    bool first = true;
    for (std::size_t i = 0; i < cfg.activate.size(); ++i) {
        const auto kind = static_cast<MapPoiKind>(i);
        if (!activatable(kind)) {
            continue;
        }
        const auto& r = cfg.activate[i];
        line += first ? "" : ",";
        first = false;
        put(line, poi_name(kind));
        line += ":[";
        put(line, static_cast<int>(r.policy));
        line += ',';
        put(line, r.worth);
        line += ',';
        put(line, r.stay_s);
        line += ']';
    }
    line += "}}}";
    write_line(line);
    g_dbg_sink.store(&sink, std::memory_order_release);
    dbg("recorder: writing %s", path_.c_str());
}

void Recorder::close() {
    if (file_ == nullptr) {
        return;
    }
    g_dbg_sink.store(nullptr, std::memory_order_release);
    std::string line = "{\"type\":\"stop\",\"t\":";
    put(line, seconds(Clock::now()));
    line += '}';
    write_line(line);
    {
        std::lock_guard<std::mutex> lock(g_mu);
        g_file = nullptr;
    }
    std::fclose(file_);
    file_ = nullptr;
    path_.clear();
}

void Recorder::write_area(const WalkMap& walk, GridPoint pos) {
    ++areas_;
    pois_.clear();
    walk_w_ = walk.width;
    walk_h_ = walk.height;
    wchar_t suffix[32];
    std::swprintf(suffix, 32, L"-area%d", areas_);
    const std::wstring stem = stem_ + suffix;
    if (std::FILE* f = _wfopen((stem + L".walk").c_str(), L"wb")) {
        std::fwrite(walk.packed.data(), 1, walk.packed.size(), f);
        std::fclose(f);
    }
    std::string meta = "{\"width\":";
    put(meta, walk.width);
    meta += ",\"height\":";
    put(meta, walk.height);
    meta += ",\"bytes_per_row\":";
    put(meta, walk.bytes_per_row);
    meta += ",\"min_walk\":";
    put(meta, static_cast<int>(walk.min_walk));
    meta += ",\"start\":";
    put(meta, pos);
    meta += '}';
    if (std::FILE* f = _wfopen((stem + L".json").c_str(), L"wb")) {
        std::fwrite(meta.data(), 1, meta.size(), f);
        std::fclose(f);
    }
    std::string line = "{\"type\":\"area\",\"t\":";
    put(line, seconds(Clock::now()));
    line += ",\"n\":";
    put(line, areas_);
    line += ",\"stem\":";
    put(line, utf8(stem.substr(stem.find_last_of(L"\\/") + 1)));
    line += '}';
    write_line(line);
}

void Recorder::write_tour(const ExploreSnapshot& explore) {
    tour_ = explore.tour;
    std::string line = "{\"type\":\"tour\",\"t\":";
    put(line, seconds(Clock::now()));
    line += ",\"n\":";
    put(line, explore.tour);
    line += ",\"reason\":";
    put(line, explore.tour_reason);
    line += ",\"stops\":[";
    for (std::size_t i = 0; i < explore.stops.size(); ++i) {
        const auto& s = explore.stops[i];
        line += i > 0 ? ",[" : "[";
        put(line, s.at.x);
        line += ',';
        put(line, s.at.y);
        line += ',';
        put(line, stop_state_name(s.state));
        line += s.objective ? ",1]" : ",0]";
    }
    line += "]}";
    write_line(line);
}

void Recorder::write_tick(const FrameSnapshot& snap) {
    const auto& p = snap.pilot;
    const auto& d = p.decision;
    const auto& e = snap.explore;
    std::string line;
    line.reserve(2048);
    line += "{\"type\":\"tick\",\"t\":";
    put(line, seconds(Clock::now()));
    line += ",\"pos\":";
    put(line, snap.activity.pos);
    line += ",\"mode\":";
    put(line, pilot_mode_name(p.mode));
    line += ",\"note\":";
    put(line, p.note);
    line += ",\"lock\":";
    put(line, lock_name(d.lock));
    line += ",\"why\":";
    put(line, d.why);
    line += ",\"chosen\":";
    put(line, d.chosen);
    line += ",\"did\":[";
    put(line, did_name(p.did));
    if (p.did != Intent::Do::Wait) {
        line += ',';
        put(line, p.did_at.x);
        line += ',';
        put(line, p.did_at.y);
    }
    line += "],\"danger\":";
    put(line, p.danger);
    line += ",\"health\":";
    put(line, p.health);
    line += ",\"careful\":";
    line += p.careful ? "true" : "false";
    line += ",\"crowd\":";
    put(line, p.crowd);
    line += ",\"enclosed\":";
    put(line, p.enclosed);
    char action[16];
    std::snprintf(action, sizeof(action), "0x%04x", static_cast<unsigned>(p.action) & 0xFFFF);
    line += ",\"action\":";
    put(line, action);
    line += ",\"using\":";
    line += p.using_skill ? "true" : "false";
    // Monsters within the attack range, and the nearest one.
    int in_range = 0;
    float nearest = -1.0f;
    for (const auto& m : snap.activity.monsters) {
        const float d = dist(m.at, snap.activity.pos);
        in_range += d <= p.range ? 1 : 0;
        nearest = nearest < 0.0f ? d : (std::min)(nearest, d);
    }
    line += ",\"in_range\":";
    put(line, in_range);
    line += ",\"nearest\":";
    put(line, nearest);
    line += ",\"threat\":";
    put(line, p.threat);
    line += ",\"travel\":";
    line += p.travelling ? "true" : "false";
    line += ",\"route\":[";
    put(line, e.tour);
    line += ',';
    put(line, e.stop_current);
    line += ',';
    put(line, e.stop_total);
    line += ',';
    put(line, e.stuck);
    line += ',';
    put(line, e.note);
    line += "],\"tasks\":[";
    for (std::size_t i = 0; i < d.tasks.size(); ++i) {
        const Task& t = d.tasks[i];
        line += i > 0 ? ",[" : "[";
        put(line, task_kind_name(t.key.kind));
        line += ',';
        put(line, t.key.id);
        line += ',';
        put(line, t.label);
        line += ',';
        put(line, t.at.x);
        line += ',';
        put(line, t.at.y);
        line += ',';
        put(line, t.worth);
        line += ',';
        put(line, t.cost_s);
        line += ',';
        put(line, t.risk);
        line += ',';
        put(line, t.rate);
        line += ',';
        if (t.why_not != nullptr) {
            put(line, t.why_not);
        } else {
            line += "null";
        }
        line += ']';
    }
    line += "]}";
    write_line(line);
}

void Recorder::write_world(const ActivitySnapshot& activity) {
    std::string line;
    line.reserve(2048);
    line += "{\"type\":\"world\",\"t\":";
    put(line, seconds(Clock::now()));
    line += ",\"pos\":";
    put(line, activity.pos);
    line += ",\"monsters\":[";
    for (std::size_t i = 0; i < activity.monsters.size(); ++i) {
        const Monster& m = activity.monsters[i];
        line += i > 0 ? ",[" : "[";
        put(line, m.id);
        line += ',';
        put(line, m.at);
        line += ',';
        put(line, static_cast<int>(m.rarity));
        line += ',';
        put(line, m.life_max > 0 ? static_cast<double>(m.life) / m.life_max : 0.0);
        line += ']';
    }
    line += "],\"items\":[";
    for (std::size_t i = 0; i < activity.ground_items.size(); ++i) {
        const GroundItem& it = activity.ground_items[i];
        line += i > 0 ? ",[" : "[";
        put(line, it.id);
        line += ',';
        put(line, it.at);
        line += ',';
        put(line, static_cast<int>(it.rarity));
        line += ',';
        put(line, it.name);
        line += ',';
        put(line, it.path);
        line += ']';
    }
    line += "],\"pois\":[";
    bool first = true;
    for (const MapPoi& poi : activity.pois) {
        const auto [it, fresh] = pois_.try_emplace(poi.id, poi.state());
        if (!fresh && it->second == poi.state()) {
            continue;
        }
        it->second = poi.state();
        line += first ? "[" : ",[";
        first = false;
        put(line, poi.id);
        line += ',';
        put(line, poi_name(poi.kind));
        line += ',';
        put(line, poi.at);
        line += ',';
        put(line, static_cast<int>(poi.state()));
        line += ']';
    }
    line += "]}";
    write_line(line);
}

void Recorder::write_input(const InputEvent& e) {
    using Kind = InputEvent::Kind;
    const char* kind = "?";
    switch (e.kind) {
        case Kind::Key:
            kind = "key";
            break;
        case Kind::KeyUp:
            kind = "keyup";
            break;
        case Kind::Down:
            kind = "down";
            break;
        case Kind::Up:
            kind = "up";
            break;
        case Kind::Move:
            kind = "move";
            break;
        case Kind::Wheel:
            kind = "wheel";
            break;
    }
    std::string line = "{\"type\":\"input\",\"t\":";
    put(line, seconds(e.at));
    line += ",\"ev\":";
    put(line, kind);
    if (e.kind != Kind::Move) {
        line += ",\"code\":";
        put(line, e.code);
    }
    if (e.kind != Kind::Key && e.kind != Kind::KeyUp) {
        line += ",\"at\":";
        put(line, GridPoint{e.x, e.y});
    }
    if (e.ui) {
        line += ",\"ui\":true";
    }
    line += '}';
    write_line(line);
}

void Recorder::tick(const AutoPlayConfig& cfg, FrameSnapshot& snap, Clock::time_point now,
                    const std::vector<InputEvent>& inputs) {
    if (!cfg.record) {
        close();
        return;
    }
    if (file_ == nullptr) {
        open(cfg, now);
        if (file_ == nullptr) {
            return;
        }
    }
    for (const InputEvent& e : inputs) {
        if (e.at < start_) {
            continue;
        }
        if (e.kind == InputEvent::Kind::Move) {
            if (e.at - move_at_ < kMoveEvery) {
                continue;
            }
            move_at_ = e.at;
        }
        write_input(e);
    }
    const auto& walk = snap.activity.walk;
    if (walk && (walk->width != walk_w_ || walk->height != walk_h_)) {
        write_area(*walk, snap.activity.pos);
    }
    if (snap.explore.tour != tour_ && !snap.explore.stops.empty()) {
        write_tour(snap.explore);
    }
    if (!snap.paused) {
        write_tick(snap);
        if (snap.activity.valid && now - world_at_ >= kWorldEvery) {
            world_at_ = now;
            write_world(snap.activity);
        }
    }
    if (now - flushed_ >= kFlushEvery) {
        flushed_ = now;
        std::lock_guard<std::mutex> lock(g_mu);
        std::fflush(file_);
    }
    snap.recording = path_;
}

}  // namespace poe::sim
