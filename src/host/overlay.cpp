#include "host/overlay.hpp"

#include "game/event_log.hpp"
#include "game/log.hpp"
#include "game/offsets.hpp"
#include "sim/sim.hpp"
#include "ui/ui.hpp"

#define WIN32_LEAN_AND_MEAN
#include <windows.h>

#include <d3d11.h>
#include <d3d12.h>
#include <dxgi1_5.h>

#include "MinHook.h"
#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_dx12.h"
#include "imgui_impl_win32.h"
#include "imgui_internal.h"

#include <algorithm>
#include <atomic>
#include <chrono>
#include <vector>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <format>
#include <iterator>
#include <optional>
#include <string>
#include <utility>
#include <thread>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd,
                                                             UINT msg,
                                                             WPARAM wparam,
                                                             LPARAM lparam);

namespace poe::overlay {
namespace {

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*,
                                               UINT,
                                               UINT,
                                               const DXGI_PRESENT_PARAMETERS*);

constexpr UINT kPresentIndex = 8;
constexpr UINT kPresent1Index = 22;
constexpr UINT kResizeBuffersIndex = 13;
constexpr UINT kResizeBuffers1Index = 39;
constexpr UINT kDx12Frames = 4;

using ResizeBuffersFn = HRESULT(
    STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT, DXGI_FORMAT, UINT);
using ResizeBuffers1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*,
                                                     UINT,
                                                     UINT,
                                                     UINT,
                                                     DXGI_FORMAT,
                                                     UINT,
                                                     const UINT*,
                                                     IUnknown* const*);

// Two trampolines per method: the D3D11 and D3D12 dummy swapchains can have
// different vtables. Index 0 is the one hooked first.
PresentFn orig_present[2]{};
Present1Fn orig_present1[2]{};
ResizeBuffersFn orig_resize[2]{};
ResizeBuffers1Fn orig_resize1[2]{};

poe::Game g_game;
// Started and stopped with the overlay (its thread cannot be joined from
// DllMain's static destructors).
poe::EventLog g_events;
poe::sim::Sim g_sim{g_game, g_events};
poe::ui::View g_view;

bool g_imgui = false;
std::atomic<bool> g_drawing{false};
std::atomic<bool> g_unloading{false};
bool g_mh = false;
HWND g_hwnd = nullptr;
WNDPROC orig_wndproc = nullptr;
std::atomic<bool> g_scan_run{false};
std::thread g_scan_thread;
std::atomic<bool> g_ui_mouse{false};
std::atomic<bool> g_area_tick_hooked{false};
// Movement records to learn from at load: at most this many, from at most
// this much of the newest event log.
constexpr std::size_t kSeedMoves = 1000;
constexpr std::uint64_t kSeedBytes = 512ull << 20;

// How long prepare_overlay took, and its debug lines (for the event log).
float g_prepare_ms = 0.0f;
std::vector<std::string> g_prepare_lines;

void buffer_prepare_line(const char* line) {
    if (g_prepare_lines.size() < 1000) {
        g_prepare_lines.emplace_back(line);
    }
}
bool g_prepared = false;
std::atomic<bool> g_in_sim_tick{false};

using AreaTickFn = void (*)(void* area, float dt);
AreaTickFn orig_area_tick = nullptr;

constexpr UINT kOpenPauseMsg = WM_APP + 0x71;

enum class Api { None, Dx11, Dx12 };
Api g_api = Api::None;

ID3D11Device* g_d3d11 = nullptr;
ID3D11DeviceContext* g_d3d11_ctx = nullptr;
ID3D11RenderTargetView* g_d3d11_rtv = nullptr;
ID3D11Texture2D* g_d3d11_bb = nullptr;

ID3D12Device* g_d3d12 = nullptr;
ID3D12CommandQueue* g_queue = nullptr;
std::size_t g_queue_off = 0;
std::size_t g_inner_sc_off = 0;
IDXGISwapChain* g_queue_search_swap = nullptr;
ID3D12DescriptorHeap* g_rtv_heap = nullptr;
ID3D12DescriptorHeap* g_srv_heap = nullptr;
ID3D12CommandAllocator* g_alloc[kDx12Frames]{};
ID3D12GraphicsCommandList* g_cmd[kDx12Frames]{};
// List left open by Reset, so a fault can Close it before the next Present.
ID3D12GraphicsCommandList* g_open_cmd = nullptr;
UINT64 g_frame_fence[kDx12Frames]{};
// ImGui DX12 cycles its own vertex buffers, independent of the backbuffer.
UINT64 g_imgui_fence[kDx12Frames]{};
UINT g_imgui_slot = 0;
ID3D12Fence* g_fence = nullptr;
UINT64 g_fence_val = 0;
UINT64 g_submitted_fence = 0;
HANDLE g_fence_event = nullptr;
ID3D12Resource* g_bb[kDx12Frames]{};
D3D12_CPU_DESCRIPTOR_HANDLE g_rtv[kDx12Frames]{};
UINT g_rtv_stride = 0;
UINT g_bb_count = 0;
UINT g_bb_w = 0;
UINT g_bb_h = 0;
DXGI_FORMAT g_bb_format = DXGI_FORMAT_R8G8B8A8_UNORM;
IDXGISwapChain* g_bound_swap = nullptr;
CRITICAL_SECTION g_gpu_cs{};
bool g_cs_ready = false;

template <typename T>
void drop(T*& p) {
    if (p != nullptr) {
        p->Release();
        p = nullptr;
    }
}

HMODULE module_from_addr(const void* p) {
    HMODULE mod = nullptr;
    if (p == nullptr) {
        return nullptr;
    }
    GetModuleHandleExA(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS |
                           GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT,
                       static_cast<LPCSTR>(p), &mod);
    return mod;
}

const char* file_base(const char* path) {
    const char* base = path;
    for (const char* s = path; *s != '\0'; ++s) {
        if (*s == '\\' || *s == '/') {
            base = s + 1;
        }
    }
    return base;
}

void dbg_mod(const char* tag, const void* p) {
    if (p == nullptr) {
        dbg("%s nullptr", tag);
        return;
    }
    HMODULE mod = module_from_addr(p);
    if (mod == nullptr) {
        dbg("%s %p <unknown>", tag, p);
        return;
    }
    char path[MAX_PATH]{};
    GetModuleFileNameA(mod, path, MAX_PATH);
    dbg("%s %p %s", tag, p, file_base(path));
}

bool swap_desc1(IDXGISwapChain* swap, DXGI_SWAP_CHAIN_DESC1* out) {
    IDXGISwapChain1* s1 = nullptr;
    if (FAILED(swap->QueryInterface(IID_PPV_ARGS(&s1))) || s1 == nullptr) {
        return false;
    }
    const HRESULT hr = s1->GetDesc1(out);
    s1->Release();
    return SUCCEEDED(hr);
}

