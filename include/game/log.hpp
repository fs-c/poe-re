#pragma once

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdio>

namespace poe {

// DebugView Include filter: *[poe-re]*
inline constexpr char kDbgTag[] = "[poe-re]";

// Also handed every line (without the tag) while set: the auto-play Recorder.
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
    OutputDebugStringA(buf);
    buf[end] = '\0';
    if (const auto sink = g_dbg_sink.load(std::memory_order_acquire)) {
        sink(buf + n);
    }
}

}  // namespace poe
