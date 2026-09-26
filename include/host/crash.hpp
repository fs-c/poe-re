#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace poe {

// In-process record of the first unexpected fault. Writes a text log and a
// minidump next to this DLL. Does not attach a debugger.
void crash_install(HMODULE module);
void crash_uninstall();

// Nested. Faults raised while entered are expected probes (reads, scans)
// and are not recorded.
void crash_probe_enter() noexcept;
void crash_probe_leave() noexcept;

}  // namespace poe
