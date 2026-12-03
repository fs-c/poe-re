// clang-format off
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#include <tlhelp32.h>
// clang-format on

#include "host/overlay.hpp"

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <string>
#include <string_view>

namespace {

constexpr wchar_t kSteam[] = L"PathOfExileSteam.exe";

// One loader at a time: the running one holds kRunning and unloads when
// kStop is set (by Ctrl+C, or by a newer loader taking over).
constexpr wchar_t kStop[] = L"Global\\poe-re-load-stop";
constexpr wchar_t kRunning[] = L"Global\\poe-re-load-running";

HANDLE g_stop = nullptr;

BOOL WINAPI on_ctrl(DWORD) {
    if (g_stop != nullptr) {
        SetEvent(g_stop);
    }
    return TRUE;
}

std::uint32_t find_pid(const wchar_t* exe) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) {
        return 0;
    }
    PROCESSENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    std::uint32_t pid = 0;
    if (Process32FirstW(snap, &entry)) {
        do {
            if (_wcsicmp(entry.szExeFile, exe) == 0) {
                pid = entry.th32ProcessID;
                break;
            }
        } while (Process32NextW(snap, &entry));
    }
    CloseHandle(snap);
    return pid;
}

// The DLL beside this loader, of the same build: poe-load<suffix>.exe loads
// poe-inproc<suffix>.dll (tools/deploy.sh names both poe-*-<hash>).
std::wstring dll_path() {
    wchar_t self[MAX_PATH]{};
    const DWORD n = GetModuleFileNameW(nullptr, self, MAX_PATH);
    if (n == 0 || n >= MAX_PATH) {
        return {};
    }
    const std::wstring path(self, n);
    const auto slash = path.find_last_of(L"\\/");
    const std::wstring dir = slash == std::wstring::npos ? L"" : path.substr(0, slash + 1);
    std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
    constexpr std::wstring_view kLoad = L"poe-load";
    constexpr std::wstring_view kExe = L".exe";
    if (name.size() < kLoad.size() + kExe.size() || _wcsnicmp(name.c_str(), kLoad.data(), kLoad.size()) != 0) {
        return {};
    }
    const std::wstring suffix = name.substr(kLoad.size(), name.size() - kLoad.size() - kExe.size());
    return dir + L"poe-inproc" + suffix + L".dll";
}

LPTHREAD_START_ROUTINE kernel_proc(const char* name) {
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    const FARPROC addr =
        kernel != nullptr ? GetProcAddress(kernel, name) : nullptr;
    LPTHREAD_START_ROUTINE fn = nullptr;
    static_assert(sizeof(fn) == sizeof(addr));
    std::memcpy(&fn, &addr, sizeof(fn));
    return fn;
}

bool remote_thread(HANDLE process,
                   LPTHREAD_START_ROUTINE fn,
                   void* arg,
                   DWORD timeout_ms) {
    HANDLE thread =
        CreateRemoteThread(process, nullptr, 0, fn, arg, 0, nullptr);
    if (thread == nullptr) {
        std::fprintf(stderr, "CreateRemoteThread failed (%lu)\n",
                     GetLastError());
        return false;
    }
    const DWORD wait = WaitForSingleObject(thread, timeout_ms);
    CloseHandle(thread);
    return wait == WAIT_OBJECT_0;
}

HANDLE open_slot(DWORD timeout_ms) {
    const DWORD start = GetTickCount();
    for (;;) {
        HANDLE map =
            OpenFileMappingW(FILE_MAP_READ, FALSE, poe::overlay::kIpcName);
        if (map != nullptr) {
            return map;
        }
        if (GetTickCount() - start >= timeout_ms) {
            return nullptr;
        }
        Sleep(20);
    }
}

bool read_slot(poe::overlay::IpcSlot* out, DWORD timeout_ms = 5000) {
    HANDLE map = open_slot(timeout_ms);
    if (map == nullptr) {
        std::fprintf(stderr, "timed out waiting for poe-inproc slot\n");
        return false;
    }
    auto* view = static_cast<poe::overlay::IpcSlot*>(
        MapViewOfFile(map, FILE_MAP_READ, 0, 0, sizeof(poe::overlay::IpcSlot)));
    if (view == nullptr) {
        std::fprintf(stderr, "MapViewOfFile failed (%lu)\n", GetLastError());
        CloseHandle(map);
        return false;
    }
    *out = *view;
    UnmapViewOfFile(view);
    CloseHandle(map);
    return out->module != nullptr && out->unload != nullptr;
}