HWND hwnd_from_swap(IDXGISwapChain* swap) {
    DXGI_SWAP_CHAIN_DESC d{};
    if (SUCCEEDED(swap->GetDesc(&d)) && d.OutputWindow != nullptr &&
        IsWindow(d.OutputWindow)) {
        return d.OutputWindow;
    }
    struct Ctx {
        HWND hwnd = nullptr;
        DWORD pid = 0;
    } ctx;
    ctx.pid = GetCurrentProcessId();
    EnumWindows(
        [](HWND wnd, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            DWORD pid = 0;
            GetWindowThreadProcessId(wnd, &pid);
            if (pid != c->pid) {
                return TRUE;
            }
            wchar_t cls[64]{};
            if (GetClassNameW(wnd, cls, 64) == 0) {
                return TRUE;
            }
            if (_wcsicmp(cls, off::kPoeWindowClass) == 0) {
                c->hwnd = wnd;
                return FALSE;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.hwnd;
}

bool client_to_imgui(HWND hwnd, LPARAM lparam, float* x, float* y) {
    RECT rc{};
    GetClientRect(hwnd, &rc);
    const int cw = rc.right - rc.left;
    const int ch = rc.bottom - rc.top;
    if (cw <= 0 || ch <= 0) {
        return false;
    }
    const ImGuiIO& io = ImGui::GetIO();
    const float mx = static_cast<float>(static_cast<short>(LOWORD(lparam)));
    const float my = static_cast<float>(static_cast<short>(HIWORD(lparam)));
    *x = mx * (io.DisplaySize.x / static_cast<float>(cw));
    *y = my * (io.DisplaySize.y / static_cast<float>(ch));
    return true;
}

bool imgui_hit_test(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if ((!g_view.panel && !g_view.map) || !g_imgui) {
        return false;
    }
    LPARAM client_lp = lparam;
    const bool wheel = msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL;
    if (wheel) {
        POINT pt{static_cast<short>(LOWORD(lparam)),
                 static_cast<short>(HIWORD(lparam))};
        ScreenToClient(hwnd, &pt);
        client_lp = MAKELPARAM(pt.x, pt.y);
    }
    float x = 0.0f;
    float y = 0.0f;
    if (!client_to_imgui(hwnd, client_lp, &x, &y)) {
        return false;
    }
    const ImGuiContext* ctx = ImGui::GetCurrentContext();
    if (ctx == nullptr) {
        return false;
    }
    const auto keys = wheel ? LOWORD(wparam) : static_cast<UINT>(wparam);
    const bool ctrl = (keys & MK_CONTROL) != 0;
    // Front to back. The map stays click-through unless Ctrl is held, and a
    // click on it does not fall through to a window underneath.
    for (int i = ctx->Windows.Size - 1; i >= 0; --i) {
        const ImGuiWindow* w = ctx->Windows[i];
        if (w == nullptr || (!w->WasActive && !w->Active) || w->Hidden) {
            continue;
        }
        if (x < w->Pos.x || x >= w->Pos.x + w->Size.x || y < w->Pos.y ||
            y >= w->Pos.y + w->Size.y) {
            continue;
        }
        const bool map = std::strcmp(w->Name, poe::ui::kMapWindow) == 0 ||
                         std::strcmp(w->Name, poe::ui::kMapOverlayWindow) == 0;
        if ((w->Flags & ImGuiWindowFlags_NoInputs) != 0 && !map) {
            continue;
        }
        if (map && !ctrl) {
            return false;
        }
        return true;
    }
    return false;
}

// Input that moves or attacks: a click, a drag with a button held, or a
// letter / digit / space key (movement, skills, flasks). Modifiers, F-keys,
// Esc etc. do not count.
bool is_manual_input(UINT msg, WPARAM wparam) {
    switch (msg) {
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN:
        case WM_XBUTTONDOWN:
            return true;
        case WM_MOUSEMOVE:
            return (wparam & (MK_LBUTTON | MK_RBUTTON | MK_MBUTTON)) != 0;
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            return (wparam >= '0' && wparam <= '9') ||
                   (wparam >= 'A' && wparam <= 'Z') || wparam == VK_SPACE;
        default:
            return false;
    }
}

// The event log's view of a message: key presses (not their auto-repeats),
// mouse buttons, the mouse moving and the wheel.
std::optional<sim::InputEvent> input_event(UINT msg, WPARAM wparam, LPARAM lparam,
                                           bool ui) {
    using Kind = sim::InputEvent::Kind;
    sim::InputEvent e;
    e.ui = ui;
    switch (msg) {
        case WM_KEYDOWN:
        case WM_SYSKEYDOWN:
            if ((lparam & (1 << 30)) != 0) {
                return std::nullopt;
            }
            e.kind = Kind::Key;
            e.code = static_cast<int>(wparam);
            return e;
        case WM_KEYUP:
        case WM_SYSKEYUP:
            e.kind = Kind::KeyUp;
            e.code = static_cast<int>(wparam);
            return e;
        case WM_MOUSEMOVE:
            e.kind = Kind::Move;
            break;
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN:
        case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN:
        case WM_XBUTTONDOWN:
            e.kind = Kind::Down;
            break;
        case WM_LBUTTONUP:
        case WM_RBUTTONUP:
        case WM_MBUTTONUP:
        case WM_XBUTTONUP:
            e.kind = Kind::Up;
            break;
        case WM_MOUSEWHEEL:
            // Screen coordinates, which the log has no use for.
            e.kind = Kind::Wheel;
            e.code = GET_WHEEL_DELTA_WPARAM(wparam) / WHEEL_DELTA;
            return e;
        default:
            return std::nullopt;
    }
    e.x = static_cast<short>(LOWORD(lparam));
    e.y = static_cast<short>(HIWORD(lparam));
    switch (msg) {
        case WM_LBUTTONDOWN:
        case WM_LBUTTONDBLCLK:
        case WM_LBUTTONUP:
            e.code = 1;
            break;
        case WM_RBUTTONDOWN:
        case WM_RBUTTONDBLCLK:
        case WM_RBUTTONUP:
            e.code = 2;
            break;
        case WM_MBUTTONDOWN:
        case WM_MBUTTONUP:
            e.code = 3;
            break;
        case WM_XBUTTONDOWN:
        case WM_XBUTTONUP:
            e.code = 3 + GET_XBUTTON_WPARAM(wparam);
            break;
        default:
            break;
    }
    return e;
}

bool is_mouse_msg(UINT msg) {
    return msg >= WM_MOUSEFIRST && msg <= WM_MOUSELAST;
}

LRESULT CALLBACK overlay_wndproc(HWND hwnd,
                                 UINT msg,
                                 WPARAM wparam,
                                 LPARAM lparam) {
    if (msg == kOpenPauseMsg) {
        if (!g_unloading.load()) {
            g_sim.toggle_pause();
        }
        return 0;
    }
    const bool mouse = is_mouse_msg(msg);
    const bool down = msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK ||
                      msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN ||
                      msg == WM_XBUTTONDOWN;
    const bool up = msg == WM_LBUTTONUP || msg == WM_RBUTTONUP ||
                    msg == WM_MBUTTONUP || msg == WM_XBUTTONUP;
    const bool over_ui = mouse && imgui_hit_test(hwnd, msg, wparam, lparam);
    if (down && over_ui) {
        g_ui_mouse.store(true);
    }

    const bool dragging = g_ui_mouse.load();
    if (!over_ui && !dragging && is_manual_input(msg, wparam)) {
        g_sim.note_manual_input();
    }
    const bool typing = !mouse && g_imgui && ImGui::GetIO().WantTextInput;
    if (const auto e = input_event(msg, wparam, lparam, over_ui || dragging || typing)) {
        g_sim.note_input(*e);
    }
    // A click outside an open popup still has to reach ImGui so the popup
    // closes, and it also has to reach the game.
    const ImGuiContext* ctx = ImGui::GetCurrentContext();
    const bool popup = ctx != nullptr && ctx->OpenPopupStack.Size > 0;
    const bool close_popup = popup && mouse && !over_ui;
    const bool feed_imgui =
        g_imgui && (!mouse || over_ui || dragging || close_popup);
    const HWND cap_before = GetCapture();
    if (feed_imgui) {
        ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam);
    }
    if (up) {
        g_ui_mouse.store(false);
    }
    if (down && !over_ui && GetCapture() == hwnd && cap_before != hwnd) {
        ReleaseCapture();
    }

    if (over_ui && mouse) {
        return 0;
    }
    if (orig_wndproc != nullptr) {
        return CallWindowProcW(orig_wndproc, hwnd, msg, wparam, lparam);
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

// A hook found while preparing. MinHook copies the target's first bytes into
// the trampoline, so hooks are created only once a previous overlay has taken
// its own out (start_overlay).
struct PlannedHook {
    void* target;
    void* detour;
    void** orig;
    std::string name;  // copied: callers pass a buffer of their own
};
std::vector<PlannedHook> g_planned;
// start_overlay ran: hooks are created as they are found.
bool g_started = false;

bool create_hook(const PlannedHook& h) {
    const MH_STATUS st = MH_CreateHook(h.target, h.detour, h.orig);
    if (st == MH_OK) {
        dbg_mod(h.name.c_str(), h.target);
        return true;
    }
    dbg("hook %s failed (%d)", h.name.c_str(), static_cast<int>(st));
    return false;
}

// `orig` is some hook's trampoline.
bool claimed(void* const* orig) {
    return std::any_of(g_planned.begin(), g_planned.end(),
                       [&](const PlannedHook& h) { return h.orig == orig; });
}

// Before start_overlay, planned; after it, created (not enabled).
bool hook_fn(void* target, void* detour, void** orig, const char* name) {
    if (target == nullptr) {
        return false;
    }
    if (std::any_of(g_planned.begin(), g_planned.end(),
                    [&](const PlannedHook& h) { return h.target == target; })) {
        return true;  // both dummies share the function
    }
    const PlannedHook h{target, detour, orig, name};
    if (g_started && !create_hook(h)) {
        return false;
    }
    g_planned.push_back(h);
    return true;
}

// The escape menu belongs to the window thread (it changes TheGame's state
// stack, which Area_Tick must not).
void request_pause() {
    const HWND hwnd = g_hwnd;
    if (hwnd == nullptr) {
        dbg("pause skipped (no hwnd)");
        return;
    }
    PostMessageW(hwnd, kOpenPauseMsg, 0, 0);
}

// Out of hk_area_tick: its __try frame cannot hold the std::function.
void tick_sim() {
    g_sim.tick(request_pause);
}

std::atomic<bool> g_ticked{false};

// What an exception filter keeps of the exception, for the log.
struct SehInfo {
    DWORD code = 0;
    const void* at = nullptr;  // the faulting instruction
    ULONG_PTR access = 0;      // access violation: 0 read, 1 write, 8 execute
    ULONG_PTR data = 0;        // access violation: the address accessed
    DWORD64 callers[6]{};      // return addresses, innermost first
};

// The return addresses above the faulting frame, unwound from its context.
void unwind_callers(CONTEXT ctx, DWORD64 (&out)[6]) {
    for (auto& ret : out) {
        DWORD64 image = 0;
        auto* const fn = RtlLookupFunctionEntry(ctx.Rip, &image, nullptr);
        if (fn == nullptr) {
            // A leaf function: the return address is on top of the stack.
            ctx.Rip = *reinterpret_cast<const DWORD64*>(ctx.Rsp);
            ctx.Rsp += 8;
        } else {
            void* handler_data = nullptr;
            DWORD64 frame = 0;
            RtlVirtualUnwind(UNW_FLAG_NHANDLER, image, ctx.Rip, fn, &ctx, &handler_data,
                             &frame, nullptr);
        }
        if (ctx.Rip == 0) {
            return;
        }
        ret = ctx.Rip;
    }
}

int seh_keep(const EXCEPTION_POINTERS* ep, SehInfo& out) {
    const EXCEPTION_RECORD& r = *ep->ExceptionRecord;
    out.code = r.ExceptionCode;
    out.at = r.ExceptionAddress;
    if (r.ExceptionCode == EXCEPTION_ACCESS_VIOLATION && r.NumberParameters >= 2) {
        out.access = r.ExceptionInformation[0];
        out.data = r.ExceptionInformation[1];
    }
    __try {
        unwind_callers(*ep->ContextRecord, out.callers);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

// "<module>+0x<rva>" for a code address.
std::string code_name(const void* p) {
    const HMODULE mod = module_from_addr(p);
    if (mod == nullptr) {
        return std::format("{}", p);
    }
    char path[MAX_PATH]{};
    GetModuleFileNameA(mod, path, MAX_PATH);
    return std::format("{}+0x{:x}", file_base(path),
                       reinterpret_cast<std::uintptr_t>(p) -
                           reinterpret_cast<std::uintptr_t>(mod));
}

// "<what> raised <code> at <module>+<rva> (<access> <address>) from <callers>",
// to the debug log; returned too.
std::string log_seh(const char* what, const SehInfo& seh) {
    std::string from;
    for (const DWORD64 ret : seh.callers) {
        if (ret != 0) {
            from += " " + code_name(reinterpret_cast<const void*>(ret));
        }
    }
    auto text = std::format("{} raised seh={:08X} at {} ({} 0x{:x}) from{}", what, seh.code,
                            code_name(seh.at),
                            seh.access == 1 ? "write" : seh.access == 8 ? "execute" : "read",
                            static_cast<unsigned long long>(seh.data), from);
    dbg("%s", text.c_str());
    return text;
}

// Out of hk_area_tick (its __try frame cannot hold a std::string): the status.
void after_tick(bool raised, const SehInfo& seh) {
    if (raised) {
        report_fault(log_seh("sim tick", seh).c_str());
    } else if (!g_ticked.exchange(true)) {
        report(Status::Ticking);
    }
}

void hk_area_tick(void* area, float dt) {
    orig_area_tick(area, dt);
    if (g_unloading.load() || g_in_sim_tick.exchange(true)) {
        return;
    }
    SehInfo seh;
    bool raised = false;
    __try {
        tick_sim();
    } __except (seh_keep(GetExceptionInformation(), seh)) {
        raised = true;
    }
    after_tick(raised, seh);
    g_in_sim_tick.store(false);
}

bool hook_area_tick(const poe::Game& game) {
    if (g_area_tick_hooked.load()) {
        return true;
    }
    const auto hit = game.find_unique_code(poe::off::kAreaTickAob, "Area_Tick");
    if (!hit) {
        return false;
    }
    auto* const target = reinterpret_cast<void*>(*hit);
    if (!hook_fn(target, reinterpret_cast<void*>(&hk_area_tick),
                 reinterpret_cast<void**>(&orig_area_tick), "Area_Tick")) {
        return false;
    }
    g_area_tick_hooked.store(true);
    if (!g_started) {
        return true;  // created with the rest
    }
    const MH_STATUS en = MH_EnableHook(target);
    if (en != MH_OK && en != MH_ERROR_ENABLED) {
        dbg("Area_Tick enable failed (%d)", static_cast<int>(en));
        return false;
    }
    report(Status::Hooked);
    dbg("Area_Tick hooked %p", target);
    return true;
}

// Hooks vtable slot `index` into the first free trampoline of `orig`, with
// that trampoline's detour. A target hooked already (both dummies share the
// function) is left as it is.
template <typename Fn>
bool hook_slot(void** vt, UINT index, Fn (&orig)[2], Fn detour0, Fn detour1,
               const char* name) {
    const auto slot = [&](int i) { return reinterpret_cast<void**>(&orig[i]); };
    const int i = claimed(slot(0)) ? 1 : 0;
    if (vt == nullptr || claimed(slot(i))) {
        return claimed(slot(0));
    }
    return hook_fn(vt[index], reinterpret_cast<void*>(i == 0 ? detour0 : detour1), slot(i),
                   name);
}

void release_drawn_buffers();

// ResizeBuffers(1): the buffers drawn into are released first, under the GPU
// lock so a frame is not drawn meanwhile.
template <typename Call>
HRESULT run_resize(const char* name, Call&& call) {
    if (!g_cs_ready || g_unloading.load()) {
        return call();
    }
    dbg("%s", name);
    EnterCriticalSection(&g_gpu_cs);
    release_drawn_buffers();
    HRESULT hr = E_FAIL;
    __try {
        hr = call();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        dbg("%s raised 0x%08lX", name, GetExceptionCode());
    }
    LeaveCriticalSection(&g_gpu_cs);
    return hr;
}

template <int N>
HRESULT STDMETHODCALLTYPE hk_resize(IDXGISwapChain* swap, UINT count, UINT w,
                                    UINT h, DXGI_FORMAT fmt, UINT flags) {
    return run_resize("ResizeBuffers", [&] {
        return orig_resize[N](swap, count, w, h, fmt, flags);
    });
}

template <int N>
HRESULT STDMETHODCALLTYPE hk_resize1(IDXGISwapChain3* swap, UINT count, UINT w,
                                     UINT h, DXGI_FORMAT fmt, UINT flags,
                                     const UINT* masks, IUnknown* const* queues) {
    return run_resize("ResizeBuffers1", [&] {
        return orig_resize1[N](swap, count, w, h, fmt, flags, masks, queues);
    });
}

void hook_resize_on_swap(IDXGISwapChain* swap) {
    hook_slot(*reinterpret_cast<void***>(swap), kResizeBuffersIndex, orig_resize,
              &hk_resize<0>, &hk_resize<1>, "ResizeBuffers");
    IDXGISwapChain3* sc3 = nullptr;
    if (SUCCEEDED(swap->QueryInterface(IID_PPV_ARGS(&sc3))) && sc3 != nullptr) {
        hook_slot(*reinterpret_cast<void***>(sc3), kResizeBuffers1Index,
                  orig_resize1, &hk_resize1<0>, &hk_resize1<1>, "ResizeBuffers1");
        sc3->Release();
    }
}

bool ptr_readable(const void* p, std::size_t bytes) {
    MEMORY_BASIC_INFORMATION mbi{};
    if (p == nullptr || VirtualQuery(p, &mbi, sizeof(mbi)) == 0) {
        return false;
    }
    if (mbi.State != MEM_COMMIT) {
        return false;
    }
    const DWORD prot = mbi.Protect & 0xff;
    if (prot == PAGE_NOACCESS || prot == PAGE_EXECUTE ||
        prot == PAGE_EXECUTE_WRITECOPY) {
        return false;
    }
    const auto* start = static_cast<const std::uint8_t*>(p);
    const auto* region_end =
        static_cast<const std::uint8_t*>(mbi.BaseAddress) + mbi.RegionSize;
    return start + bytes <= region_end;
}

HRESULT qi_command_queue(void* p, ID3D12CommandQueue** out) {
    *out = nullptr;
    __try {
        return static_cast<IUnknown*>(p)->QueryInterface(IID_PPV_ARGS(out));
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        return E_POINTER;
    }
}

ID3D12CommandQueue* as_direct_queue(void* p) {
    if (!ptr_readable(p, sizeof(void*))) {
        return nullptr;
    }
    ID3D12CommandQueue* q = nullptr;
    if (FAILED(qi_command_queue(p, &q)) || q == nullptr) {
        return nullptr;
    }
    if (q->GetDesc().Type != D3D12_COMMAND_LIST_TYPE_DIRECT) {
        q->Release();
        return nullptr;
    }
    return q;
}

void* read_ptr_at(void* obj, std::size_t off) {
    auto* slot =
        reinterpret_cast<void**>(static_cast<std::uint8_t*>(obj) + off);
    if (!ptr_readable(slot, sizeof(void*))) {
        return nullptr;
    }
    return *slot;
}

std::size_t offset_of_ptr(void* obj, const void* needle, int slots) {
    if (obj == nullptr || needle == nullptr) {
        return 0;
    }
    auto* words = reinterpret_cast<void**>(obj);
    for (int i = 1; i < slots; ++i) {
        if (!ptr_readable(words + i, sizeof(void*))) {
            break;
        }
        if (words[i] == needle) {
            return static_cast<std::size_t>(i) * sizeof(void*);
        }
    }
    return 0;
}

void learn_queue_offset(void* swap, ID3D12CommandQueue* queue) {
    constexpr int kSlots = 96;
    if (const std::size_t off = offset_of_ptr(swap, queue, kSlots)) {
        g_queue_off = off;
        g_inner_sc_off = 0;
        dbg("dxgi queue offset=0x%zx", off);
        return;
    }
    auto* words = reinterpret_cast<void**>(swap);
    for (int i = 1; i < kSlots; ++i) {
        if (!ptr_readable(words + i, sizeof(void*))) {
            break;
        }
        const std::size_t off = offset_of_ptr(words[i], queue, kSlots);
        if (off != 0) {
            g_inner_sc_off = static_cast<std::size_t>(i) * sizeof(void*);
            g_queue_off = off;
            dbg("dxgi queue offset=0x%zx via inner 0x%zx", off, g_inner_sc_off);
            return;
        }
    }
    dbg("dxgi queue offset not on dummy swapchain");
}

ID3D12CommandQueue* queue_at_learned_offset(void* swap) {
    if (g_queue_off == 0) {
        return nullptr;
    }
    void* obj = swap;
    if (g_inner_sc_off != 0) {
        obj = read_ptr_at(swap, g_inner_sc_off);
        if (obj == nullptr) {
            return nullptr;
        }
    }
    return as_direct_queue(read_ptr_at(obj, g_queue_off));
}

void ensure_queue(IDXGISwapChain* swap) {
    if (g_queue != nullptr || g_queue_search_swap == swap) {
        return;
    }
    ID3D12Device* device = nullptr;
    if (FAILED(swap->GetDevice(IID_PPV_ARGS(&device))) || device == nullptr) {
        return;
    }
    device->Release();
    g_queue_search_swap = swap;
    g_queue = queue_at_learned_offset(swap);
    if (g_queue == nullptr) {
        dbg("no DIRECT queue at dummy offset 0x%zx (swapchain %p)", g_queue_off,
            swap);
    }
}

void drop_d3d11_rtv() {
    if (g_d3d11_rtv != nullptr) {
        g_d3d11_rtv->Release();
        g_d3d11_rtv = nullptr;
    }
    g_d3d11_bb = nullptr;
}

bool bind_d3d11(IDXGISwapChain* swap) {
    ID3D11Texture2D* bb = nullptr;
    if (FAILED(swap->GetBuffer(0, IID_PPV_ARGS(&bb))) || bb == nullptr) {
        return false;
    }
    if (g_d3d11_rtv == nullptr || bb != g_d3d11_bb) {
        drop_d3d11_rtv();
        g_d3d11_bb = bb;
        if (FAILED(
                g_d3d11->CreateRenderTargetView(bb, nullptr, &g_d3d11_rtv))) {
            bb->Release();
            g_d3d11_bb = nullptr;
            return false;
        }
    }
    bb->Release();
    g_d3d11_ctx->OMSetRenderTargets(1, &g_d3d11_rtv, nullptr);
    return true;
}

void wait_fence(UINT64 value) {
    if (g_fence == nullptr || value == 0 ||
        g_fence->GetCompletedValue() >= value) {
        return;
    }
    if (FAILED(g_fence->SetEventOnCompletion(value, g_fence_event))) {
        return;
    }
    if (WaitForSingleObject(g_fence_event, 500) == WAIT_TIMEOUT) {
        dbg("gpu wait timed out");
    }
}

// Drain the game queue. Only for teardown / buffer resize.
void wait_gpu() {
    if (g_queue == nullptr || g_fence == nullptr) {
        return;
    }
    const UINT64 value = ++g_fence_val;
    if (FAILED(g_queue->Signal(g_fence, value))) {
        return;
    }
    wait_fence(value);
    g_submitted_fence = value;
}

void drop_dx12_buffers() {
    wait_gpu();
    for (UINT i = 0; i < kDx12Frames; ++i) {
        if (g_bb[i] != nullptr) {
            g_bb[i]->Release();
            g_bb[i] = nullptr;
        }
    }
}

void release_drawn_buffers() {
    drop_dx12_buffers();
    drop_d3d11_rtv();
    g_bb_w = 0;
    g_bb_h = 0;
    g_bb_count = 0;
    g_bound_swap = nullptr;
}

bool ensure_dx12_buffers(IDXGISwapChain* swap, IDXGISwapChain3* sc3) {
    DXGI_SWAP_CHAIN_DESC1 d1{};
    if (FAILED(sc3->GetDesc1(&d1))) {
        return false;
    }
    UINT count = d1.BufferCount > kDx12Frames ? kDx12Frames : d1.BufferCount;
    if (count == 0) {
        return false;
    }
    if (g_bound_swap == swap && g_bb[0] != nullptr && g_bb_w == d1.Width &&
        g_bb_h == d1.Height && g_bb_count == count &&
        g_bb_format == d1.Format) {
        return true;
    }
    if (g_bb[0] != nullptr) {
        if (g_bound_swap != swap) {
            dbg("swapchain object %p -> %p", g_bound_swap, swap);
        } else {
            dbg("swapchain resize %ux%u fmt %d -> %ux%u fmt %d", g_bb_w, g_bb_h,
                static_cast<int>(g_bb_format), d1.Width, d1.Height,
                static_cast<int>(d1.Format));
        }
        drop_dx12_buffers();
    }
    g_bound_swap = swap;
    g_bb_count = count;
    g_bb_format = d1.Format;
    g_bb_w = d1.Width;
    g_bb_h = d1.Height;
    D3D12_CPU_DESCRIPTOR_HANDLE cpu =
        g_rtv_heap->GetCPUDescriptorHandleForHeapStart();
    for (UINT i = 0; i < g_bb_count; ++i) {
        if (FAILED(sc3->GetBuffer(i, IID_PPV_ARGS(&g_bb[i])))) {
            dbg("GetBuffer(%u) failed", i);
            drop_dx12_buffers();
            g_bound_swap = nullptr;
            return false;
        }
        g_d3d12->CreateRenderTargetView(g_bb[i], nullptr, cpu);
        g_rtv[i] = cpu;
        cpu.ptr += g_rtv_stride;
    }
    return true;
}

void srv_alloc(ImGui_ImplDX12_InitInfo*,
               D3D12_CPU_DESCRIPTOR_HANDLE* cpu,
               D3D12_GPU_DESCRIPTOR_HANDLE* gpu) {
    *cpu = g_srv_heap->GetCPUDescriptorHandleForHeapStart();
    *gpu = g_srv_heap->GetGPUDescriptorHandleForHeapStart();
}

void srv_free(ImGui_ImplDX12_InitInfo*,
              D3D12_CPU_DESCRIPTOR_HANDLE,
              D3D12_GPU_DESCRIPTOR_HANDLE) {}

bool init_dx12(IDXGISwapChain* swap) {
    if (g_queue == nullptr) {
        return false;
    }
    ID3D12Device* device = nullptr;
    if (FAILED(swap->GetDevice(IID_PPV_ARGS(&device))) || device == nullptr) {
        dbg("GetDevice ID3D12Device failed");
        return false;
    }
    IDXGISwapChain3* sc3 = nullptr;
    if (FAILED(swap->QueryInterface(IID_PPV_ARGS(&sc3))) || sc3 == nullptr) {
        dbg("QI IDXGISwapChain3 failed");
        device->Release();
        return false;
    }

    g_d3d12 = device;
    g_rtv_stride = device->GetDescriptorHandleIncrementSize(
        D3D12_DESCRIPTOR_HEAP_TYPE_RTV);

    D3D12_DESCRIPTOR_HEAP_DESC rtv_desc{};
    rtv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_RTV;
    rtv_desc.NumDescriptors = kDx12Frames;
    if (FAILED(device->CreateDescriptorHeap(&rtv_desc,
                                            IID_PPV_ARGS(&g_rtv_heap)))) {
        sc3->Release();
        return false;
    }
    D3D12_DESCRIPTOR_HEAP_DESC srv_desc{};
    srv_desc.Type = D3D12_DESCRIPTOR_HEAP_TYPE_CBV_SRV_UAV;
    srv_desc.NumDescriptors = 1;
    srv_desc.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE;
    if (FAILED(device->CreateDescriptorHeap(&srv_desc,
                                            IID_PPV_ARGS(&g_srv_heap)))) {
        sc3->Release();
        return false;
    }
    for (UINT i = 0; i < kDx12Frames; ++i) {
        if (FAILED(device->CreateCommandAllocator(
                D3D12_COMMAND_LIST_TYPE_DIRECT, IID_PPV_ARGS(&g_alloc[i])))) {
            sc3->Release();
            return false;
        }
        if (FAILED(device->CreateCommandList(
                0, D3D12_COMMAND_LIST_TYPE_DIRECT, g_alloc[i], nullptr,
                IID_PPV_ARGS(&g_cmd[i])))) {
            sc3->Release();
            return false;
        }
        g_cmd[i]->Close();
    }
    if (FAILED(device->CreateFence(0, D3D12_FENCE_FLAG_NONE,
                                   IID_PPV_ARGS(&g_fence)))) {
        sc3->Release();
        return false;
    }
    g_fence_event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!ensure_dx12_buffers(swap, sc3)) {
        sc3->Release();
        return false;
    }

    ImGui_ImplDX12_InitInfo info{};
    info.Device = device;
    info.CommandQueue = g_queue;
    info.NumFramesInFlight = static_cast<int>(kDx12Frames);
    info.RTVFormat = g_bb_format;
    info.SrvDescriptorHeap = g_srv_heap;
    info.SrvDescriptorAllocFn = &srv_alloc;
    info.SrvDescriptorFreeFn = &srv_free;
    if (!ImGui_ImplDX12_Init(&info)) {
        dbg("ImGui_ImplDX12_Init failed");
        sc3->Release();
        return false;
    }
    sc3->Release();
    g_api = Api::Dx12;
    dbg("imgui dx12 init ok, buffers=%u format=%d size=%ux%u", g_bb_count,
        static_cast<int>(g_bb_format), g_bb_w, g_bb_h);
    return true;
}

bool init_dx11(IDXGISwapChain* swap) {
    ID3D11Device* device = nullptr;
    if (FAILED(swap->GetDevice(IID_PPV_ARGS(&device))) || device == nullptr) {
        return false;
    }
    ID3D11DeviceContext* context = nullptr;
    device->GetImmediateContext(&context);
    if (context == nullptr) {
        device->Release();
        return false;
    }
    g_d3d11 = device;
    g_d3d11_ctx = context;
    ImGui_ImplDX11_Init(device, context);
    g_api = Api::Dx11;
    dbg("imgui dx11 init ok");
    return true;
}

bool init_imgui(IDXGISwapChain* swap) {
    HWND hwnd = hwnd_from_swap(swap);
    if (hwnd == nullptr) {
        dbg("no swapchain OutputWindow / POEWindowClass hwnd");
        return false;
    }
    g_hwnd = hwnd;

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::StyleColorsDark();
    poe::ui::install_settings(g_sim, g_view);
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    ImGui_ImplWin32_Init(hwnd);

    ID3D12Device* d12 = nullptr;
    const bool is_dx12 =
        SUCCEEDED(swap->GetDevice(IID_PPV_ARGS(&d12))) && d12 != nullptr;
    if (d12 != nullptr) {
        d12->Release();
    }
    bool ok = false;
    if (is_dx12) {
        ok = init_dx12(swap);
    } else {
        ok = init_dx11(swap);
    }
    if (!ok) {
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        return false;
    }

    SetLastError(0);
    const auto prev = SetWindowLongPtrW(
        hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&overlay_wndproc));
    if (prev == 0 && GetLastError() != 0) {
        dbg("GWLP_WNDPROC failed (%lu)", GetLastError());
    } else {
        orig_wndproc = reinterpret_cast<WNDPROC>(prev);
        dbg("subclass hwnd=%p ours=%p prev=%p", hwnd, overlay_wndproc,
            orig_wndproc);
    }

    g_imgui = true;
    return true;
}

void render_dx12(IDXGISwapChain* swap) {
    IDXGISwapChain3* sc3 = nullptr;
    if (FAILED(swap->QueryInterface(IID_PPV_ARGS(&sc3))) || sc3 == nullptr) {
        return;
    }
    if (!ensure_dx12_buffers(swap, sc3)) {
        sc3->Release();
        return;
    }
    const UINT frame = sc3->GetCurrentBackBufferIndex();
    if (frame >= g_bb_count) {
        sc3->Release();
        return;
    }
    // Skip this frame when the allocator or the ImGui buffer we would reuse
    // is still on the GPU. Waiting here stalls Present and drops FPS.
    const UINT imgui_slot = g_imgui_slot % kDx12Frames;
    if (g_fence == nullptr || g_cmd[frame] == nullptr ||
        g_alloc[frame] == nullptr) {
        sc3->Release();
        return;
    }
    const UINT64 done = g_fence->GetCompletedValue();
    if (done < g_frame_fence[frame] || done < g_imgui_fence[imgui_slot]) {
        sc3->Release();
        return;
    }
    HRESULT hr = g_alloc[frame]->Reset();
    if (FAILED(hr)) {
        dbg("allocator Reset failed 0x%08lX", static_cast<unsigned long>(hr));
        sc3->Release();
        return;
    }
    auto* cmd = g_cmd[frame];
    hr = cmd->Reset(g_alloc[frame], nullptr);
    if (FAILED(hr)) {
        dbg("cmd Reset failed 0x%08lX", static_cast<unsigned long>(hr));
        sc3->Release();
        return;
    }
    g_open_cmd = cmd;

    D3D12_RESOURCE_BARRIER to_rt{};
    to_rt.Type = D3D12_RESOURCE_BARRIER_TYPE_TRANSITION;
    to_rt.Transition.pResource = g_bb[frame];
    to_rt.Transition.StateBefore = D3D12_RESOURCE_STATE_PRESENT;
    to_rt.Transition.StateAfter = D3D12_RESOURCE_STATE_RENDER_TARGET;
    to_rt.Transition.Subresource = D3D12_RESOURCE_BARRIER_ALL_SUBRESOURCES;
    cmd->ResourceBarrier(1, &to_rt);
    cmd->OMSetRenderTargets(1, &g_rtv[frame], FALSE, nullptr);
    cmd->SetDescriptorHeaps(1, &g_srv_heap);
    ImGui_ImplDX12_RenderDrawData(ImGui::GetDrawData(), cmd);
    g_imgui_slot++;

    D3D12_RESOURCE_BARRIER to_present = to_rt;
    to_present.Transition.StateBefore = D3D12_RESOURCE_STATE_RENDER_TARGET;
    to_present.Transition.StateAfter = D3D12_RESOURCE_STATE_PRESENT;
    cmd->ResourceBarrier(1, &to_present);
    hr = cmd->Close();
    g_open_cmd = nullptr;
    if (FAILED(hr)) {
        dbg("cmd Close failed 0x%08lX", static_cast<unsigned long>(hr));
        sc3->Release();
        return;
    }
    ID3D12CommandList* lists[] = {cmd};
    g_queue->ExecuteCommandLists(1, lists);
    const UINT64 value = ++g_fence_val;
    if (SUCCEEDED(g_queue->Signal(g_fence, value))) {
        g_frame_fence[frame] = value;
        g_imgui_fence[imgui_slot] = value;
        g_submitted_fence = value;
    }
    sc3->Release();
}

void draw_overlay(IDXGISwapChain* swap) {
    DXGI_SWAP_CHAIN_DESC1 d1{};
    const bool have_d1 = swap_desc1(swap, &d1);
    if (have_d1 && (d1.Width < 64 || d1.Height < 64)) {
        return;
    }
    // Present and Present1 are both hooked, and one often calls the other.
    // Drawing twice in the same frame doubles the GPU submit.
    static IDXGISwapChain* drawn_swap = nullptr;
    static LARGE_INTEGER drawn_at{};
    LARGE_INTEGER now{};
    LARGE_INTEGER freq{};
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&freq);
    const LONGLONG min_gap = freq.QuadPart / 1000;
    if (drawn_swap == swap && now.QuadPart - drawn_at.QuadPart < min_gap) {
        return;
    }
    drawn_swap = swap;
    drawn_at = now;

    ensure_queue(swap);

    if (!g_imgui) {
        ID3D12Device* d12 = nullptr;
        const bool dx12 =
            SUCCEEDED(swap->GetDevice(IID_PPV_ARGS(&d12))) && d12 != nullptr;
        if (d12 != nullptr) {
            d12->Release();
        }
        if (dx12 && g_queue == nullptr) {
            return;
        }
        if (!init_imgui(swap)) {
            return;
        }
    }

    if (g_api == Api::Dx12) {
        ImGui_ImplDX12_NewFrame();
    } else {
        ImGui_ImplDX11_NewFrame();
    }
    ImGui_ImplWin32_NewFrame();
    if (have_d1 && d1.Width > 0 && d1.Height > 0) {
        ImGui::GetIO().DisplaySize =
            ImVec2(static_cast<float>(d1.Width), static_cast<float>(d1.Height));
    }
    ImGui::NewFrame();

    if (ImGui::IsKeyPressed(ImGuiKey_F9, false)) {
        g_sim.toggle_auto_play();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F10, false)) {
        g_view.panel = !g_view.panel;
        poe::ui::mark_settings_dirty();
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F11, false)) {
        auto& map = g_view.map_opts;
        if (ImGui::GetIO().KeyShift) {
            map.layout = map.layout == poe::ui::MapLayout::Window
                             ? poe::ui::MapLayout::Overlay
                             : poe::ui::MapLayout::Window;
            g_view.map = true;
        } else {
            g_view.map = !g_view.map;
        }
        poe::ui::mark_settings_dirty();
    }

    const auto snap = g_sim.snapshot();
    const auto live = g_view.world || g_view.cell_grid || g_view.map
                          ? g_sim.live_view()
                          : std::nullopt;
    if (g_view.world || g_view.cell_grid) {
        poe::ui::draw_world(*snap, g_view, live);
    }
    if (g_view.panel) {
        poe::ui::draw_panel(*snap, g_sim, g_view);
    }
    if (g_view.map) {
        poe::ui::draw_map(*snap, g_sim, g_view, live);
    }
    ImGui::Render();

    if (ImGui::GetDrawData()->CmdListsCount == 0) {
        return;
    }
    if (g_api == Api::Dx12) {
        render_dx12(swap);
    } else if (g_api == Api::Dx11 && bind_d3d11(swap)) {
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    }
}

// Present waits for the overlay: a slow draw is a frame dip. Logged at most
// once a second.
void draw_overlay_timed(IDXGISwapChain* swap) {
    constexpr double kSlowDrawMs = 3.0;
    static LARGE_INTEGER logged_at{};
    LARGE_INTEGER freq{};
    LARGE_INTEGER from{};
    LARGE_INTEGER to{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&from);
    draw_overlay(swap);
    QueryPerformanceCounter(&to);
    const double took = 1000.0 * static_cast<double>(to.QuadPart - from.QuadPart) /
                        static_cast<double>(freq.QuadPart);
    if (took >= kSlowDrawMs && to.QuadPart - logged_at.QuadPart >= freq.QuadPart) {
        logged_at = to;
        dbg("perf: overlay draw %.1f ms", took);
    }
}

void draw_overlay_seh(IDXGISwapChain* swap, UINT flags) {
    if (g_unloading.load() || (flags & DXGI_PRESENT_TEST) != 0 || !g_cs_ready) {
        return;
    }
    if (!TryEnterCriticalSection(&g_gpu_cs)) {
        return;
    }
    if (g_drawing.exchange(true)) {
        LeaveCriticalSection(&g_gpu_cs);
        return;
    }
    __try {
        draw_overlay_timed(swap);
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        dbg("overlay raised 0x%08lX", GetExceptionCode());
        __try {
            if (g_open_cmd != nullptr) {
                g_open_cmd->Close();
                g_open_cmd = nullptr;
            }
        } __except (EXCEPTION_EXECUTE_HANDLER) {
        }
        release_drawn_buffers();
    }
    g_drawing.store(false);
    LeaveCriticalSection(&g_gpu_cs);
}

thread_local int g_present_depth = 0;

struct PresentScope {
    bool entered = false;
    bool draw = false;

    explicit PresentScope(UINT flags) {
        if (!g_unloading.load() && (flags & DXGI_PRESENT_TEST) == 0) {
            entered = true;
            draw = g_present_depth++ == 0;
        }
    }

    ~PresentScope() {
        if (entered && g_present_depth > 0) {
            --g_present_depth;
        }
    }

    PresentScope(const PresentScope&) = delete;
    PresentScope& operator=(const PresentScope&) = delete;
};

template <int N>
HRESULT STDMETHODCALLTYPE hk_present(IDXGISwapChain* swap, UINT sync, UINT flags) {
    PresentScope scope(flags);
    if (scope.draw) {
        draw_overlay_seh(swap, flags);
    }
    return orig_present[N](swap, sync, flags);
}

template <int N>
HRESULT STDMETHODCALLTYPE hk_present1(IDXGISwapChain1* swap, UINT sync, UINT flags,
                                      const DXGI_PRESENT_PARAMETERS* params) {
    PresentScope scope(flags);
    if (scope.draw) {
        draw_overlay_seh(swap, flags);
    }
    return orig_present1[N](swap, sync, flags, params);
}

void hook_present_on_swap(IDXGISwapChain* swap, IDXGISwapChain1* sc1,
                          const char* api) {
    char name[32];
    std::snprintf(name, sizeof(name), "%s Present", api);
    hook_slot(*reinterpret_cast<void***>(swap), kPresentIndex, orig_present,
              &hk_present<0>, &hk_present<1>, name);
    std::snprintf(name, sizeof(name), "%s Present1", api);
    hook_slot(*reinterpret_cast<void***>(sc1), kPresent1Index, orig_present1,
              &hk_present1<0>, &hk_present1<1>, name);
    hook_resize_on_swap(swap);
}

HWND make_dummy_hwnd() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"poe-overlay-dx";
    RegisterClassExW(&wc);
    return CreateWindowExW(0, wc.lpszClassName, L"", WS_POPUP, 0, 0, 2, 2,
                           nullptr, nullptr, wc.hInstance, nullptr);
}

