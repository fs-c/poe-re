#include "parts.hpp"

#include "base/event_log.hpp"
#include "host/overlay.hpp"

#include <d3d12.h>

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_dx12.h"
#include "imgui_impl_win32.h"

#include <cstdio>

namespace poe::overlay {
namespace {

using PresentFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT);
using Present1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain1*, UINT, UINT,
                                               const DXGI_PRESENT_PARAMETERS*);
using ResizeBuffersFn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain*, UINT, UINT, UINT,
                                                    DXGI_FORMAT, UINT);
using ResizeBuffers1Fn = HRESULT(STDMETHODCALLTYPE*)(IDXGISwapChain3*, UINT, UINT, UINT,
                                                     DXGI_FORMAT, UINT, const UINT*,
                                                     IUnknown* const*);

constexpr UINT kPresentIndex = 8;
constexpr UINT kPresent1Index = 22;
constexpr UINT kResizeBuffersIndex = 13;
constexpr UINT kResizeBuffers1Index = 39;

constexpr wchar_t kDummyClass[] = L"poe-overlay-dx";

// Two trampolines per method: the D3D11 and D3D12 dummy swapchains can have
// different vtables. Index 0 is the one hooked first.
PresentFn orig_present[2]{};
Present1Fn orig_present1[2]{};
ResizeBuffersFn orig_resize[2]{};
ResizeBuffers1Fn orig_resize1[2]{};

enum class Api { None, Dx11, Dx12 };
Api g_api = Api::None;

// Present thread and window thread, under the ImGui lock.
bool g_imgui = false;
// The frame is being drawn (Present and Present1 call each other).
std::atomic<bool> g_drawing{false};
// The buffers drawn into: a frame and a resize do not overlap.
CRITICAL_SECTION g_gpu_cs{};
CRITICAL_SECTION g_imgui_cs{};
bool g_locks = false;

bool swap_desc1(IDXGISwapChain* swap, DXGI_SWAP_CHAIN_DESC1* out) {
    IDXGISwapChain1* s1 = nullptr;
    if (FAILED(swap->QueryInterface(IID_PPV_ARGS(&s1))) || s1 == nullptr) {
        return false;
    }
    const HRESULT hr = s1->GetDesc1(out);
    s1->Release();
    return SUCCEEDED(hr);
}

bool is_dx12(IDXGISwapChain* swap) {
    ID3D12Device* d12 = nullptr;
    const bool dx12 = SUCCEEDED(swap->GetDevice(IID_PPV_ARGS(&d12))) && d12 != nullptr;
    if (d12 != nullptr) {
        d12->Release();
    }
    return dx12;
}

// The window the swapchain presents to; none for one that presents to no
// window (a composition swapchain): not the game's, not drawn on.
HWND output_window(IDXGISwapChain* swap) {
    DXGI_SWAP_CHAIN_DESC d{};
    if (SUCCEEDED(swap->GetDesc(&d)) && d.OutputWindow != nullptr && IsWindow(d.OutputWindow)) {
        return d.OutputWindow;
    }
    return nullptr;
}

// ImGui up on the swapchain's window, drawn by its API, the window
// subclassed. Under the ImGui lock.
bool init_imgui(IDXGISwapChain* swap, HWND hwnd) {
    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::StyleColorsDark();
    poe::ui::install_settings(g_sim, g_view);
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NoMouseCursorChange;
    ImGui_ImplWin32_Init(hwnd);

    const bool ok = is_dx12(swap) ? dx12_init(swap) : dx11_init(swap);
    if (ok) {
        g_api = is_dx12(swap) ? Api::Dx12 : Api::Dx11;
    }
    if (!ok || !input_subclass(hwnd)) {
        if (ok) {
            if (g_api == Api::Dx12) {
                dx12_shutdown();
            } else {
                dx11_shutdown();
            }
            g_api = Api::None;
        }
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        return false;
    }
    g_hwnd.store(hwnd);
    g_imgui = true;
    return true;
}

