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

using poe::overlay::IpcSlot;
using poe::overlay::Status;

constexpr wchar_t kSteam[] = L"PathOfExileSteam.exe";

// One loader at a time: the running one holds kRunning and unloads when
// kStop is set (by Ctrl+C, or by a newer loader taking over). Once its
// overlay has taken its hooks out it sets kReleased, before it frees the DLL,
// so that the newer one can start its own right away.
constexpr wchar_t kStop[] = L"Global\\poe-re-load-stop";
constexpr wchar_t kRunning[] = L"Global\\poe-re-load-running";
constexpr wchar_t kReleased[] = L"Global\\poe-re-load-released";

// How often the status is copied to kStatusName.
constexpr DWORD kMirrorMs = 100;
// A loader that failed shows why this long (its console, and --status).
constexpr DWORD kFailedShowMs = 30000;

// kStatusName: the newest loader's (`loader`) DLL slot, or its own failure.
struct Mirror {
    DWORD loader = 0;
    IpcSlot slot;
};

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
    const std::wstring name = slash == std::wstring::npos ? path : path.substr(slash + 1);
    constexpr std::wstring_view kLoad = L"poe-load";
    constexpr std::wstring_view kExe = L".exe";
    if (name.size() < kLoad.size() + kExe.size() ||
        _wcsnicmp(name.c_str(), kLoad.data(), kLoad.size()) != 0) {
        return {};
    }
    const std::wstring suffix =
        name.substr(kLoad.size(), name.size() - kLoad.size() - kExe.size());
    return dir + L"poe-inproc" + suffix + L".dll";
}

std::wstring file_name(const std::wstring& path) {
    const auto slash = path.find_last_of(L"\\/");
    return slash == std::wstring::npos ? path : path.substr(slash + 1);
}

// The overlay DLLs in the game: `ours`, and any other poe-inproc*.dll.
struct Loaded {
    bool ours = false;
    bool other = false;
};

Loaded overlays_loaded(std::uint32_t pid, const std::wstring& ours) {
    HANDLE snap = INVALID_HANDLE_VALUE;
    for (int i = 0; i < 10 && snap == INVALID_HANDLE_VALUE; ++i) {
        snap = CreateToolhelp32Snapshot(TH32CS_SNAPMODULE, pid);
        if (snap == INVALID_HANDLE_VALUE && GetLastError() != ERROR_BAD_LENGTH) {
            break;
        }
    }
    if (snap == INVALID_HANDLE_VALUE) {
        std::fprintf(stderr, "module list failed (%lu): assuming an overlay runs\n",
                     GetLastError());
        return {false, true};
    }
    MODULEENTRY32W entry{};
    entry.dwSize = sizeof(entry);
    Loaded out;
    for (BOOL ok = Module32FirstW(snap, &entry); ok; ok = Module32NextW(snap, &entry)) {
        if (_wcsicmp(entry.szModule, ours.c_str()) == 0) {
            out.ours = true;
        } else if (_wcsnicmp(entry.szModule, L"poe-inproc", 10) == 0) {
            out.other = true;
        }
    }
    CloseHandle(snap);
    return out;
}

// A click in a console with QuickEdit selects text and stops the program at
// its next output.
void no_quick_edit() {
    HANDLE in = GetStdHandle(STD_INPUT_HANDLE);
    DWORD mode = 0;
    if (in != INVALID_HANDLE_VALUE && GetConsoleMode(in, &mode)) {
        SetConsoleMode(in, (mode & ~ENABLE_QUICK_EDIT_MODE) | ENABLE_EXTENDED_FLAGS);
    }
}

LPTHREAD_START_ROUTINE kernel_proc(const char* name) {
    HMODULE kernel = GetModuleHandleW(L"kernel32.dll");
    const FARPROC addr = kernel != nullptr ? GetProcAddress(kernel, name) : nullptr;
    LPTHREAD_START_ROUTINE fn = nullptr;
    static_assert(sizeof(fn) == sizeof(addr));
    std::memcpy(&fn, &addr, sizeof(fn));
    return fn;
}