bool hook_d3d11_dummy(HWND dummy) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = dummy;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

    ID3D11Device* device = nullptr;
    ID3D11DeviceContext* context = nullptr;
    IDXGISwapChain* swap = nullptr;
    D3D_FEATURE_LEVEL level{};
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0};
    if (FAILED(D3D11CreateDeviceAndSwapChain(
            nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 1,
            D3D11_SDK_VERSION, &sd, &swap, &device, &level, &context))) {
        dbg("d3d11 dummy swapchain failed");
        return false;
    }
    IDXGISwapChain1* sc1 = nullptr;
    if (SUCCEEDED(swap->QueryInterface(IID_PPV_ARGS(&sc1))) && sc1 != nullptr) {
        hook_present_on_swap(swap, sc1, "d3d11");
        sc1->Release();
    }
    context->Release();
    device->Release();
    swap->Release();
    return claimed(reinterpret_cast<void**>(&orig_present[0]));
}

bool hook_d3d12_dummy(HWND dummy) {
    ID3D12Device* device = nullptr;
    if (FAILED(D3D12CreateDevice(nullptr, D3D_FEATURE_LEVEL_11_0,
                                 IID_PPV_ARGS(&device)))) {
        dbg("D3D12CreateDevice dummy failed");
        return false;
    }
    D3D12_COMMAND_QUEUE_DESC qd{};
    qd.Type = D3D12_COMMAND_LIST_TYPE_DIRECT;
    ID3D12CommandQueue* queue = nullptr;
    if (FAILED(device->CreateCommandQueue(&qd, IID_PPV_ARGS(&queue)))) {
        device->Release();
        return false;
    }
    IDXGIFactory4* factory = nullptr;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&factory)))) {
        queue->Release();
        device->Release();
        return false;
    }
    DXGI_SWAP_CHAIN_DESC1 sd{};
    sd.BufferCount = 2;
    sd.Width = 2;
    sd.Height = 2;
    sd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD;
    sd.SampleDesc.Count = 1;
    IDXGISwapChain1* sc1 = nullptr;
    if (FAILED(factory->CreateSwapChainForHwnd(queue, dummy, &sd, nullptr,
                                               nullptr, &sc1))) {
        dbg("d3d12 CreateSwapChainForHwnd dummy failed");
        factory->Release();
        queue->Release();
        device->Release();
        return false;
    }
    IDXGISwapChain4* sc4 = nullptr;
    sc1->QueryInterface(IID_PPV_ARGS(&sc4));
    IDXGISwapChain* hooked =
        sc4 != nullptr ? static_cast<IDXGISwapChain*>(sc4) : sc1;
    hook_present_on_swap(hooked, sc1, "d3d12");
    learn_queue_offset(hooked, queue);
    if (sc4 != nullptr) {
        sc4->Release();
    }
    sc1->Release();
    factory->Release();
    queue->Release();
    device->Release();
    return claimed(reinterpret_cast<void**>(&orig_present[0]));
}

