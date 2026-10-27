#include "platform/AppBar.h"
#include "core/Log.h"

namespace tahoe {

namespace {
constexpr wchar_t kClass[] = L"TahoeShell.AppBar";
bool g_suppressFullscreen = false;
std::vector<AppBar*> g_bars;

// [M] Windows считает «полноэкранной программой» и прозрачную накладку во весь экран — накладку удалённого управления
// Claude, оверлеи NVIDIA и Discord, рамку записи экрана: мышь проходит сквозь них, а строка меню и Dock прятались.
// Проверяем сами: сверху вниз по окнам — есть ли настоящее (видимое, не прозрачное для мыши, не наше) окно, которое
// закрывает монитор целиком, раньше, чем дошли до рабочего стола
bool reallyFullscreen(const RECT& mon) {
    const DWORD self = GetCurrentProcessId();
    for (HWND h = GetTopWindow(nullptr); h; h = GetWindow(h, GW_HWNDNEXT)) {
        if (!IsWindowVisible(h)) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == self) continue;
        const LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
        if (ex & WS_EX_TRANSPARENT) continue;                                  // мышь насквозь — накладка
        if ((ex & WS_EX_TOOLWINDOW) && (ex & WS_EX_NOACTIVATE)) continue;      // всплывающая накладка без фокуса
        int cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) continue;
        wchar_t cls[32]{};
        GetClassNameW(h, cls, 32);
        if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW")) return false; // дальше — только рабочий стол
        RECT r{};
        if (!GetWindowRect(h, &r)) continue;
        if (r.left <= mon.left && r.top <= mon.top && r.right >= mon.right && r.bottom >= mon.bottom) return true;
    }
    return false;
}
}

AppBar::AppBar() { g_bars.push_back(this); }

AppBar::~AppBar() {
    remove();
    g_bars.erase(std::remove(g_bars.begin(), g_bars.end(), this), g_bars.end());
}

void AppBar::setSuppressFullscreen(bool on) {
    g_suppressFullscreen = on;
    for (AppBar* b : g_bars) b->evaluateFullscreen();
}

void AppBar::setActiveFullscreen(HMONITOR monitor) {
    for (AppBar* b : g_bars) {
        const bool fs = monitor && !IsRectEmpty(&b->monitor_) && MonitorFromRect(&b->monitor_, MONITOR_DEFAULTTONULL) == monitor;
        if (fs == b->activeFullscreen_) continue;
        b->activeFullscreen_ = fs;
        b->evaluateFullscreen();
    }
}

void AppBar::track(const RECT& monitor) {
    monitor_ = monitor;
    evaluateFullscreen();
}

void AppBar::recheckFullscreen() {
    for (AppBar* b : g_bars)
        if (b->systemFullscreen_) b->evaluateFullscreen();
}

void AppBar::evaluateFullscreen() {
    const bool fs = !g_suppressFullscreen && (activeFullscreen_ || (systemFullscreen_ && reallyFullscreen(monitor_)));
    if (fs == reportedFullscreen_) return;
    reportedFullscreen_ = fs;
    TLOG("appbar: fullscreen %d (windows says %d, active window %d)", fs ? 1 : 0, systemFullscreen_ ? 1 : 0, activeFullscreen_ ? 1 : 0);
    if (fullscreenCb_) fullscreenCb_(fs);
}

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
    // Без резерва Windows больше ничего не сообщит — её прежнее «полноэкранная программа» не держит панель спрятанной
    if (systemFullscreen_) {
        systemFullscreen_ = false;
        evaluateFullscreen();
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
            // Наше затемнение экрана и прозрачные накладки других программ — не игра и не видео (reallyFullscreen)
            self->systemFullscreen_ = lp != 0;
            self->evaluateFullscreen();
            break;
        }
        return 0;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

} // namespace tahoe
