#include "base/event_log.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <string>

// What the event log needs of the process it is loaded into: only in the
// overlay, not in what is built natively (sim-test).

namespace poe {

LogProcess LogProcess::current() {
    LogProcess p;
    p.pid = GetCurrentProcessId();
    FILETIME created{};
    FILETIME unused[3]{};
    if (GetProcessTimes(GetCurrentProcess(), &created, &unused[0], &unused[1], &unused[2])) {
        const auto ticks = (static_cast<std::int64_t>(created.dwHighDateTime) << 32) |
                           created.dwLowDateTime;
        p.created_ms = (ticks - 116444736000000000LL) / 10000;  // 100 ns since 1601
    }
    return p;
}

std::filesystem::path default_event_dir() {
    HMODULE mod = nullptr;
    wchar_t path[MAX_PATH]{};
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                                GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                            reinterpret_cast<LPCWSTR>(&default_event_dir), &mod)) {
        return {};
    }
    const DWORD n = GetModuleFileNameW(mod, path, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        return {};
    }
    return std::filesystem::path(std::wstring(path, n)).parent_path() / L"events";
}

}  // namespace poe
