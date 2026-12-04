#pragma once

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#endif

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>

namespace poe {

// The debug log: to a listening debugger or DebugView (Include filter:
// *[poe-re]*) on Windows, and to the sink. Built natively (sim-test, see
// README) there is no debugger output: only the sink gets the lines.
inline constexpr char kDbgTag[] = "[poe-re]";

// Also handed every line (without the tag) while set: the event log.
// Any thread.
inline std::atomic<void (*)(const char* line)> g_dbg_sink{nullptr};

inline void dbg(const char* fmt, ...) {
    char buf[512];
    int n = std::snprintf(buf, sizeof(buf), "%s ", kDbgTag);
    if (n < 0) {
        return;
    }
    va_list args;
    va_start(args, fmt);
    // Room kept for the newline.
    const int m = std::vsnprintf(
        buf + n, sizeof(buf) - 1 - static_cast<std::size_t>(n), fmt, args);
    va_end(args);
    if (m < 0) {
        return;
    }
    // One call per line: each is a round trip to a listening debugger or
    // DebugView.
    const auto end = (std::min)(static_cast<std::size_t>(n + m), sizeof(buf) - 2);
    buf[end] = '\n';
    buf[end + 1] = '\0';
#ifdef _WIN32
    OutputDebugStringA(buf);
#endif
    buf[end] = '\0';
    if (const auto sink = g_dbg_sink.load(std::memory_order_acquire)) {
        sink(buf + n);
    }
}

}  // namespace poe