// The AOB scans, until everything is found, then the Area_Tick hook that
// runs the Sim.
void scan_loop() {
    dbg("scanner start");
    while (g_scan_run.load() && !g_unloading.load()) {
        if (!g_sim.ready()) {
            g_sim.scan();
        } else if (hook_area_tick(g_game)) {
            break;
        }
        Sleep(g_sim.ready() ? 50 : 1000);
    }
    dbg("scanner exit");
}

}  // namespace

bool prepare_overlay() {
    // Its debug lines wait for the event log, which opens at start.
    struct Buffered {
        Buffered() { g_dbg_sink.store(&buffer_prepare_line, std::memory_order_release); }
        ~Buffered() { g_dbg_sink.store(nullptr, std::memory_order_release); }
    } buffered;
    const auto from = std::chrono::steady_clock::now();
    if (!g_game.init()) {
        dbg("game image unreadable");
        return false;
    }
    if (!g_cs_ready) {
        InitializeCriticalSection(&g_gpu_cs);
        g_cs_ready = true;
    }
    HWND dummy = make_dummy_hwnd();
    if (dummy == nullptr) {
        dbg("dummy hwnd failed");
        return false;
    }
    g_planned.clear();
    const bool dx11 = hook_d3d11_dummy(dummy);
    const bool dx12 = hook_d3d12_dummy(dummy);
    DestroyWindow(dummy);
    UnregisterClassW(L"poe-overlay-dx", GetModuleHandleW(nullptr));
    if (!dx11 && !dx12) {
        dbg("no Present to hook");
        return false;
    }
    g_sim.scan();
    if (g_sim.ready()) {
        hook_area_tick(g_game);
    }
    {
        // What was learned of movement before: the last uses in the event log.
        const auto moves_from = std::chrono::steady_clock::now();
        auto lines = poe::recent_events(poe::default_event_dir(), {"travel", "blink"},
                                        kSeedMoves, kSeedBytes);
        dbg("%zu movement records from the event log in %.0f ms", lines.size(),
            std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() -
                                                     moves_from)
                .count());
        g_sim.seed_moves(std::move(lines));
    }
    g_prepare_ms = std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - from)
                       .count();
    g_prepared = true;
    report(Status::Prepared);
    return true;
}

