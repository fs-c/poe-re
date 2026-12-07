#include "parts.hpp"

#include "base/event_log.hpp"
#include "game/offsets.hpp"
#include "host/overlay.hpp"

#include <atomic>
#include <format>
#include <string>
#include <thread>
#include <vector>

namespace poe::overlay {
namespace {

using AreaTickFn = void (*)(void* area, float dt);
AreaTickFn orig_area_tick = nullptr;

std::atomic<bool> g_area_tick_hooked{false};
std::atomic<bool> g_in_sim_tick{false};
std::atomic<bool> g_ticked{false};
std::atomic<bool> g_scan_run{false};
std::thread g_scan_thread;

// Out of tick_seh: its __try frame cannot hold the std::function.
void tick_sim() {
    g_sim.tick(request_pause);
}

// What an exception filter keeps of the exception, for the log.
struct SehInfo {
    DWORD code = 0;
    const void* at = nullptr;  // the faulting instruction
    ULONG_PTR access = 0;      // access violation: 0 read, 1 write, 8 execute
    ULONG_PTR data = 0;        // access violation: the address accessed
    DWORD64 callers[6]{};      // return addresses, innermost first
};

// The return addresses above the faulting frame, unwound from its context.
void unwind_callers(CONTEXT ctx, DWORD64 (&out)[6]) {
    for (auto& ret : out) {
        DWORD64 image = 0;
        auto* const fn = RtlLookupFunctionEntry(ctx.Rip, &image, nullptr);
        if (fn == nullptr) {
            // A leaf function: the return address is on top of the stack.
            ctx.Rip = *reinterpret_cast<const DWORD64*>(ctx.Rsp);
            ctx.Rsp += 8;
        } else {
            void* handler_data = nullptr;
            DWORD64 frame = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, ctx.Rip, fn, &ctx, &handler_data,
                             &frame, nullptr);
        }
        if (ctx.Rip == 0) {
            return;
        }
        ret = ctx.Rip;
    }
}

int seh_keep(const EXCEPTION_POINTERS* ep, SehInfo& out) {
    const EXCEPTION_RECORD& r = *ep->ExceptionRecord;
    out.code = r.ExceptionCode;
    out.at = r.ExceptionAddress;
    if (r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r.NumberParameters >= 2) {
        out.access = r.ExceptionInformation[0];
        out.data = r.ExceptionInformation[1];
    }
    __try {
        unwind_callers(*ep->ContextRecord, out.callers);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

// "<what> raised <code> at <module>+<rva> (<access> <address>) from <callers>",
// returned; a "host" event too.
std::string log_seh(const char* what, const SehInfo& seh) {
    std::string from;
    std::vector<std::string> callers;
    for (const DWORD64 ret : seh.callers) {
        if (ret != 0) {
            callers.push_back(code_name(reinterpret_cast<const void*>(ret)));
            from += " " + callers.back();
        }
    }
    const char* access = seh.access == 1 ? "write" : seh.access == 8 ? "execute" : "read";
    auto e = host_event("raised", false);
    e.add("call", what).hex("code", static_cast<std::uint32_t>(seh.code));
    e.add("at", code_name(seh.at)).add("access", access).hex("address", seh.data);
    e.add("callers", callers);
    events().write(std::move(e));
    return std::format("{} raised seh={:08X} at {} ({} 0x{:x}) from{}", what, seh.code,
                       code_name(seh.at), access, static_cast<unsigned long long>(seh.data),
                       from);
}

// True when the tick raised.
bool tick_seh(SehInfo& seh) {
    __try {
        tick_sim();
        return false;
    } __except (seh_keep(GetExceptionInformation(), seh)) {
        return true;
    }
}

// The Sim's tick, a probe: a fault in it is counted and logged (report_fault),
// not recorded as a crash.
void run_tick() {
    SehInfo seh;
    crash_probe_enter();
    const bool raised = tick_seh(seh);
    crash_probe_leave();
    if (raised) {
        report_fault(log_seh("sim tick", seh).c_str());
    } else if (!g_ticked.exchange(true)) {
        report(Status::Ticking);
    }
}

void hk_area_tick(void* area, float dt) {
    HookScope in_hook;
    {
        GameCallScope game;
        orig_area_tick(area, dt);
    }
    if (g_unloading.load() || g_in_sim_tick.exchange(true)) {
        return;
    }
    run_tick();
    g_in_sim_tick.store(false);
}

void scan_loop() {
    events().write(host_event("scanner_start"));
    while (g_scan_run.load() && !g_unloading.load()) {
        if (!g_sim.ready()) {
            g_sim.scan();
        } else if (hook_area_tick(g_game)) {
            break;
        }
        Sleep(g_sim.ready() ? 50 : 1000);
    }
    events().write(host_event("scanner_exit"));
}

}  // namespace

bool hook_area_tick(const poe::Game& game) {
    if (g_area_tick_hooked.load()) {
        return true;
    }
    const auto hit = game.find_unique_code(poe::off::kAreaTickAob, "Area_Tick");
    if (!hit) {
        return false;
    }
    auto* const target = reinterpret_cast<void*>(*hit);
    if (!hook_fn(target, reinterpret_cast<void*>(&hk_area_tick),
                 reinterpret_cast<void**>(&orig_area_tick), "Area_Tick")) {
        // Found, but MinHook would not have it: no use scanning again.
        report(Status::Failed, "the Area_Tick hook could not be created");
        return true;
    }
    g_area_tick_hooked.store(true);
    if (!hooks_started()) {
        return true;  // created with the rest
    }
    if (!hook_enable(target, "Area_Tick")) {
        // Created, so not to be found again: the Sim would never tick.
        report(Status::Failed, "the Area_Tick hook could not be enabled");
        return true;
    }
    report(Status::Hooked);
    auto e = host_event("area_tick_hooked");
    e.add("target", code_name(target));
    events().write(std::move(e));
    return true;
}

bool area_tick_hooked() {
    return g_area_tick_hooked.load();
}

void scan_start() {
    g_scan_run.store(true);
    g_scan_thread = std::thread(scan_loop);
}

void scan_stop() {
    g_scan_run.store(false);
    if (g_scan_thread.joinable()) {
        g_scan_thread.join();
    }
    g_area_tick_hooked.store(false);
}

void scan_abandon() {
    if (g_scan_thread.joinable()) {
        g_scan_thread.detach();
    }
}

}  // namespace poe::overlay
