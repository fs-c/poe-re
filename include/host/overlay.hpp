#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace poe::overlay {

inline constexpr wchar_t kIpcName[] = L"Local\\poe-inproc-slot";

// How far the overlay has come, for `poe-load --status`.
enum class Status : LONG {
    None = 0,
    Installing,  // hooking Present
    Scanning,    // AOB scans, until the Sim has all it needs
    Hooked,      // Area_Tick hooked: waiting for an area to tick
    Ticking,     // a Sim tick ran through
    Failed,      // the install gave up (see note)
};

[[nodiscard]] inline const char* status_name(Status s) {
    switch (s) {
        case Status::None:
            return "none";
        case Status::Installing:
            return "installing";
        case Status::Scanning:
            return "scanning";
        case Status::Hooked:
            return "hooked";
        case Status::Ticking:
            return "ticking";
        case Status::Failed:
            return "failed";
    }
    return "?";
}

// Shared with poe-load: written by the DLL, read by the loader.
struct IpcSlot {
    HMODULE module = nullptr;
    LPTHREAD_START_ROUTINE unload = nullptr;
    volatile LONG status = 0;  // Status
    volatile LONG faults = 0;  // Sim ticks that raised
    char build[96]{};          // kBuildId
    char file[MAX_PATH]{};     // the DLL's file name
    char note[256]{};          // the last fault or failure
};

bool install_overlay();
void uninstall_overlay();

// Into the IpcSlot. `note` (may be null) replaces the note.
void report(Status status, const char* note = nullptr);
// A Sim tick raised: counted, and `note` kept.
void report_fault(const char* note);

}  // namespace poe::overlay
