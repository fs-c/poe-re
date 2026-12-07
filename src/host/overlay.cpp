#include "host/overlay.hpp"

#include "parts.hpp"

#include "base/event_log.hpp"
#include "base/log.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <format>
#include <string>
#include <utility>
#include <vector>

namespace poe::overlay {

poe::Game g_game;
poe::EventLog g_events;
poe::sim::Sim g_sim{g_game, g_events};
poe::ui::View g_view;
std::atomic<bool> g_unloading{false};
std::atomic<int> g_in_hooks{0};
std::atomic<HWND> g_hwnd{nullptr};

namespace {

// How long uninstall waits for the threads in our hooks to leave them, and
// then for the last instructions after the count (the hook's return).
constexpr DWORD kDrainMs = 5000;
constexpr DWORD kDrainGraceMs = 20;

// How long prepare_overlay took, and its debug lines (for the event log).
float g_prepare_ms = 0.0f;
std::vector<std::string> g_prepare_lines;

void buffer_prepare_line(const char* line) {
    if (g_prepare_lines.size() < 1000) {
        g_prepare_lines.emplace_back(line);
    }
}

bool g_prepared = false;
bool g_started = false;

HMODULE module_from_addr(const void* p) {
    HMODULE mod = nullptr;
    if (p == nullptr) {
        return nullptr;
    }
    GetModuleHandleExA(
        GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
        static_cast<LPCSTR>(p), &mod);
    return mod;
}

// True once no thread is in one of our hooks (the hooks out of the way, so
// none comes in).
bool drain_hooks() {
    const auto from = GetTickCount64();
    while (g_in_hooks.load(std::memory_order_acquire) != 0) {
        if (GetTickCount64() - from >= kDrainMs) {
            return false;
        }
        Sleep(1);
    }
    Sleep(kDrainGraceMs);
    return true;
}

// start_overlay failing: what it set up taken out again, and the overlay
// failed. A step that faults is taken care of by DllMain's guard.
bool start_failed(const char* why) {
    dbg("start failed: %s", why);
    uninstall_overlay();
    report(Status::Failed, why);
    return false;
}

}  // namespace

const char* file_base(const char* path) {
    const char* base = path;
    for (const char* s = path; *s != '\0'; ++s) {
        if (*s == '\\' || *s == '/') {
            base = s + 1;
        }
    }
    return base;
}

std::string code_name(const void* p) {
    const HMODULE mod = module_from_addr(p);
    if (mod == nullptr) {
        return std::format("{}", p);
    }
    char path[MAX_PATH]{};
    GetModuleFileNameA(mod, path, MAX_PATH);
    return std::format("{}+0x{:x}", file_base(path),
                       reinterpret_cast<std::uintptr_t>(p) - reinterpret_cast<std::uintptr_t>(mod));
}

void dbg_mod(const char* tag, const void* p) {
    if (p == nullptr) {
        dbg("%s nullptr", tag);
        return;
    }
    HMODULE mod = module_from_addr(p);
    if (mod == nullptr) {
        dbg("%s %p <unknown>", tag, p);
        return;
    }
    char path[MAX_PATH]{};
    GetModuleFileNameA(mod, path, MAX_PATH);
    dbg("%s %p %s", tag, p, file_base(path));
}

bool prepare_overlay() {
    // Its debug lines wait for the event log, which opens at start.
    struct Buffered {
        Buffered() { g_dbg_sink.store(&buffer_prepare_line, std::memory_order_release); }
        ~Buffered() { g_dbg_sink.store(nullptr, std::memory_order_release); }
    } buffered;
    const auto from = std::chrono::steady_clock::now();
    if (!g_game.init()) {
        dbg("game image unreadable");
        return false;
    }
    present_prepare();
    hooks_clear_planned();
    if (!hook_present_dummies()) {
        return false;
    }
    g_sim.scan();
    if (g_sim.ready()) {
        hook_area_tick(g_game);
    }
    g_prepare_ms =
        std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - from).count();
    g_prepared = true;
    report(Status::Prepared);
    return true;
}

bool start_overlay() {
    if (g_started) {
        report(Status::Failed, "started twice");
        return false;
    }
    if (!g_prepared) {
        report(Status::Failed, "started before it was prepared");
        return false;
    }
    g_started = true;
    const auto from = std::chrono::steady_clock::now();
    const auto dir = poe::default_event_dir();
    if (dir.empty() || !g_events.start(dir, poe::LogProcess::current())) {
        return start_failed("the event log could not be started (beside the DLL, events/)");
    }
    for (const auto& line : std::exchange(g_prepare_lines, {})) {
        dbg("prepare: %s", line.c_str());
    }
    const auto log_ms =
        std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - from).count();
    dbg("start pid=%lu vulkan=%d d3d12=%d steamov=%d", GetCurrentProcessId(),
        GetModuleHandleW(L"vulkan-1.dll") != nullptr, GetModuleHandleW(L"d3d12.dll") != nullptr,
        GetModuleHandleW(L"GameOverlayRenderer64.dll") != nullptr);
    // The older overlay has taken its filter out by now (it released).
    crash_filter_install();
    g_unloading.store(false);
    const char* why = nullptr;
    if (!hooks_start(&why)) {
        return start_failed(why);
    }
    dbg("hooks enabled (prepared in %.0f ms; started in %.0f ms, the event log %.0f ms)",
        g_prepare_ms,
        std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - from).count(),
        log_ms);
    if (area_tick_hooked()) {
        report(Status::Hooked);
        return true;
    }
    report(Status::Scanning);
    scan_start();
    return true;
}

bool uninstall_overlay() {
    if (!g_prepared && !g_started) {
        return true;
    }
    dbg("uninstall");
    g_unloading.store(true);
    scan_stop();
    // No thread comes into a hook from here on: the game calls its own
    // functions again, and the window its own procedure.
    hooks_disable();
    const bool window_ours = input_unsubclass();
    if (!drain_hooks()) {
        const char* why =
            "unload: a game thread stayed in one of the overlay's hooks: the DLL stays loaded";
        dbg("%s (%d in)", why, g_in_hooks.load());
        report(Status::Failed, why);
        return false;
    }
    hooks_release();
    // No tick or window message reaches the log any more.
    g_events.stop();
    present_shutdown();
    const bool filter_ours = crash_filter_uninstall();
    g_prepared = false;
    g_started = false;
    if (!window_ours) {
        report(Status::Failed,
               "unload: the game window's procedure is no longer ours: the DLL stays loaded");
        return false;
    }
    if (!filter_ours) {
        // Ours runs only as the game goes down with an unhandled fault.
        dbg("unload: another unhandled-exception filter calls ours, which goes with the DLL");
    }
    dbg("uninstalled");
    return true;
}

void process_exiting() {
    scan_abandon();
}

}  // namespace poe::overlay
