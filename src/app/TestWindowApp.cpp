// --test-window <x> <y> <w> <h> [fullmax]: «программа» с обычным окном для самопроверки window-fit (отдельный процесс —
// как настоящая программа: свои окна оболочка не подгоняет). fullmax — разворачивается на весь монитор мимо рабочей
// области, как окна WPF без рамки Windows (WM_GETMINMAXINFO по прямоугольнику монитора)
#include "common.h"

namespace tahoe {

namespace {
bool g_fullMax = false;

LRESULT CALLBACK testWindowProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_GETMINMAXINFO:
        if (g_fullMax) {
            auto* mm = reinterpret_cast<MINMAXINFO*>(lp);
            MONITORINFO mi{sizeof(mi)};
            if (GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi)) {
                // Координаты — от угла монитора (как у Windows), невидимые рамки 8 px — за краями, верх — у самого края экрана
                const int b = GetSystemMetrics(SM_CXSIZEFRAME) + GetSystemMetrics(SM_CXPADDEDBORDER);
                mm->ptMaxPosition = POINT{-b, -b};
                mm->ptMaxSize = POINT{(mi.rcMonitor.right - mi.rcMonitor.left) + 2 * b, (mi.rcMonitor.bottom - mi.rcMonitor.top) + 2 * b};
                return 0;
            }
        }
        break;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}
} // namespace

int runTestWindowApp(int x, int y, int w, int h, bool fullMax) {
    g_fullMax = fullMax;
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = testWindowProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW + 1);
    wc.lpszClassName = L"TahoeShell.FitTestWindow";
    RegisterClassExW(&wc);
    HWND wnd = CreateWindowExW(0, wc.lpszClassName, L"TahoeShell window-fit test", WS_OVERLAPPEDWINDOW, x, y, w, h, nullptr, nullptr,
                               wc.hInstance, nullptr);
    if (!wnd) return 2;
    ShowWindow(wnd, SW_SHOWNOACTIVATE);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}

} // namespace tahoe
