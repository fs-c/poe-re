#include "gui/host.hpp"

#include "imgui.h"
#include "imgui_impl_dx11.h"
#include "imgui_impl_win32.h"

#include <d3d11.h>
#include <dwmapi.h>

#include <chrono>
#include <cstdint>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lparam);

namespace gui {
namespace {

ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_context = nullptr;
IDXGISwapChain* g_swap = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
UINT g_resize_w = 0;
UINT g_resize_h = 0;
UINT g_swap_flags = 0;

void create_render_target() {
    ID3D11Texture2D* back = nullptr;
    g_swap->GetBuffer(0, IID_PPV_ARGS(&back));
    if (back != nullptr) {
        g_device->CreateRenderTargetView(back, nullptr, &g_rtv);
        back->Release();
    }
}

void destroy_render_target() {
    if (g_rtv != nullptr) {
        g_rtv->Release();
        g_rtv = nullptr;
    }
}

HRESULT try_create_swap(HWND hwnd, DXGI_SWAP_EFFECT effect, UINT flags) {
    DXGI_SWAP_CHAIN_DESC sd{};
    sd.BufferCount = 2;
    sd.BufferDesc.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
    sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    sd.OutputWindow = hwnd;
    sd.SampleDesc.Count = 1;
    sd.Windowed = TRUE;
    sd.SwapEffect = effect;
    sd.Flags = flags;

    D3D_FEATURE_LEVEL level{};
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_0};
    HRESULT hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0, levels, 2,
                                               D3D11_SDK_VERSION, &sd, &g_swap, &g_device, &level, &g_context);
    if (hr == DXGI_ERROR_UNSUPPORTED) {
        hr = D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, 0, levels, 2, D3D11_SDK_VERSION,
                                           &sd, &g_swap, &g_device, &level, &g_context);
    }
    if (SUCCEEDED(hr)) {
        g_swap_flags = flags;
    }
    return hr;
}

bool create_device(HWND hwnd) {
    HRESULT hr = try_create_swap(hwnd, DXGI_SWAP_EFFECT_FLIP_DISCARD, 0);
    if (FAILED(hr)) {
        hr = try_create_swap(hwnd, DXGI_SWAP_EFFECT_DISCARD, 0);
    }
    if (FAILED(hr)) {
        return false;
    }
    create_render_target();
    return true;
}

void destroy_device() {
    destroy_render_target();
    if (g_swap != nullptr) {
        g_swap->Release();
        g_swap = nullptr;
    }
    if (g_context != nullptr) {
        g_context->Release();
        g_context = nullptr;
    }
    if (g_device != nullptr) {
        g_device->Release();
        g_device = nullptr;
    }
}

void apply_topmost(HWND hwnd, bool enabled) {
    SetWindowPos(hwnd, enabled ? HWND_TOPMOST : HWND_NOTOPMOST, 0, 0, 0, 0,
                 SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

bool pump_messages() {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
        if (msg.message == WM_QUIT) {
            return false;
        }
    }
    return true;
}

LRESULT WINAPI wnd_proc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam)) {
        return true;
    }
    switch (msg) {
    case WM_SIZE:
        if (wparam != SIZE_MINIMIZED) {
            g_resize_w = LOWORD(lparam);
            g_resize_h = HIWORD(lparam);
        }
        return 0;
    case WM_SYSCOMMAND:
        if ((wparam & 0xfff0) == SC_KEYMENU) {
            return 0;
        }
        break;
    case WM_DESTROY:
        PostQuitMessage(0);
        return 0;
    default:
        break;
    }
    return DefWindowProcW(hwnd, msg, wparam, lparam);
}

} // namespace

