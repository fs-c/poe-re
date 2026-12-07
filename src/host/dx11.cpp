#include "parts.hpp"

#include "base/event_log.hpp"

#include <d3d11.h>

#include "imgui.h"
#include "imgui_impl_dx11.h"

namespace poe::overlay {
namespace {

ID3D11Device* g_device = nullptr;
ID3D11DeviceContext* g_ctx = nullptr;
ID3D11RenderTargetView* g_rtv = nullptr;
// The back buffer g_rtv views (not a reference of ours).
ID3D11Texture2D* g_bb = nullptr;
bool g_backend = false;

template <typename T>
void drop(T*& p) {
    if (p != nullptr) {
        p->Release();
        p = nullptr;
    }
}

bool bind(IDXGISwapChain* swap) {
    ID3D11Texture2D* bb = nullptr;
    if (FAILED(swap->GetBuffer(0, IID_PPV_ARGS(&bb))) || bb == nullptr) {
        return false;
    }
    if (g_rtv == nullptr || bb != g_bb) {
        dx11_drop_buffers();
        g_bb = bb;
        if (FAILED(g_device->CreateRenderTargetView(bb, nullptr, &g_rtv))) {
            bb->Release();
            g_bb = nullptr;
            return false;
        }
    }
    bb->Release();
    g_ctx->OMSetRenderTargets(1, &g_rtv, nullptr);
    return true;
}

}  // namespace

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
    if (FAILED(D3D11CreateDeviceAndSwapChain(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, 0,
                                             levels, 1, D3D11_SDK_VERSION, &sd, &swap,
                                             &device, &level, &context))) {
        auto e = host_event("d3d11_dummy", false);
        e.add("why", "swapchain");
        events().write(std::move(e));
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
    return true;
}

bool dx11_init(IDXGISwapChain* swap) {
    ID3D11Device* device = nullptr;
    if (FAILED(swap->GetDevice(IID_PPV_ARGS(&device))) || device == nullptr) {
        auto e = host_event("dx11_init", false);
        e.add("why", "GetDevice");
        events().write(std::move(e));
        return false;
    }
    ID3D11DeviceContext* context = nullptr;
    device->GetImmediateContext(&context);
    if (context == nullptr) {
        auto e = host_event("dx11_init", false);
        e.add("why", "no immediate context");
        events().write(std::move(e));
        device->Release();
        return false;
    }
    g_device = device;
    g_ctx = context;
    if (!ImGui_ImplDX11_Init(device, context)) {
        auto e = host_event("dx11_init", false);
        e.add("why", "ImGui_ImplDX11_Init");
        events().write(std::move(e));
        dx11_shutdown();
        return false;
    }
    g_backend = true;
    events().write(host_event("dx11_init"));
    return true;
}

void dx11_render(IDXGISwapChain* swap) {
    if (bind(swap)) {
        ImGui_ImplDX11_RenderDrawData(ImGui::GetDrawData());
    }
}

void dx11_drop_buffers() {
    drop(g_rtv);
    g_bb = nullptr;
}

void dx11_shutdown() {
    if (g_backend) {
        ImGui_ImplDX11_Shutdown();
        g_backend = false;
    }
    dx11_drop_buffers();
    drop(g_ctx);
    drop(g_device);
}

}  // namespace poe::overlay