bool start_overlay() {
    if (g_started || !g_prepared) {
        return false;
    }
    const auto from = std::chrono::steady_clock::now();
    g_events.start(poe::default_event_dir(), poe::LogProcess::current());
    for (const auto& line : std::exchange(g_prepare_lines, {})) {
        dbg("prepare: %s", line.c_str());
    }
    const auto log_ms =
        std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - from).count();
    dbg("start pid=%lu vulkan=%d d3d12=%d steamov=%d", GetCurrentProcessId(),
        GetModuleHandleW(L"vulkan-1.dll") != nullptr, GetModuleHandleW(L"d3d12.dll") != nullptr,
        GetModuleHandleW(L"GameOverlayRenderer64.dll") != nullptr);
    const MH_STATUS mh = MH_Initialize();
    if (mh != MH_OK && mh != MH_ERROR_ALREADY_INITIALIZED) {
        dbg("MH_Initialize failed (%d)", static_cast<int>(mh));
        report(Status::Failed, "MH_Initialize failed");
        return false;
    }
    g_mh = true;
    g_unloading.store(false);
    g_started = true;
    for (const auto& h : g_planned) {
        if (!create_hook(h)) {
            report(Status::Failed, "a hook could not be created");
            return false;
        }
    }
    if (MH_EnableHook(MH_ALL_HOOKS) != MH_OK) {
        dbg("MH_EnableHook failed");
        report(Status::Failed, "MH_EnableHook failed");
        return false;
    }
    dbg("hooks enabled (prepared in %.0f ms; started in %.0f ms, the event log %.0f ms)",
        g_prepare_ms,
        std::chrono::duration<float, std::milli>(std::chrono::steady_clock::now() - from).count(),
        log_ms);
    if (g_area_tick_hooked.load()) {
        report(Status::Hooked);
        return true;
    }
    report(Status::Scanning);
    g_scan_run.store(true);
    g_scan_thread = std::thread(scan_loop);
    return true;
}

