#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdarg>
#include <cstdio>

namespace poe {

// DebugView Include filter: *[poe-re]*
inline constexpr char kDbgTag[] = "[poe-re]";

inline void dbg(const char* fmt, ...) {
    char buf[512];
    int n = std::snprintf(buf, sizeof(buf), "%s ", kDbgTag);
    if (n < 0) {
        return;
    }
    va_list args;
    va_start(args, fmt);
    const int m = std::vsnprintf(
        buf + n, sizeof(buf) - static_cast<std::size_t>(n), fmt, args);
    va_end(args);
    if (m < 0) {
        return;
    }
    OutputDebugStringA(buf);
    OutputDebugStringA("\n");
}

// First hit, then every `every` after. `count` is a static at the call site.
inline void dbg_legacy(const char* tag, unsigned& count, unsigned every = 32) {
    const unsigned n = ++count;
    if (n == 1 || (every != 0 && n % every == 0)) {
        dbg("legacy %s n=%u", tag, n);
    }
}

}  // namespace poe
