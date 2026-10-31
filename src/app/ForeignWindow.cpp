#include "app/ForeignWindow.h"

namespace tahoe {

namespace {
constexpr UINT WM_FOREIGN_MINIMIZE = WM_APP + 1, WM_FOREIGN_QUIT = WM_APP + 2, WM_FOREIGN_MOVE = WM_APP + 3, WM_FOREIGN_HIDE = WM_APP + 4,
               WM_FOREIGN_SHOW = WM_APP + 5;
constexpr wchar_t kColorProp[] = L"TahoeShell.ForeignColor", kQpcProp[] = L"TahoeShell.ForeignQpc", kFrameProp[] = L"TahoeShell.Frame";

LRESULT CALLBACK foreignProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        HBRUSH b = CreateSolidBrush((COLORREF)(uintptr_t)GetPropW(h, kColorProp));
        FillRect(dc, &rc, b);
        DeleteObject(b);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_ERASEBKGND:
        return 1;
    case WM_NCCALCSIZE: {
        const auto frame = (ForeignWindow::Frame)(uintptr_t)GetPropW(h, kFrameProp);
        if (!wp || frame == ForeignWindow::Frame::System) break;
        if (frame == ForeignWindow::Frame::None) return 0; // всё окно — содержимое, невидимых рамок нет
        // Как Chromium: без заголовка; рамки — по бокам и снизу, у развёрнутого — со всех сторон (они за краем экрана)
        const UINT dpi = GetDpiForWindow(h);
        const int pad = GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
        const int fx = GetSystemMetricsForDpi(SM_CXFRAME, dpi) + pad, fy = GetSystemMetricsForDpi(SM_CYFRAME, dpi) + pad;
        RECT& r = reinterpret_cast<NCCALCSIZE_PARAMS*>(lp)->rgrc[0];
        r.left += fx;
        r.right -= fx;
        r.bottom -= fy;
        if (IsZoomed(h)) r.top += fy;
        return 0;
    }
    case WM_FOREIGN_MINIMIZE:
    case WM_FOREIGN_MOVE:
    case WM_FOREIGN_HIDE:
    case WM_FOREIGN_SHOW: {
        LARGE_INTEGER q{};
        QueryPerformanceCounter(&q);
        reinterpret_cast<std::atomic<int64_t>*>(GetPropW(h, kQpcProp))->store(q.QuadPart);
        if (msg == WM_FOREIGN_MINIMIZE) {
            ShowWindow(h, SW_MINIMIZE);
        } else if (msg == WM_FOREIGN_SHOW) {
            ShowWindow(h, (int)wp);
        } else if (msg == WM_FOREIGN_HIDE) {
            ShowWindow(h, SW_HIDE);
        } else {
            RECT r{};
            GetWindowRect(h, &r);
            SetWindowPos(h, nullptr, r.left + (int)(INT_PTR)wp, r.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        return 0;
    }
    case WM_FOREIGN_QUIT:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}
} // namespace

bool ForeignWindow::start(const RECT& rect, COLORREF color, Frame frame) {
    stop();
    std::atomic<bool> ready{false};
    thread_ = std::thread([&, rect, color, frame] {
        HINSTANCE inst = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = foreignProc;
        wc.hInstance = inst;
        wc.lpszClassName = L"TahoeShell.ForeignTestWindow";
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        HWND h = CreateWindowExW(0, wc.lpszClassName, L"Чужое окно TahoeShell", WS_OVERLAPPEDWINDOW, rect.left, rect.top, rect.right - rect.left,
                                 rect.bottom - rect.top, nullptr, nullptr, inst, nullptr);
        if (h && frame != Frame::System) {
            SetPropW(h, kFrameProp, (HANDLE)(uintptr_t)frame);
            SetWindowPos(h, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
        if (h) {
            SetPropW(h, kColorProp, (HANDLE)(uintptr_t)color);
            SetPropW(h, kQpcProp, (HANDLE)&qpc_);
            ShowWindow(h, SW_SHOW);
            UpdateWindow(h);
        }
        hwnd_ = h;
        ready = true;
        if (!h) return;
        MSG m;
        while (GetMessageW(&m, nullptr, 0, 0) > 0) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        DestroyWindow(h);
    });
    while (!ready) Sleep(5);
    if (!hwnd_ && thread_.joinable()) thread_.join();
    return hwnd_ != nullptr;
}

void ForeignWindow::minimize() {
    if (hwnd_) PostMessageW(hwnd_, WM_FOREIGN_MINIMIZE, 0, 0);
}

void ForeignWindow::moveBy(int dx) {
    if (hwnd_) PostMessageW(hwnd_, WM_FOREIGN_MOVE, (WPARAM)(INT_PTR)dx, 0);
}

void ForeignWindow::hide() {
    if (hwnd_) PostMessageW(hwnd_, WM_FOREIGN_HIDE, 0, 0);
}

void ForeignWindow::show() {
    if (hwnd_) PostMessageW(hwnd_, WM_FOREIGN_SHOW, SW_SHOW, 0);
}

void ForeignWindow::maximize() {
    if (hwnd_) PostMessageW(hwnd_, WM_FOREIGN_SHOW, SW_MAXIMIZE, 0);
}

void ForeignWindow::restore() {
    if (hwnd_) PostMessageW(hwnd_, WM_FOREIGN_SHOW, SW_RESTORE, 0);
}

void ForeignWindow::stop() {
    if (hwnd_) PostMessageW(hwnd_, WM_FOREIGN_QUIT, 0, 0);
    if (thread_.joinable()) thread_.join();
    hwnd_ = nullptr;
}

} // namespace tahoe
