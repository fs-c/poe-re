#include "host/crash.hpp"

#include <dbghelp.h>

#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cwchar>

namespace poe {
namespace {

HMODULE g_module = nullptr;
PVOID g_veh = nullptr;
LPTOP_LEVEL_EXCEPTION_FILTER g_prev_uef = nullptr;
bool g_filter_in = false;
DWORD g_tls = TLS_OUT_OF_INDEXES;
volatile LONG g_reported = 0;

bool interesting(DWORD code) {
    switch (code) {
        case EXCEPTION_ACCESS_VIOLATION:
        case EXCEPTION_IN_PAGE_ERROR:
        case EXCEPTION_ILLEGAL_INSTRUCTION:
        case EXCEPTION_STACK_OVERFLOW:
        case EXCEPTION_INT_DIVIDE_BY_ZERO:
        case EXCEPTION_PRIV_INSTRUCTION:
        case 0xC0000409:  // STATUS_STACK_BUFFER_OVERRUN
            return true;
        default:
            return false;
    }
}

bool in_module(const void* addr) {
    if (g_module == nullptr || addr == nullptr) {
        return false;
    }
    const auto* base = reinterpret_cast<const std::uint8_t*>(g_module);
    const auto* dos = reinterpret_cast<const IMAGE_DOS_HEADER*>(base);
    if (dos->e_magic != IMAGE_DOS_SIGNATURE) {
        return false;
    }
    const auto* nt = reinterpret_cast<const IMAGE_NT_HEADERS*>(
        base + static_cast<std::uintptr_t>(dos->e_lfanew));
    if (nt->Signature != IMAGE_NT_SIGNATURE) {
        return false;
    }
    const auto start = reinterpret_cast<std::uintptr_t>(base);
    const auto at = reinterpret_cast<std::uintptr_t>(addr);
    return at >= start && at < start + nt->OptionalHeader.SizeOfImage;
}

bool involves_us(EXCEPTION_POINTERS* info) {
    if (info == nullptr || info->ExceptionRecord == nullptr) {
        return false;
    }
    if (in_module(info->ExceptionRecord->ExceptionAddress)) {
        return true;
    }
    void* frames[48];
    const USHORT n = CaptureStackBackTrace(0, 48, frames, nullptr);
    for (USHORT i = 0; i < n; ++i) {
        if (in_module(frames[i])) {
            return true;
        }
    }
    return false;
}

std::uintptr_t probe_depth() {
    if (g_tls == TLS_OUT_OF_INDEXES) {
        return 0;
    }
    return reinterpret_cast<std::uintptr_t>(TlsGetValue(g_tls));
}

struct Text {
    char buf[12 * 1024];
    int used = 0;