// Runs `fn(arg)` in the game; its exit code in `code`.
bool remote_thread(HANDLE process, LPTHREAD_START_ROUTINE fn, void* arg, DWORD timeout_ms,
                   DWORD* code = nullptr) {
    HANDLE thread = CreateRemoteThread(process, nullptr, 0, fn, arg, 0, nullptr);
    if (thread == nullptr) {
        std::fprintf(stderr, "CreateRemoteThread failed (%lu)\n", GetLastError());
        return false;
    }
    const DWORD wait = WaitForSingleObject(thread, timeout_ms);
    if (code != nullptr) {
        GetExitCodeThread(thread, code);
    }
    CloseHandle(thread);
    return wait == WAIT_OBJECT_0;
}

// A read-only view of a named mapping the size of an IpcSlot, or null.
const IpcSlot* open_view(const std::wstring& name, HANDLE* map) {
    *map = OpenFileMappingW(FILE_MAP_READ, FALSE, name.c_str());
    if (*map == nullptr) {
        return nullptr;
    }
    const auto* view =
        static_cast<const IpcSlot*>(MapViewOfFile(*map, FILE_MAP_READ, 0, 0, sizeof(IpcSlot)));
    if (view == nullptr) {
        CloseHandle(*map);
        *map = nullptr;
    }
    return view;
}

double ms_since(LARGE_INTEGER from) {
    LARGE_INTEGER now{};
    LARGE_INTEGER freq{};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    return static_cast<double>(now.QuadPart - from.QuadPart) * 1000.0 /
           static_cast<double>(freq.QuadPart);
}

LARGE_INTEGER clock_now() {
    LARGE_INTEGER t{};
    QueryPerformanceCounter(&t);
    return t;
}

// --status: the overlay in the game, one line. Exit code 0 when it ticks, 1
// when it failed, 2 while on its way, 3 when there is none.
int status() {
    HANDLE map = OpenFileMappingW(FILE_MAP_READ, FALSE, poe::overlay::kStatusName);
    const auto* view = map != nullptr ? static_cast<const Mirror*>(MapViewOfFile(
                                            map, FILE_MAP_READ, 0, 0, sizeof(Mirror)))
                                      : nullptr;
    if (view == nullptr) {
        if (map != nullptr) {
            CloseHandle(map);
        }
        std::printf("status=none\n");
        return 3;
    }
    const IpcSlot slot = view->slot;
    UnmapViewOfFile(view);
    CloseHandle(map);
    const auto s = static_cast<Status>(slot.status);
    std::printf("status=%s file=%s build=\"%s\" faults=%ld note=\"%s\"\n",
                poe::overlay::status_name(s), slot.file, slot.build, slot.faults, slot.note);
    return s == Status::Ticking ? 0 : s == Status::Failed ? 1 : 2;
}

class Loader {
   public:
    ~Loader() {
        if (view_ != nullptr) {
            UnmapViewOfFile(view_);
        }
        if (mirror_ != nullptr) {
            UnmapViewOfFile(mirror_);
        }
        for (HANDLE h : {slot_map_, mirror_map_, released_, running_, process_}) {
            if (h != nullptr) {
                CloseHandle(h);
            }
        }
    }