void draw_frame(IDXGISwapChain* swap) {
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

    if (!g_imgui) {
        static bool failed = false;
        if (failed) {
            return;
        }
        const HWND hwnd = output_window(swap);
        if (hwnd == nullptr) {
            static IDXGISwapChain* logged = nullptr;
            if (logged != swap) {
                logged = swap;
                auto e = host_event("no_window", false);
                e.hex("swapchain", reinterpret_cast<std::uintptr_t>(swap));
                events().write(std::move(e));
            }
            return;
        }
        if (is_dx12(swap) && !dx12_queue(swap)) {
            return;
        }
        if (!init_imgui(swap, hwnd)) {
            // Each of its steps logs; it is not tried again on every frame.
            failed = true;
            report(Status::Failed, "ImGui could not be set up on the game's swapchain");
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
    }
    if (ImGui::IsKeyPressed(ImGuiKey_F11, false)) {
        auto& map = g_view.map_opts;
        if (ImGui::GetIO().KeyShift) {
            map.layout = map.layout == poe::ui::MapLayout::Window ? poe::ui::MapLayout::Overlay
                                                                  : poe::ui::MapLayout::Window;
            g_view.map = true;
        } else {
            g_view.map = !g_view.map;
        }
    }

    const auto snap = g_sim.snapshot();
    const auto live =
        g_view.world || g_view.cell_grid || g_view.map ? g_sim.live_view() : std::nullopt;
    if (g_view.world || g_view.cell_grid) {
        poe::ui::draw_world(*snap, g_view, live);
    }
    if (g_view.panel) {
        poe::ui::draw_panel(*snap, g_sim, g_view);
    }
    if (g_view.map) {
        poe::ui::draw_map(*snap, g_sim, g_view, live);
    }
    poe::ui::save_settings_when_changed();
    ImGui::Render();

    if (ImGui::GetDrawData()->CmdListsCount == 0) {
        return;
    }
    if (g_api == Api::Dx12) {
        dx12_render(swap);
    } else if (g_api == Api::Dx11) {
        dx11_render(swap);
    }
}

// Present waits for the overlay: a slow draw is a frame dip. Logged at most
// once a second.
void draw_frame_timed(IDXGISwapChain* swap) {
    constexpr double kSlowDrawMs = 3.0;
    static LARGE_INTEGER logged_at{};
    LARGE_INTEGER freq{};
    LARGE_INTEGER from{};
    LARGE_INTEGER to{};
    QueryPerformanceFrequency(&freq);
    QueryPerformanceCounter(&from);
    draw_frame(swap);
    QueryPerformanceCounter(&to);
    const double took = 1000.0 * static_cast<double>(to.QuadPart - from.QuadPart) /
                        static_cast<double>(freq.QuadPart);
    if (took >= kSlowDrawMs && to.QuadPart - logged_at.QuadPart >= freq.QuadPart) {
        logged_at = to;
        auto e = events().event("perf");
        e.add("what", "draw").add("ms", took);
        events().write(std::move(e));
    }
}

void release_drawn_buffers() {
    dx12_drop_buffers();
    dx11_drop_buffers();
}

void after_draw_fault_seh() {
    __try {
        dx12_after_fault();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
    }
}

// True when the frame raised (its code in `code`).
bool draw_seh(IDXGISwapChain* swap, DWORD* code) {
    __try {
        draw_frame_timed(swap);
        return false;
    } __except (*code = GetExceptionCode(), EXCEPTION_EXECUTE_HANDLER) {
        return true;
    }
}

// The frame, a probe: a fault in it is logged and its buffers let go, not
// recorded as a crash. The locks are taken and left here, outside the __try:
// a fault does not unwind C++ objects.
void draw_overlay(IDXGISwapChain* swap, UINT flags) {
    if (g_unloading.load() || (flags & DXGI_PRESENT_TEST) != 0 || !g_locks) {
        return;
    }
    if (!TryEnterCriticalSection(&g_gpu_cs)) {
        return;
    }
    if (g_drawing.exchange(true)) {
        LeaveCriticalSection(&g_gpu_cs);
        return;
    }
    imgui_lock_enter();
    DWORD code = 0;
    crash_probe_enter();
    const bool raised = draw_seh(swap, &code);
    if (raised) {
        after_draw_fault_seh();
    }
    crash_probe_leave();
    imgui_lock_leave();
    if (raised) {
        auto e = host_event("draw_raised", false);
        e.hex("code", static_cast<std::uint32_t>(code));
        events().write(std::move(e));
        release_drawn_buffers();
    }
    g_drawing.store(false);
    LeaveCriticalSection(&g_gpu_cs);
}

thread_local int g_present_depth = 0;

// The outermost Present of a thread draws (Present and Present1 call each
// other).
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
    HookScope in_hook;
    PresentScope scope(flags);
    if (scope.draw) {
        draw_overlay(swap, flags);
    }
    GameCallScope game;
    return orig_present[N](swap, sync, flags);
}

template <int N>
HRESULT STDMETHODCALLTYPE hk_present1(IDXGISwapChain1* swap, UINT sync, UINT flags,
                                      const DXGI_PRESENT_PARAMETERS* params) {
    HookScope in_hook;
    PresentScope scope(flags);
    if (scope.draw) {
        draw_overlay(swap, flags);
    }
    GameCallScope game;
    return orig_present1[N](swap, sync, flags, params);
}

// Out of resize_seh: its __try frame cannot hold the event.
void log_resize_raised(const char* name, DWORD code) {
    auto e = host_event("resize_raised", false);
    e.add("call", name).hex("code", static_cast<std::uint32_t>(code));
    events().write(std::move(e));
}

template <typename Call>
HRESULT resize_seh(const char* name, Call& call) {
    __try {
        return call();
    } __except (EXCEPTION_EXECUTE_HANDLER) {
        log_resize_raised(name, GetExceptionCode());
        return E_FAIL;
    }
}

