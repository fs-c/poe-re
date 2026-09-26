#include "host/crash.hpp"
#include "host/log.hpp"
#include "host/overlay.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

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
    poe::overlay::dbg("overlay install gave up");
    return 1;
}

}  // namespace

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
