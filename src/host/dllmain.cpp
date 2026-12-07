#include "build_id.hpp"
#include "base/log.hpp"
#include "host/crash.hpp"
#include "host/overlay.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <atomic>
#include <cstdio>
#include <string>

namespace {

HANDLE g_ipc = nullptr;
poe::overlay::IpcSlot* g_slot = nullptr;

// The thread that prepares the overlay, and the unload asking it to stop.
HANDLE g_boot = nullptr;
std::atomic<bool> g_boot_stop{false};
constexpr DWORD kPrepareRetryMs = 200;
// How long unload waits for a prepare in progress to end.
constexpr DWORD kBootWaitMs = poe::overlay::kPrepareMs + poe::overlay::kPrepareSlackMs;

int guarded_seh(bool (*step)(), DWORD* code) {
    __try {
        return step() ? 1 : 0;
    } __except (*code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
}

// A fault in preparing or starting fails the overlay rather than the game:
// 0 for false, 1 for true, -1 for a fault (its code in `code`). A probe
// (host/crash.hpp): the fault is reported here, not recorded as a crash.
int guarded(bool (*step)(), DWORD* code) {
    poe::crash_probe_enter();
    const int r = guarded_seh(step, code);
    poe::crash_probe_leave();
    return r;
}

bool failed_on_fault(int result, DWORD code, const char* step) {
    if (result >= 0) {
        return false;
    }
    char note[96];
    std::snprintf(note, sizeof(note), "%s raised 0x%08lX", step, code);
    poe::dbg("%s", note);
    poe::overlay::report(poe::overlay::Status::Failed, note);
    return true;
}

DWORD WINAPI boot(LPVOID) {
    const ULONGLONG until = GetTickCount64() + poe::overlay::kPrepareMs;
    while (GetTickCount64() < until) {
        if (g_boot_stop.load()) {
            poe::dbg("overlay prepare stopped (unload)");
            return 1;
        }
        DWORD code = 0;
        const int r = guarded(&poe::overlay::prepare_overlay, &code);
        if (failed_on_fault(r, code, "prepare")) {
            return 1;
        }
        if (r == 1) {
            return 0;
        }
        Sleep(kPrepareRetryMs);
    }
    poe::dbg("overlay prepare gave up");
    poe::overlay::report(poe::overlay::Status::Failed, "overlay prepare gave up");
    return 1;
}

void copy_text(char* to, std::size_t size, const char* text) {
    std::snprintf(to, size, "%s", text);
}

}  // namespace

namespace poe::overlay {

void report(Status status, const char* note) {
    if (g_slot == nullptr) {
        return;
    }
    if (status != Status::Failed &&
        InterlockedCompareExchange(&g_slot->status, 0, 0) == static_cast<LONG>(Status::Failed)) {
        return;
    }
    if (note != nullptr) {
        copy_text(g_slot->note, sizeof(g_slot->note), note);
    }
    MemoryBarrier();
    InterlockedExchange(&g_slot->status, static_cast<LONG>(status));
}

void report_fault(const char* note) {
    if (g_slot == nullptr) {
        return;
    }
    copy_text(g_slot->note, sizeof(g_slot->note), note);
    MemoryBarrier();
    InterlockedIncrement(&g_slot->faults);
}

}  // namespace poe::overlay

extern "C" __declspec(dllexport) DWORD WINAPI poe_inproc_start(LPVOID) {
    DWORD code = 0;
    const int r = guarded(&poe::overlay::start_overlay, &code);
    if (failed_on_fault(r, code, "start")) {
        // Whatever it had set up comes out with the unload.
        return 1;
    }
    return r == 1 ? 0 : 1;
}

// 0 once the DLL may be freed; 1 (reported Failed) when it must stay.
extern "C" __declspec(dllexport) DWORD WINAPI poe_inproc_unload(LPVOID) {
    g_boot_stop.store(true);
    if (g_boot != nullptr) {
        if (WaitForSingleObject(g_boot, kBootWaitMs) != WAIT_OBJECT_0) {
            poe::dbg("unload: the overlay is still preparing");
            poe::overlay::report(poe::overlay::Status::Failed,
                                 "unload: the overlay is still preparing: the DLL stays loaded");
            return 1;
        }
        CloseHandle(g_boot);
        g_boot = nullptr;
    }
    return poe::overlay::uninstall_overlay() ? 0 : 1;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID reserved) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        poe::crash_install(instance);
        wchar_t path[MAX_PATH]{};
        const DWORD n = GetModuleFileNameW(instance, path, MAX_PATH);
        const wchar_t* file = path;
        for (DWORD i = 0; i < n; ++i) {
            if (path[i] == L'\\' || path[i] == L'/') {
                file = path + i + 1;
            }
        }
        const std::wstring name = std::wstring(poe::overlay::kIpcPrefix) + file;
        g_ipc = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                   sizeof(poe::overlay::IpcSlot), name.c_str());
        if (g_ipc != nullptr) {
            g_slot = static_cast<poe::overlay::IpcSlot*>(
                MapViewOfFile(g_ipc, FILE_MAP_WRITE, 0, 0, sizeof(poe::overlay::IpcSlot)));
            if (g_slot != nullptr) {
                g_slot->module = instance;
                g_slot->unload = &poe_inproc_unload;
                g_slot->start = &poe_inproc_start;
                copy_text(g_slot->build, sizeof(g_slot->build), poe::kBuildId);
                WideCharToMultiByte(CP_UTF8, 0, file, -1, g_slot->file, sizeof(g_slot->file),
                                    nullptr, nullptr);
                g_slot->status = static_cast<LONG>(poe::overlay::Status::Installing);
            }
        }
        g_boot = CreateThread(nullptr, 0, &boot, nullptr, 0, nullptr);
        if (g_boot == nullptr) {
            poe::overlay::report(poe::overlay::Status::Failed, "the prepare thread did not start");
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        if (reserved != nullptr) {
            // The process is going down, its other threads gone: nothing is
            // waited for, and nothing needs taking out.
            poe::overlay::process_exiting();
            return TRUE;
        }
        // FreeLibrary: the loader has unloaded the overlay already
        // (poe_inproc_unload returned 0), so this finds nothing to do.
        poe::overlay::uninstall_overlay();
        if (g_boot != nullptr) {
            CloseHandle(g_boot);
            g_boot = nullptr;
        }
        if (g_slot != nullptr) {
            UnmapViewOfFile(g_slot);
            g_slot = nullptr;
        }
        if (g_ipc != nullptr) {
            CloseHandle(g_ipc);
            g_ipc = nullptr;
        }
        poe::crash_uninstall();
    }
    return TRUE;
}
