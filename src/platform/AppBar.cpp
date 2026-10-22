#include "platform/AppBar.h"
#include "core/Log.h"

namespace tahoe {

namespace {
constexpr wchar_t kClass[] = L"TahoeShell.AppBar";
bool g_suppressFullscreen = false;
}

void AppBar::setSuppressFullscreen(bool on) { g_suppressFullscreen = on; }

bool AppBar::reserve(UINT edge, const RECT& monitor, int thickness) {
    if (!hwnd_) {
        static bool registeredClass = false;
        HINSTANCE inst = GetModuleHandleW(nullptr);
        if (!registeredClass) {
            WNDCLASSEXW wc{sizeof(wc)};
            wc.lpfnWndProc = wndProc;
            wc.hInstance = inst;
            wc.lpszClassName = kClass;
            RegisterClassExW(&wc);
            registeredClass = true;
        }
        hwnd_ = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kClass, L"", WS_POPUP,
                                0, 0, 0, 0, nullptr, nullptr, inst, this);
        if (!hwnd_) return false;
    }
    if (!registered_) {
        APPBARDATA abd{sizeof(abd)};
        abd.hWnd = hwnd_;
        abd.uCallbackMessage = WM_APP_APPBAR;
        registered_ = SHAppBarMessage(ABM_NEW, &abd) != FALSE;
        if (!registered_) {
            TLOG("appbar: ABM_NEW failed");
            return false;
        }
    }
    edge_ = edge;
    monitor_ = monitor;
    thickness_ = thickness;
    applyPos();
    return true;
}

void AppBar::applyPos() {
    APPBARDATA abd{sizeof(abd)};
    abd.hWnd = hwnd_;
    abd.uEdge = edge_;
    abd.rc = monitor_;
    switch (edge_) {
    case ABE_TOP: abd.rc.bottom = abd.rc.top + thickness_; break;
    case ABE_BOTTOM: abd.rc.top = abd.rc.bottom - thickness_; break;
    case ABE_LEFT: abd.rc.right = abd.rc.left + thickness_; break;
    case ABE_RIGHT: abd.rc.left = abd.rc.right - thickness_; break;
    }
    SHAppBarMessage(ABM_QUERYPOS, &abd);
    // Система могла сдвинуть прямоугольник — восстанавливаем толщину от нужного края.
    switch (edge_) {
    case ABE_TOP: abd.rc.bottom = abd.rc.top + thickness_; break;
    case ABE_BOTTOM: abd.rc.top = abd.rc.bottom - thickness_; break;
    case ABE_LEFT: abd.rc.right = abd.rc.left + thickness_; break;
    case ABE_RIGHT: abd.rc.left = abd.rc.right - thickness_; break;
    }
    SHAppBarMessage(ABM_SETPOS, &abd);
    // Окно невидимо; двигаем его в зарезервированный прямоугольник, как требует документация.
    SetWindowPos(hwnd_, nullptr, abd.rc.left, abd.rc.top, abd.rc.right - abd.rc.left, abd.rc.bottom - abd.rc.top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

void AppBar::remove() {
    if (registered_) {
        APPBARDATA abd{sizeof(abd)};
        abd.hWnd = hwnd_;
        SHAppBarMessage(ABM_REMOVE, &abd);
        registered_ = false;
    }
    if (hwnd_) {
        DestroyWindow(hwnd_);
        hwnd_ = nullptr;
    }
}

LRESULT CALLBACK AppBar::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto self = reinterpret_cast<AppBar*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self && msg == WM_APP_APPBAR) {
        switch (wp) {
        case ABN_POSCHANGED:
            if (self->registered_) self->applyPos();
            break;
        case ABN_FULLSCREENAPP:
            if (lp != 0 && g_suppressFullscreen) break; // это наше затемнение экрана, а не игра или видео
            if (self->fullscreenCb_) self->fullscreenCb_(lp != 0);
            break;
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace tahoe
