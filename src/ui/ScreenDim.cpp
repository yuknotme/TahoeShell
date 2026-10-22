#include "ui/ScreenDim.h"
#include "platform/AppBar.h"
#include "platform/CaptureVisibility.h"

namespace tahoe {

namespace {
constexpr wchar_t kDimClass[] = L"TahoeShell.ScreenDim";

LRESULT CALLBACK dimProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, wp, lp);
}
} // namespace

void ScreenDim::set(float amount, const std::function<void()>& raise) {
    const BYTE alpha = (BYTE)std::clamp((int)std::lround(amount * 255.0f), 0, 255);
    if (alpha == alpha_) return;
    if (alpha == 0) {
        alpha_ = 0;
        if (hwnd_) ShowWindow(hwnd_, SW_HIDE);
        AppBar::setSuppressFullscreen(false);
        return;
    }
    // Окно во весь экран Windows сочтёт «полноэкранной программой» — Dock и строка меню не должны из-за него прятаться
    AppBar::setSuppressFullscreen(true);
    if (!hwnd_) {
        static bool registered = false;
        HINSTANCE inst = GetModuleHandleW(nullptr);
        if (!registered) {
            WNDCLASSEXW wc{sizeof(wc)};
            wc.lpfnWndProc = dimProc;
            wc.hInstance = inst;
            wc.lpszClassName = kDimClass;
            wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
            RegisterClassExW(&wc);
            registered = true;
        }
        hwnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kDimClass, L"",
                                WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, inst, nullptr);
        if (!hwnd_) return;
        capture::protect(hwnd_);
        BOOL noTransitions = TRUE;
        DwmSetWindowAttribute(hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED, &noTransitions, sizeof(noTransitions));
    }
    SetLayeredWindowAttributes(hwnd_, 0, alpha, LWA_ALPHA);
    if (alpha_ == 0) {
        // Весь рабочий стол (все мониторы): поверх Dock и строки меню, под Пунктом управления и галереей
        const int x = GetSystemMetrics(SM_XVIRTUALSCREEN), y = GetSystemMetrics(SM_YVIRTUALSCREEN);
        const int w = GetSystemMetrics(SM_CXVIRTUALSCREEN), h = GetSystemMetrics(SM_CYVIRTUALSCREEN);
        SetWindowPos(hwnd_, HWND_TOPMOST, x, y, w, h, SWP_NOACTIVATE | SWP_SHOWWINDOW);
        if (raise) raise();
    }
    alpha_ = alpha;
}

void ScreenDim::destroy() {
    if (hwnd_) DestroyWindow(hwnd_);
    hwnd_ = nullptr;
    alpha_ = 0;
    AppBar::setSuppressFullscreen(false);
}

} // namespace tahoe
