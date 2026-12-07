#include "host/overlay.hpp"

#include "parts.hpp"

#include "base/event_log.hpp"

#include <chrono>
#include <cstdint>
#include <cstdio>
#include <format>
#include <optional>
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

// How long prepare_overlay took, and its events: the last overlay writes the
// session until this one starts.
float g_prepare_ms = 0.0f;
poe::HeldEvents g_prepare_events;
// events() is the event log from start to uninstall.
std::optional<poe::EventScope> g_event_scope;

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
    auto e = host_event("start", false);
    e.add("why", why);
    events().write(std::move(e));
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

poe::Event host_event(const char* what, bool ok) {
    auto e = events().event("host");
    e.add("what", what).add("ok", ok);
    return e;
}

bool prepare_overlay() {
    // Its events wait for the event log, which opens at start.
    const poe::EventScope held(g_prepare_events);
    const auto from = std::chrono::steady_clock::now();
    if (!g_game.init()) {
        auto e = host_event("prepare", false);
        e.add("why", "game image unreadable");
        events().write(std::move(e));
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
    g_event_scope.emplace(g_events);
    g_prepare_events.release(g_events);
    const auto log_ms =
        std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - from).count();
    {
        auto e = host_event("start");
        e.add("pid", static_cast<std::uint32_t>(GetCurrentProcessId()));
        e.add("vulkan", GetModuleHandleW(L"vulkan-1.dll") != nullptr);
        e.add("d3d12", GetModuleHandleW(L"d3d12.dll") != nullptr);
        e.add("steam_overlay", GetModuleHandleW(L"GameOverlayRenderer64.dll") != nullptr);
        events().write(std::move(e));
    }
    // The older overlay has taken its filter out by now (it released).
    crash_filter_install();
    g_unloading.store(false);
    const char* why = nullptr;
    if (!hooks_start(&why)) {
        return start_failed(why);
    }
    auto e = host_event("hooks_enabled");
    e.add("prepare_ms", g_prepare_ms).add("log_ms", log_ms);
    e.add("start_ms", std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() -
                                                               from)
                          .count());
    events().write(std::move(e));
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
    events().write(host_event("uninstall"));
    g_unloading.store(true);
    scan_stop();
    // No thread comes into a hook from here on: the game calls its own
    // functions again, and the window its own procedure.
    hooks_disable();
    const bool window_ours = input_unsubclass();
    if (!drain_hooks()) {
        const char* why =
            "unload: a game thread stayed in one of the overlay's hooks: the DLL stays loaded";
        auto e = host_event("uninstall", false);
        e.add("why", why).add("in_hooks", g_in_hooks.load());
        events().write(std::move(e));
        report(Status::Failed, why);
        return false;
    }
    hooks_release();
    // No tick or window message reaches the log any more.
    g_event_scope.reset();
    g_events.stop();
    present_shutdown();
    crash_filter_uninstall();
    g_prepared = false;
    g_started = false;
    if (!window_ours) {
        report(Status::Failed,
               "unload: the game window's procedure is no longer ours: the DLL stays loaded");
        return false;
    }
    return true;
}

void process_exiting() {
    scan_abandon();
}

}  // namespace poe::overlay
