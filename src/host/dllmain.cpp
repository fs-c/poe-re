#include "build_id.hpp"
#include "game/log.hpp"
#include "host/crash.hpp"
#include "host/overlay.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdio>

namespace {

HANDLE g_ipc = nullptr;
poe::overlay::IpcSlot* g_slot = nullptr;

DWORD WINAPI boot(LPVOID) {
    Sleep(50);
    for (int i = 0; i < 50; ++i) {
        if (poe::overlay::install_overlay()) {
            return 0;
        }
        Sleep(200);
    }
    poe::dbg("overlay install gave up");
    poe::overlay::report(poe::overlay::Status::Failed, "overlay install gave up");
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

extern "C" __declspec(dllexport) DWORD WINAPI poe_inproc_unload(LPVOID) {
    poe::overlay::uninstall_overlay();
    return 0;
}

BOOL WINAPI DllMain(HINSTANCE instance, DWORD reason, LPVOID) {
    if (reason == DLL_PROCESS_ATTACH) {
        DisableThreadLibraryCalls(instance);
        poe::crash_install(instance);
        g_ipc = CreateFileMappingW(
            INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
            sizeof(poe::overlay::IpcSlot), poe::overlay::kIpcName);
        if (g_ipc != nullptr) {
            g_slot = static_cast<poe::overlay::IpcSlot*>(MapViewOfFile(
                g_ipc, FILE_MAP_WRITE, 0, 0, sizeof(poe::overlay::IpcSlot)));
            if (g_slot != nullptr) {
                g_slot->module = instance;
                g_slot->unload = &poe_inproc_unload;
                copy_text(g_slot->build, sizeof(g_slot->build), poe::kBuildId);
                char path[MAX_PATH]{};
                const DWORD n = GetModuleFileNameA(instance, path, MAX_PATH);
                const char* name = path;
                for (DWORD i = 0; i < n; ++i) {
                    if (path[i] == '\\' || path[i] == '/') {
                        name = path + i + 1;
                    }
                }
                copy_text(g_slot->file, sizeof(g_slot->file), name);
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
