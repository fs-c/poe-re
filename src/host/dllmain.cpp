#include "build_id.hpp"
#include "game/log.hpp"
#include "host/crash.hpp"
#include "host/overlay.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>
#include <string>

namespace {

HANDLE g_ipc = nullptr;
poe::overlay::IpcSlot* g_slot = nullptr;

// A fault in preparing or starting fails the overlay rather than the game:
// 0 for false, 1 for true, -1 for a fault (its code in `code`).
int guarded(bool (*step)(), DWORD* code) {
    __try {
        return step() ? 1 : 0;
    } __except (*code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return -1;
    }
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
    for (int i = 0; i < 50; ++i) {
        DWORD code = 0;
        const int r = guarded(&poe::overlay::prepare_overlay, &code);
        if (failed_on_fault(r, code, "prepare")) {
            return 1;
        }
        if (r == 1) {
            return 0;
        }
        Sleep(200);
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
    failed_on_fault(r, code, "start");
    return r == 1 ? 0 : 1;
}

extern "C" __declspec(dllexport) DWORD WINAPI poe_inproc_unload(LPVOID) {
    poe::overlay::uninstall_overlay();
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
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
            g_slot = static_cast<poe::overlay::IpcSlot*>(MapViewOfFile(
                g_ipc, FILE_MAP_WRITE, 0, 0, sizeof(poe::overlay::IpcSlot)));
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
        HANDLE thread = CreateThread(nullptr, 0, &boot, nullptr, 0, nullptr);
        if (thread != nullptr) {
            CloseHandle(thread);
        }
    } else if (reason == DLL_PROCESS_DETACH) {
        poe::overlay::uninstall_overlay();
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