    void add(const char* fmt, ...) {
        if (used < 0 || static_cast<std::size_t>(used) >= sizeof(buf)) {
            return;
        }
        va_list args;
        va_start(args, fmt);
        const int n = std::vsnprintf(
            buf + used, sizeof(buf) - static_cast<std::size_t>(used), fmt, args);
        va_end(args);
        if (n <= 0) {
            return;
        }
        if (static_cast<std::size_t>(used) + static_cast<std::size_t>(n) >=
            sizeof(buf)) {
            used = static_cast<int>(sizeof(buf) - 1);
            buf[used] = '\0';
            return;
        }
        used += n;
    }
};

void format_addr(Text* text, const void* addr) {
    HMODULE mod = nullptr;
    if (addr != nullptr &&
        GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                               GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                           reinterpret_cast<LPCSTR>(addr), &mod) &&
        mod != nullptr) {
        char path[MAX_PATH];
        const DWORD n = GetModuleFileNameA(mod, path, MAX_PATH);
        const char* base = path;
        if (n > 0 && n < MAX_PATH) {
            for (const char* p = path; *p != '\0'; ++p) {
                if (*p == '\\' || *p == '/') {
                    base = p + 1;
                }
            }
        } else {
            base = "?";
        }
        const auto off = reinterpret_cast<std::uintptr_t>(addr) -
                         reinterpret_cast<std::uintptr_t>(mod);
        text->add("%s+0x%llx", base, static_cast<unsigned long long>(off));
        return;
    }
    text->add("%p", addr);
}

bool module_dir(wchar_t* dir, DWORD cap) {
    const DWORD n = GetModuleFileNameW(g_module, dir, cap);
    if (n == 0 || n >= cap) {
        return false;
    }
    wchar_t* slash = nullptr;
    for (wchar_t* p = dir; *p != L'\0'; ++p) {
        if (*p == L'\\' || *p == L'/') {
            slash = p;
        }
    }
    if (slash == nullptr) {
        return false;
    }
    *slash = L'\0';
    return true;
}

void write_text(const wchar_t* path, const Text& text) {
    const HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    DWORD wrote = 0;
    if (text.used > 0) {
        WriteFile(file, text.buf, static_cast<DWORD>(text.used), &wrote, nullptr);
    }
    CloseHandle(file);
}

void write_dump(const wchar_t* path, EXCEPTION_POINTERS* info) {
    const HANDLE file = CreateFileW(path, GENERIC_WRITE, FILE_SHARE_READ, nullptr,
                                    CREATE_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr);
    if (file == INVALID_HANDLE_VALUE) {
        return;
    }
    MINIDUMP_EXCEPTION_INFORMATION mei{};
    mei.ThreadId = GetCurrentThreadId();
    mei.ExceptionPointers = info;
    mei.ClientPointers = FALSE;
    MiniDumpWriteDump(GetCurrentProcess(), GetCurrentProcessId(), file,
                      MiniDumpNormal, info != nullptr ? &mei : nullptr, nullptr,
                      nullptr);
    CloseHandle(file);
}

void report(EXCEPTION_POINTERS* info) {
    if (InterlockedCompareExchange(&g_reported, 1, 0) != 0) {
        return;
    }
    const EXCEPTION_RECORD* rec =
        info != nullptr ? info->ExceptionRecord : nullptr;
    const DWORD code = rec != nullptr ? rec->ExceptionCode : 0;

    Text text;
    text.add("poe-inproc crash\ncode=0x%08lX\naddress=", code);
    format_addr(&text, rec != nullptr ? rec->ExceptionAddress : nullptr);
    text.add("\n");
    if (rec != nullptr && code == EXCEPTION_ACCESS_VIOLATION &&
        rec->NumberParameters >= 2) {
        const char* op = "read";
        if (rec->ExceptionInformation[0] == 1) {
            op = "write";
        } else if (rec->ExceptionInformation[0] == 8) {
            op = "execute";
        }
        text.add("fault=%s %p\n", op,
                 reinterpret_cast<void*>(rec->ExceptionInformation[1]));
    }
    text.add("thread=%lu\nstack:\n", GetCurrentThreadId());
    void* frames[48];
    const USHORT n = CaptureStackBackTrace(0, 48, frames, nullptr);
    for (USHORT i = 0; i < n; ++i) {
        text.add("  ");
        format_addr(&text, frames[i]);
        text.add("\n");
    }

    wchar_t dir[MAX_PATH];
    wchar_t txt_path[MAX_PATH];
    wchar_t dmp_path[MAX_PATH];
    txt_path[0] = L'\0';
    if (module_dir(dir, MAX_PATH)) {
        SYSTEMTIME st{};
        GetLocalTime(&st);
        std::swprintf(txt_path, MAX_PATH,
                      L"%s\\poe-inproc-%04u%02u%02u-%02u%02u%02u.txt", dir,
                      st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                      st.wSecond);
        std::swprintf(dmp_path, MAX_PATH,
                      L"%s\\poe-inproc-%04u%02u%02u-%02u%02u%02u.dmp", dir,
                      st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute,
                      st.wSecond);
        write_text(txt_path, text);
        if (code != EXCEPTION_STACK_OVERFLOW) {
            write_dump(dmp_path, info);
        }
    }

    char note[MAX_PATH * 2];
    if (txt_path[0] != L'\0') {
        std::snprintf(note, sizeof(note),
                      "[poe-re] crash 0x%08lX wrote %ls\n", code, txt_path);
    } else {
        std::snprintf(note, sizeof(note), "[poe-re] crash 0x%08lX (no file)\n",
                      code);
    }
    OutputDebugStringA(note);
}

LONG CALLBACK on_vectored(EXCEPTION_POINTERS* info) {
    if (info != nullptr && info->ExceptionRecord != nullptr &&
        interesting(info->ExceptionRecord->ExceptionCode) &&
        probe_depth() == 0 && involves_us(info)) {
        report(info);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

LONG WINAPI on_unhandled(EXCEPTION_POINTERS* info) {
    report(info);
    if (g_prev_uef != nullptr) {
        return g_prev_uef(info);
    }
    return EXCEPTION_CONTINUE_SEARCH;
}

void debug_line(const char* text) {
    char line[256];
    std::snprintf(line, sizeof(line), "[poe-re] %s\n", text);
    OutputDebugStringA(line);
}

}  // namespace

void crash_probe_enter() noexcept {
    if (g_tls == TLS_OUT_OF_INDEXES) {
        return;
    }
    const auto depth = reinterpret_cast<std::uintptr_t>(TlsGetValue(g_tls));
    TlsSetValue(g_tls, reinterpret_cast<void*>(depth + 1));
}

void crash_probe_leave() noexcept {
    if (g_tls == TLS_OUT_OF_INDEXES) {
        return;
    }
    const auto depth = reinterpret_cast<std::uintptr_t>(TlsGetValue(g_tls));
    TlsSetValue(g_tls, reinterpret_cast<void*>(depth > 0 ? depth - 1 : 0));
}

void crash_install(HMODULE module) {
    g_module = module;
    if (g_tls == TLS_OUT_OF_INDEXES) {
        g_tls = TlsAlloc();
    }
    if (g_veh == nullptr) {
        g_veh = AddVectoredExceptionHandler(1, &on_vectored);
    }
}

void crash_filter_install() {
    if (g_filter_in) {
        return;
    }
    g_prev_uef = SetUnhandledExceptionFilter(&on_unhandled);
    g_filter_in = true;
}

bool crash_filter_uninstall() {
    if (!g_filter_in) {
        return true;
    }
    g_filter_in = false;
    const LPTOP_LEVEL_EXCEPTION_FILTER head = SetUnhandledExceptionFilter(g_prev_uef);
    if (head == &on_unhandled) {
        g_prev_uef = nullptr;
        return true;
    }
    // Another filter went in after ours, and passes faults on to it: put it
    // back. Ours stays in its chain, called once this DLL is gone.
    SetUnhandledExceptionFilter(head);
    debug_line("another unhandled-exception filter went in after ours: it is left in place, "
               "and calls into this DLL once it is unloaded");
    return false;
}

void crash_uninstall() {
    if (g_veh != nullptr) {
        RemoveVectoredExceptionHandler(g_veh);
        g_veh = nullptr;
    }
    crash_filter_uninstall();
    if (g_tls != TLS_OUT_OF_INDEXES) {
        TlsFree(g_tls);
        g_tls = TLS_OUT_OF_INDEXES;
    }
    g_module = nullptr;
}

}  // namespace poe
