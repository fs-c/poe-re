#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

namespace poe {

// In-process record of the first unexpected fault. Writes a text log and a
// minidump next to this DLL. Does not attach a debugger.
//
// Two ways in. The vectored handler sees every fault first, before anything
// catches it: it records one that involves this DLL (raised in its code, or
// with its code on the stack), unless the thread is in a probe. The
// unhandled-exception filter records any fault nothing caught, then passes it
// on to the filter that was there before.
//
// So every place that catches its own faults (a __try around game reads, game
// calls, the Sim's tick, the draw) is a probe, and so is every call a hook
// passes on to the game (the game's own faults, and its drivers', are not
// ours): what is caught there is logged where it is caught, and does not use
// up the one record.
void crash_install(HMODULE module);
void crash_uninstall();

// The unhandled-exception filter goes in and out with the overlay (start,
// uninstall), not with the DLL: a reload's new DLL is loaded while the old one
// still runs, and puts its filter in only once the old one has taken its own
// out, so the chain never runs through a DLL that is gone. False when another
// filter went in after ours: that one is left in place (logged), with ours in
// its chain.
void crash_filter_install();
bool crash_filter_uninstall();

// Nested, per thread. Faults raised while entered are expected (reads, scans,
// guarded calls: caught where they are raised) and are not recorded.
void crash_probe_enter() noexcept;
void crash_probe_leave() noexcept;

}  // namespace poe
