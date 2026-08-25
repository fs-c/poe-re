#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace poe::overlay {

inline constexpr wchar_t kIpcName[] = L"Local\\poe-inproc-slot";

struct IpcSlot {
    HMODULE module = nullptr;
    LPTHREAD_START_ROUTINE unload = nullptr;
};

bool install_overlay();
void uninstall_overlay();

}  // namespace poe::overlay
