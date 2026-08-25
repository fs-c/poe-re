#pragma once

#if defined(NDEBUG)

namespace poe::overlay {

template <class... Ts>
constexpr void dbg(const Ts&...) noexcept {}

}  // namespace poe::overlay

#else

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <cstdarg>
#include <cstdio>

namespace poe::overlay {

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

}  // namespace poe::overlay

#endif