void uninstall_overlay() {
    if (g_started) {
        dbg("uninstall");
    }
    g_unloading.store(true);
    g_scan_run.store(false);
    if (g_scan_thread.joinable()) {
        g_scan_thread.join();
    }
    if (g_cs_ready) {
        EnterCriticalSection(&g_gpu_cs);
    }
    // A draw or a tick in flight finishes (the next one sees g_unloading).
    for (int i = 0; i < 1000 && (g_drawing.load() || g_in_sim_tick.load()); ++i) {
        Sleep(1);
    }

    if (g_mh) {
        MH_DisableHook(MH_ALL_HOOKS);
        MH_Uninitialize();
        g_mh = false;
    }
    std::fill(std::begin(orig_present), std::end(orig_present), nullptr);
    std::fill(std::begin(orig_present1), std::end(orig_present1), nullptr);
    std::fill(std::begin(orig_resize), std::end(orig_resize), nullptr);
    std::fill(std::begin(orig_resize1), std::end(orig_resize1), nullptr);
    orig_area_tick = nullptr;
    g_area_tick_hooked.store(false);
    g_planned.clear();
    g_started = false;
    g_prepared = false;

    if (g_hwnd != nullptr && orig_wndproc != nullptr && IsWindow(g_hwnd)) {
        SetWindowLongPtrW(g_hwnd, GWLP_WNDPROC,
                          reinterpret_cast<LONG_PTR>(orig_wndproc));
    }
    orig_wndproc = nullptr;
    g_hwnd = nullptr;
    // No tick or window message reaches the log any more.
    g_events.stop();

    if (g_imgui) {
        if (g_api == Api::Dx12) {
            ImGui_ImplDX12_Shutdown();
        } else if (g_api == Api::Dx11) {
            ImGui_ImplDX11_Shutdown();
        }
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        g_imgui = false;
    }

    drop_d3d11_rtv();
    drop(g_d3d11_ctx);
    drop(g_d3d11);

    drop_dx12_buffers();
    for (auto& alloc : g_alloc) {
        drop(alloc);
    }
    for (auto& cmd : g_cmd) {
        drop(cmd);
    }
    g_open_cmd = nullptr;
    drop(g_fence);
    drop(g_rtv_heap);
    drop(g_srv_heap);
    drop(g_queue);
    drop(g_d3d12);
    if (g_fence_event != nullptr) {
        CloseHandle(g_fence_event);
        g_fence_event = nullptr;
    }

    g_api = Api::None;
    g_queue_search_swap = nullptr;
    g_bound_swap = nullptr;
    g_queue_off = 0;
    g_inner_sc_off = 0;
    g_bb_w = 0;
    g_bb_h = 0;

    if (g_cs_ready) {
        LeaveCriticalSection(&g_gpu_cs);
        DeleteCriticalSection(&g_gpu_cs);
        g_cs_ready = false;
    }
    dbg("uninstalled");
}

}  // namespace poe::overlay