int run(std::uint32_t pid, const std::wstring& path) {
    HANDLE process =
        OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
                        PROCESS_VM_OPERATION | PROCESS_VM_WRITE |
                        PROCESS_VM_READ | SYNCHRONIZE,
                    FALSE, pid);
    if (process == nullptr) {
        std::fprintf(stderr, "OpenProcess(%u) failed (%lu)\n", pid,
                     GetLastError());
        return 1;
    }

    const auto load = kernel_proc("LoadLibraryW");
    const auto free_lib = kernel_proc("FreeLibrary");
    if (load == nullptr || free_lib == nullptr) {
        std::fprintf(stderr, "kernel32 LoadLibraryW/FreeLibrary missing\n");
        CloseHandle(process);
        return 1;
    }

    const std::size_t bytes = (path.size() + 1) * sizeof(wchar_t);
    void* remote = VirtualAllocEx(process, nullptr, bytes,
                                  MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
    if (remote == nullptr) {
        std::fprintf(stderr, "VirtualAllocEx failed (%lu)\n", GetLastError());
        CloseHandle(process);
        return 1;
    }
    SIZE_T written = 0;
    if (!WriteProcessMemory(process, remote, path.c_str(), bytes, &written) ||
        written != bytes) {
        std::fprintf(stderr, "WriteProcessMemory failed (%lu)\n",
                     GetLastError());
        VirtualFreeEx(process, remote, 0, MEM_RELEASE);
        CloseHandle(process);
        return 1;
    }
    if (!remote_thread(process, load, remote, 15000)) {
        VirtualFreeEx(process, remote, 0, MEM_RELEASE);
        CloseHandle(process);
        return 1;
    }
    VirtualFreeEx(process, remote, 0, MEM_RELEASE);

    poe::overlay::IpcSlot slot{};
    if (!read_slot(&slot)) {
        CloseHandle(process);
        return 1;
    }
    std::printf("loaded poe-inproc.dll at %p\n", slot.module);
    std::printf("Ctrl+C or close this window to unload.\n");

    SetConsoleCtrlHandler(on_ctrl, TRUE);
    HANDLE wait[2] = {g_stop, process};
    const DWORD which = WaitForMultipleObjects(2, wait, FALSE, INFINITE);
    if (which == WAIT_OBJECT_0 + 1) {
        std::printf("game exited\n");
        CloseHandle(process);
        return 0;
    }

    std::printf("unloading...\n");
    remote_thread(process, slot.unload, nullptr, 10000);
    remote_thread(process, free_lib, slot.module, 10000);
    std::printf("unloaded\n");
    CloseHandle(process);
    return 0;
}

// --status: the overlay in the game, one line. Exit code 0 when it ticks, 1
// when it failed, 2 while on its way, 3 when there is none.
int status() {
    poe::overlay::IpcSlot slot{};
    if (!read_slot(&slot, 0)) {
        std::printf("status=none\n");
        return 3;
    }
    const auto s = static_cast<poe::overlay::Status>(slot.status);
    std::printf("status=%s file=%s build=\"%s\" faults=%ld note=\"%s\"\n",
                poe::overlay::status_name(s), slot.file, slot.build, slot.faults, slot.note);
    return s == poe::overlay::Status::Ticking  ? 0
           : s == poe::overlay::Status::Failed ? 1
                                               : 2;
}

// Stops a running loader (it unloads the DLL) and takes its place.
bool take_over() {
    g_stop = CreateEventW(nullptr, TRUE, FALSE, kStop);
    HANDLE running = CreateMutexW(nullptr, FALSE, kRunning);
    if (g_stop == nullptr || running == nullptr) {
        std::fprintf(stderr, "loader event/mutex failed (%lu)\n", GetLastError());
        return false;
    }
    SetEvent(g_stop);
    const DWORD wait = WaitForSingleObject(running, 30000);
    ResetEvent(g_stop);
    if (wait != WAIT_OBJECT_0 && wait != WAIT_ABANDONED) {
        std::fprintf(stderr, "the running loader did not stop\n");
        return false;
    }
    return true;
}

}  // namespace

// poe-load [--unload | --status]: (re)load its poe-inproc DLL into the game,
// replacing a loader already running; --unload only stops that one; --status
// says how the overlay in the game is doing.
int wmain(int argc, wchar_t** argv) {
    if (argc > 1 && std::wcscmp(argv[1], L"--status") == 0) {
        return status();
    }
    if (!take_over()) {
        return 1;
    }
    if (argc > 1 && std::wcscmp(argv[1], L"--unload") == 0) {
        return 0;
    }

    const auto path = dll_path();
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::fwprintf(stderr, L"missing %s\n", path.c_str());
        return 1;
    }

    std::uint32_t pid = find_pid(kSteam);
    if (pid == 0) {
        std::fprintf(stderr, "PathOfExileSteam.exe is not running\n");
        return 1;
    }
    std::fwprintf(stdout, L"pid %u\n%s\n", pid, path.c_str());
    return run(pid, path);
}
