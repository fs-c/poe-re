#include "parts.hpp"

#include "base/event_log.hpp"

#include "imgui.h"
#include "imgui_impl_win32.h"
#include "imgui_internal.h"

#include <atomic>
#include <cstring>
#include <optional>
#include <utility>

extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hwnd, UINT msg, WPARAM wparam,
                                                             LPARAM lparam);

namespace poe::overlay {
namespace {

constexpr UINT kOpenPauseMsg = WM_APP + 0x71;

// The subclassed window and its own procedure.
HWND g_window = nullptr;
WNDPROC orig_wndproc = nullptr;
// A mouse button went down over the overlay and is not up yet.
std::atomic<bool> g_ui_mouse{false};

LRESULT CALLBACK overlay_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam);

// The window's own procedure, a probe: the game's faults are not ours.
LRESULT pass_on(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    GameCallScope game;
    return CallWindowProcW(orig_wndproc, hwnd, msg, wparam, lparam);
}

// The ImGui lock, from the window thread. The Present thread holds it over a
// frame, during which ImGui may send this window a message (the clipboard's
// owner told it was emptied, the IME told where to show): such a message
// waits for this thread to take it in. So while waiting for the lock, this
// thread takes in messages sent from other threads (which overlay_wndproc
// passes on without the lock).
void lock_imgui_from_window() {
    while (!imgui_lock_try()) {
        MSG m;
        PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
        MsgWaitForMultipleObjectsEx(0, nullptr, 1, QS_SENDMESSAGE, 0);
    }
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

// Under the ImGui lock, with ImGui up.
bool imgui_hit_test(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    if (!g_view.panel && !g_view.map) {
        return false;
    }
    LPARAM client_lp = lparam;
    const bool wheel = msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL;
    if (wheel) {
        POINT pt{static_cast<short>(LOWORD(lparam)), static_cast<short>(HIWORD(lparam))};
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
            return (wparam >= '0' && wparam <= '9') || (wparam >= 'A' && wparam <= 'Z') ||
                   wparam == VK_SPACE;
        default:
            return false;
    }
}

// The event log's view of a message: key presses (not their auto-repeats),
// mouse buttons, the mouse moving and the wheel.
std::optional<sim::InputEvent> input_event(UINT msg, WPARAM wparam, LPARAM lparam, bool ui) {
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

// Sent by another thread (and waited for there): passed on without ImGui,
// which has no use for those, and which that thread may hold.
bool sent_from_another_thread() {
    return (InSendMessageEx(nullptr) & ISMEX_SEND) != 0;
}

// What ImGui made of a message.
struct ImGuiTake {
    bool over_ui = false;   // the mouse is over one of the overlay's windows
    bool dragging = false;  // a button that went down over one is held
    bool typing = false;    // an overlay text field has the keyboard
};

// Under the ImGui lock: the hit test, and the message to ImGui when it is
// the overlay's.
ImGuiTake take_to_imgui(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam, bool mouse,
                        bool down) {
    ImGuiTake t;
    lock_imgui_from_window();
    if (!imgui_up()) {
        imgui_lock_leave();
        return t;
    }
    t.over_ui = mouse && imgui_hit_test(hwnd, msg, wparam, lparam);
    if (down && t.over_ui) {
        g_ui_mouse.store(true);
    }
    t.dragging = g_ui_mouse.load();
    t.typing = !mouse && ImGui::GetIO().WantTextInput;
    // A click outside an open popup still has to reach ImGui so the popup
    // closes, and it also has to reach the game.
    const ImGuiContext* ctx = ImGui::GetCurrentContext();
    const bool popup = ctx != nullptr && ctx->OpenPopupStack.Size > 0;
    const bool close_popup = popup && mouse && !t.over_ui;
    if (!mouse || t.over_ui || t.dragging || close_popup) {
        ImGui_ImplWin32_WndProcHandler(hwnd, msg, wparam, lparam);
    }
    imgui_lock_leave();
    return t;
}

LRESULT CALLBACK overlay_wndproc(HWND hwnd, UINT msg, WPARAM wparam, LPARAM lparam) {
    HookScope in_hook;
    if (g_unloading.load()) {
        return pass_on(hwnd, msg, wparam, lparam);
    }
    if (msg == kOpenPauseMsg) {
        g_sim.toggle_pause();
        return 0;
    }
    if (sent_from_another_thread()) {
        return pass_on(hwnd, msg, wparam, lparam);
    }
    const bool mouse = is_mouse_msg(msg);
    const bool down = msg == WM_LBUTTONDOWN || msg == WM_LBUTTONDBLCLK ||
                      msg == WM_RBUTTONDOWN || msg == WM_MBUTTONDOWN || msg == WM_XBUTTONDOWN;
    const bool up = msg == WM_LBUTTONUP || msg == WM_RBUTTONUP || msg == WM_MBUTTONUP ||
                    msg == WM_XBUTTONUP;
    const HWND cap_before = GetCapture();
    const ImGuiTake t = take_to_imgui(hwnd, msg, wparam, lparam, mouse, down);

    if (!t.over_ui && !t.dragging && is_manual_input(msg, wparam)) {
        g_sim.note_manual_input();
    }
    if (const auto e = input_event(msg, wparam, lparam, t.over_ui || t.dragging || t.typing)) {
        g_sim.note_input(*e);
    }
    if (up) {
        g_ui_mouse.store(false);
    }
    if (down && !t.over_ui && GetCapture() == hwnd && cap_before != hwnd) {
        ReleaseCapture();
    }
    if (t.over_ui && mouse) {
        return 0;
    }
    return pass_on(hwnd, msg, wparam, lparam);
}

}  // namespace

bool input_subclass(HWND hwnd) {
    SetLastError(0);
    const auto prev =
        SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(&overlay_wndproc));
    if (prev == 0) {
        auto e = host_event("subclass", false);
        e.add("error", static_cast<std::uint32_t>(GetLastError()));
        events().write(std::move(e));
        return false;
    }
    orig_wndproc = reinterpret_cast<WNDPROC>(prev);
    g_window = hwnd;
    auto e = host_event("subclass");
    e.hex("hwnd", reinterpret_cast<std::uintptr_t>(hwnd));
    e.add("prev", code_name(reinterpret_cast<const void*>(orig_wndproc)));
    events().write(std::move(e));
    return true;
}

bool input_unsubclass() {
    if (g_window == nullptr) {
        return true;
    }
    const HWND hwnd = std::exchange(g_window, nullptr);
    if (!IsWindow(hwnd)) {
        return true;
    }
    const auto ours = reinterpret_cast<LONG_PTR>(&overlay_wndproc);
    if (GetWindowLongPtrW(hwnd, GWLP_WNDPROC) != ours) {
        // Another procedure went in after ours and calls it: taking ours out
        // would take that one out too, and leaving it means this DLL stays.
        auto e = host_event("unsubclass", false);
        e.add("why", "the window's procedure is no longer ours");
        events().write(std::move(e));
        return false;
    }
    SetWindowLongPtrW(hwnd, GWLP_WNDPROC, reinterpret_cast<LONG_PTR>(orig_wndproc));
    return true;
}

void request_pause() {
    const HWND hwnd = g_hwnd.load();
    if (hwnd == nullptr) {
        auto e = host_event("pause", false);
        e.add("why", "no window");
        events().write(std::move(e));
        return;
    }
    PostMessageW(hwnd, kOpenPauseMsg, 0, 0);
}

}  // namespace poe::overlay