// ResizeBuffers(1): the buffers drawn into are released first, under the GPU
// lock so a frame is not drawn meanwhile. The game's call is a probe.
template <typename Call>
HRESULT run_resize(const char* name, Call&& call) {
    if (!g_locks || g_unloading.load()) {
        GameCallScope game;
        return call();
    }
    auto e = host_event("resize");
    e.add("call", name);
    events().write(std::move(e));
    EnterCriticalSection(&g_gpu_cs);
    release_drawn_buffers();
    crash_probe_enter();
    const HRESULT hr = resize_seh(name, call);
    crash_probe_leave();
    LeaveCriticalSection(&g_gpu_cs);
    return hr;
}

template <int N>
HRESULT STDMETHODCALLTYPE hk_resize(IDXGISwapChain* swap, UINT count, UINT w, UINT h,
                                    DXGI_FORMAT fmt, UINT flags) {
    HookScope in_hook;
    return run_resize("ResizeBuffers",
                      [&] { return orig_resize[N](swap, count, w, h, fmt, flags); });
}

template <int N>
HRESULT STDMETHODCALLTYPE hk_resize1(IDXGISwapChain3* swap, UINT count, UINT w, UINT h,
                                     DXGI_FORMAT fmt, UINT flags, const UINT* masks,
                                     IUnknown* const* queues) {
    HookScope in_hook;
    return run_resize("ResizeBuffers1", [&] {
        return orig_resize1[N](swap, count, w, h, fmt, flags, masks, queues);
    });
}

void hook_resize_on_swap(IDXGISwapChain* swap) {
    hook_slot(*reinterpret_cast<void***>(swap), kResizeBuffersIndex, orig_resize, &hk_resize<0>,
              &hk_resize<1>, "ResizeBuffers");
    IDXGISwapChain3* sc3 = nullptr;
    if (SUCCEEDED(swap->QueryInterface(IID_PPV_ARGS(&sc3))) && sc3 != nullptr) {
        hook_slot(*reinterpret_cast<void***>(sc3), kResizeBuffers1Index, orig_resize1,
                  &hk_resize1<0>, &hk_resize1<1>, "ResizeBuffers1");
        sc3->Release();
    }
}

HWND make_dummy_hwnd() {
    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = DefWindowProcW;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = kDummyClass;
    RegisterClassExW(&wc);
    return CreateWindowExW(0, wc.lpszClassName, L"", WS_POPUP, 0, 0, 2, 2, nullptr, nullptr,
                           wc.hInstance, nullptr);
}

}  // namespace

void present_prepare() {
    if (!g_locks) {
        InitializeCriticalSection(&g_gpu_cs);
        InitializeCriticalSection(&g_imgui_cs);
        g_locks = true;
    }
}

bool hook_present_dummies() {
    HWND dummy = make_dummy_hwnd();
    if (dummy == nullptr) {
        auto e = host_event("present_hook", false);
        e.add("why", "dummy window");
        events().write(std::move(e));
        return false;
    }
    hook_d3d11_dummy(dummy);
    hook_d3d12_dummy(dummy);
    DestroyWindow(dummy);
    UnregisterClassW(kDummyClass, GetModuleHandleW(nullptr));
    if (!claimed(reinterpret_cast<void**>(&orig_present[0]))) {
        auto e = host_event("present_hook", false);
        e.add("why", "no Present");
        events().write(std::move(e));
        return false;
    }
    return true;
}

void hook_present_on_swap(IDXGISwapChain* swap, IDXGISwapChain1* sc1, const char* api) {
    char name[32];
    std::snprintf(name, sizeof(name), "%s Present", api);
    hook_slot(*reinterpret_cast<void***>(swap), kPresentIndex, orig_present, &hk_present<0>,
              &hk_present<1>, name);
    std::snprintf(name, sizeof(name), "%s Present1", api);
    hook_slot(*reinterpret_cast<void***>(sc1), kPresent1Index, orig_present1, &hk_present1<0>,
              &hk_present1<1>, name);
    hook_resize_on_swap(swap);
}

void imgui_lock_enter() {
    EnterCriticalSection(&g_imgui_cs);
}

void imgui_lock_leave() {
    LeaveCriticalSection(&g_imgui_cs);
}

bool imgui_lock_try() {
    return TryEnterCriticalSection(&g_imgui_cs) != FALSE;
}

bool imgui_up() {
    return g_imgui;
}

void present_shutdown() {
    // The renderers (their ImGui backends first), then the platform backend
    // and the context.
    dx11_shutdown();
    dx12_shutdown();
    if (g_imgui) {
        ImGui_ImplWin32_Shutdown();
        ImGui::DestroyContext();
        g_imgui = false;
    }
    g_api = Api::None;
    g_hwnd.store(nullptr);
    if (g_locks) {
        DeleteCriticalSection(&g_gpu_cs);
        DeleteCriticalSection(&g_imgui_cs);
        g_locks = false;
    }
}

}  // namespace poe::overlay