    // kStatusName, claimed: older loaders stop writing it.
    void claim_mirror(const std::wstring& dll) {
        mirror_map_ = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0,
                                         sizeof(Mirror), poe::overlay::kStatusName);
        mirror_ = mirror_map_ != nullptr ? static_cast<Mirror*>(MapViewOfFile(
                                               mirror_map_, FILE_MAP_WRITE, 0, 0, sizeof(Mirror)))
                                         : nullptr;
        if (mirror_ == nullptr) {
            std::fprintf(stderr, "status mirror failed (%lu)\n", GetLastError());
            return;
        }
        IpcSlot own{};
        own.status = static_cast<LONG>(Status::Installing);
        WideCharToMultiByte(CP_UTF8, 0, file_name(dll).c_str(), -1, own.file, sizeof(own.file),
                            nullptr, nullptr);
        std::snprintf(own.note, sizeof(own.note), "loading");
        mirror_->slot = own;
        InterlockedExchange(reinterpret_cast<volatile LONG*>(&mirror_->loader),
                            static_cast<LONG>(GetCurrentProcessId()));
    }

    // The DLL's slot to kStatusName, while this loader is the newest.
    void mirror() {
        if (mirror_ != nullptr && view_ != nullptr && mirror_->loader == GetCurrentProcessId()) {
            mirror_->slot = *view_;
        }
    }

    // Says why in the console and in kStatusName for a while, then 1.
    int fail(const char* why) {
        std::printf("FAILED: %s\n", why);
        if (mirror_ != nullptr && mirror_->loader == GetCurrentProcessId()) {
            std::snprintf(mirror_->slot.note, sizeof(mirror_->slot.note), "%s", why);
            InterlockedExchange(&mirror_->slot.status, static_cast<LONG>(Status::Failed));
        }
        Sleep(kFailedShowMs);
        return 1;
    }

    bool events() {
        g_stop = CreateEventW(nullptr, TRUE, FALSE, kStop);
        released_ = CreateEventW(nullptr, TRUE, FALSE, kReleased);
        running_ = CreateMutexW(nullptr, FALSE, kRunning);
        if (g_stop == nullptr || released_ == nullptr || running_ == nullptr) {
            std::fprintf(stderr, "loader events failed (%lu)\n", GetLastError());
            return false;
        }
        return true;
    }

    // Stops the running loader, as soon as its overlay is out of the game's
    // way (kReleased; it is still freeing the DLL then), or it has gone.
    bool take_over() {
        ResetEvent(released_);
        SetEvent(g_stop);
        HANDLE wait[2] = {running_, released_};
        const DWORD which = WaitForMultipleObjects(2, wait, FALSE, 30000);
        // Seen by the old loader by now (it released, or it is gone).
        ResetEvent(g_stop);
        if (which == WAIT_OBJECT_0 || which == WAIT_ABANDONED_0) {
            owned_ = true;
        } else if (which != WAIT_OBJECT_0 + 1) {
            std::fprintf(stderr, "the running loader did not stop\n");
            return false;
        }
        return true;
    }

    // The mutex, once the old loader has gone.
    void own() {
        if (owned_) {
            return;
        }
        const DWORD wait = WaitForSingleObject(running_, 30000);
        owned_ = wait == WAIT_OBJECT_0 || wait == WAIT_ABANDONED;
        if (!owned_) {
            std::fprintf(stderr, "the old loader did not exit\n");
        }
    }

    int load(std::uint32_t pid, const std::wstring& path) {
        // A switch only from an overlay that is there: a loader whose game
        // is gone (or that hangs) has nothing to hand over.
        const Loaded loaded_now = overlays_loaded(pid, file_name(path));
        if (loaded_now.ours) {
            std::printf("this build already runs in the game\n");
            return 0;
        }
        const bool handover = loaded_now.other;
        claim_mirror(path);
        process_ = OpenProcess(PROCESS_CREATE_THREAD | PROCESS_QUERY_INFORMATION |
                                   PROCESS_VM_OPERATION | PROCESS_VM_WRITE | PROCESS_VM_READ |
                                   SYNCHRONIZE,
                               FALSE, pid);
        if (process_ == nullptr) {
            return fail("OpenProcess failed");
        }
        const auto load_library = kernel_proc("LoadLibraryW");
        free_library_ = kernel_proc("FreeLibrary");
        if (load_library == nullptr || free_library_ == nullptr) {
            return fail("kernel32 LoadLibraryW/FreeLibrary missing");
        }
        // Loaded and prepared beside the running overlay.
        const auto t0 = clock_now();
        const std::size_t bytes = (path.size() + 1) * sizeof(wchar_t);
        void* remote =
            VirtualAllocEx(process_, nullptr, bytes, MEM_COMMIT | MEM_RESERVE, PAGE_READWRITE);
        SIZE_T written = 0;
        if (remote == nullptr ||
            !WriteProcessMemory(process_, remote, path.c_str(), bytes, &written) ||
            written != bytes) {
            return fail("writing the DLL's path into the game failed");
        }
        const bool loaded = remote_thread(process_, load_library, remote, 15000);
        VirtualFreeEx(process_, remote, 0, MEM_RELEASE);
        view_ = loaded ? open_view(poe::overlay::kIpcPrefix + file_name(path), &slot_map_)
                       : nullptr;
        if (view_ == nullptr) {
            return fail("the DLL did not load");
        }
        Status s = Status::Installing;
        for (int i = 0; i < 3000; ++i) {
            mirror();
            s = static_cast<Status>(view_->status);
            if (s != Status::Installing) {
                break;
            }
            Sleep(5);
        }
        mirror();
        if (s != Status::Prepared) {
            char why[320];
            std::snprintf(why, sizeof(why), "not prepared (%s): %s", poe::overlay::status_name(s),
                          view_->note);
            remote_thread(process_, free_library_, view_->module, 10000);
            return fail(why);
        }
        std::printf("loaded and prepared in %.0f ms\n", ms_since(t0));

        // The switch: the old overlay out, this one in.
        const auto t1 = clock_now();
        if (handover && !take_over()) {
            remote_thread(process_, free_library_, view_->module, 10000);
            return fail("the running loader did not hand over (the old overlay stays)");
        }
        const double out_ms = ms_since(t1);
        DWORD started = 1;
        remote_thread(process_, view_->start, nullptr, 10000, &started);
        mirror();
        std::printf("switched in %.0f ms (the old one out in %.0f ms)\n", ms_since(t1), out_ms);
        if (started != 0) {
            char why[320];
            std::snprintf(why, sizeof(why), "start failed: %s", view_->note);
            return fail(why);
        }
        if (handover) {
            own();
        } else {
            // A stale loader may hold the mutex: this one is the loader now
            // all the same (it answers kStop).
            owned_ = WaitForSingleObject(running_, 0) == WAIT_OBJECT_0;
        }
        return run();
    }

   private:
    // Until stopped or the game exits; the status mirrored meanwhile.
    int run() {
        std::printf("Ctrl+C or close this window to unload.\n");
        SetConsoleCtrlHandler(on_ctrl, TRUE);
        HANDLE wait[2] = {g_stop, process_};
        DWORD which = WAIT_TIMEOUT;
        while (which == WAIT_TIMEOUT) {
            mirror();
            which = WaitForMultipleObjects(2, wait, FALSE, kMirrorMs);
        }
        if (which == WAIT_OBJECT_0 + 1) {
            std::printf("game exited\n");
            return 0;
        }
        std::printf("unloading...\n");
        const HMODULE module = view_->module;
        remote_thread(process_, view_->unload, nullptr, 10000);
        SetEvent(released_);
        remote_thread(process_, free_library_, module, 10000);
        std::printf("unloaded\n");
        return 0;
    }

    HANDLE process_ = nullptr;
    HANDLE running_ = nullptr;
    HANDLE released_ = nullptr;
    HANDLE slot_map_ = nullptr;
    HANDLE mirror_map_ = nullptr;
    const IpcSlot* view_ = nullptr;
    Mirror* mirror_ = nullptr;
    LPTHREAD_START_ROUTINE free_library_ = nullptr;
    bool owned_ = false;
};

}  // namespace

// poe-load [--unload | --status]: loads its poe-inproc DLL into the game and
// switches over to it from the loader already running, if any; --unload only
// stops that one; --status says how the overlay in the game is doing.
int wmain(int argc, wchar_t** argv) {
    if (argc > 1 && std::wcscmp(argv[1], L"--status") == 0) {
        return status();
    }
    no_quick_edit();
    Loader loader;
    if (!loader.events()) {
        return 1;
    }
    if (argc > 1 && std::wcscmp(argv[1], L"--unload") == 0) {
        return loader.take_over() ? 0 : 1;
    }
    const auto path = dll_path();
    if (path.empty() || GetFileAttributesW(path.c_str()) == INVALID_FILE_ATTRIBUTES) {
        std::fwprintf(stderr, L"missing %s\n", path.c_str());
        return 1;
    }
    const std::uint32_t pid = find_pid(kSteam);
    if (pid == 0) {
        std::fprintf(stderr, "PathOfExileSteam.exe is not running\n");
        return 1;
    }
    std::fwprintf(stdout, L"pid %u\n%s\n", pid, path.c_str());
    return loader.load(pid, path);
}