int run_host(Inspector& inspector, const HostOptions& opt) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_BELOW_NORMAL);
    ImGui_ImplWin32_EnableDpiAwareness();

    const HINSTANCE instance = opt.instance != nullptr ? opt.instance : GetModuleHandleW(nullptr);

    WNDCLASSEXW wc{};
    wc.cbSize = sizeof(wc);
    wc.lpfnWndProc = wnd_proc;
    wc.hInstance = instance;
    wc.lpszClassName = opt.class_name;
    wc.hCursor = LoadCursorW(nullptr, MAKEINTRESOURCEW(32512));
    RegisterClassExW(&wc);

    HWND hwnd = CreateWindowW(wc.lpszClassName, opt.window_title, WS_OVERLAPPEDWINDOW, 80, 80, 460, 680, nullptr,
                              nullptr, wc.hInstance, nullptr);
    if (hwnd == nullptr) {
        return 1;
    }

#ifndef DWMWA_USE_IMMERSIVE_DARK_MODE
    constexpr DWORD DWMWA_USE_IMMERSIVE_DARK_MODE = 20;
#endif
    BOOL dark = TRUE;
    DwmSetWindowAttribute(hwnd, DWMWA_USE_IMMERSIVE_DARK_MODE, &dark, sizeof(dark));

    if (!create_device(hwnd)) {
        destroy_device();
        UnregisterClassW(wc.lpszClassName, wc.hInstance);
        return 1;
    }

    ShowWindow(hwnd, SW_SHOWDEFAULT);
    UpdateWindow(hwnd);

    IMGUI_CHECKVERSION();
    ImGui::CreateContext();
    ImGui::StyleColorsDark();
    ImGui::GetIO().IniFilename = nullptr;
    ImGui::GetIO().ConfigFlags |= ImGuiConfigFlags_NavEnableKeyboard;

    ImGui_ImplWin32_Init(hwnd);
    ImGui_ImplDX11_Init(g_device, g_context);

    bool topmost = inspector.always_on_top();

    using clock = std::chrono::steady_clock;
    constexpr auto kFrame = std::chrono::milliseconds(66);
    auto next_frame = clock::now();

    while (true) {
        auto now = clock::now();
        DWORD timeout = 0;
        if (now < next_frame) {
            const auto ms = std::chrono::duration_cast<std::chrono::milliseconds>(next_frame - now).count();
            timeout = static_cast<DWORD>(ms < 1 ? 1 : ms);
        }
        MsgWaitForMultipleObjects(0, nullptr, FALSE, timeout, QS_ALLINPUT);
        if (!pump_messages()) {
            break;
        }

        now = clock::now();
        if (now < next_frame) {
            continue;
        }
        next_frame += kFrame;
        if (now > next_frame + kFrame) {
            next_frame = now + kFrame;
        }

        if (g_resize_w != 0 && g_resize_h != 0) {
            destroy_render_target();
            g_swap->ResizeBuffers(0, g_resize_w, g_resize_h, DXGI_FORMAT_UNKNOWN, g_swap_flags);
            g_resize_w = 0;
            g_resize_h = 0;
            create_render_target();
        }

        if (IsIconic(hwnd)) {
            continue;
        }

        inspector.tick();
        if (opt.on_frame) {
            opt.on_frame();
        }
        if (inspector.always_on_top() != topmost) {
            topmost = inspector.always_on_top();
            apply_topmost(hwnd, topmost);
        }

        ImGui_ImplDX11_NewFrame();
        ImGui_ImplWin32_NewFrame();
        ImGui::NewFrame();
        inspector.draw();
        ImGui::Render();

        const float clear[4] = {0.06f, 0.06f, 0.07f, 1.0f};
        g_context->OMSetRenderTargets(1, &g_rtv, nullptr);
        g_context->ClearRenderTargetView(g_rtv, clear);
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
        g_swap->Present(0, 0);
    }

    ImGui_ImplDX11_Shutdown();
    ImGui_ImplWin32_Shutdown();
    ImGui::DestroyContext();
    destroy_device();
    DestroyWindow(hwnd);
    UnregisterClassW(wc.lpszClassName, wc.hInstance);
    return 0;
}

} // namespace gui
