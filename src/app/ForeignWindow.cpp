#include "app/ForeignWindow.h"

namespace tahoe {

namespace {
constexpr UINT WM_FOREIGN_MINIMIZE = WM_APP + 1, WM_FOREIGN_QUIT = WM_APP + 2;
constexpr wchar_t kColorProp[] = L"TahoeShell.ForeignColor", kQpcProp[] = L"TahoeShell.ForeignQpc";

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
    case WM_FOREIGN_MINIMIZE: {
        LARGE_INTEGER q{};
        QueryPerformanceCounter(&q);
        reinterpret_cast<std::atomic<int64_t>*>(GetPropW(h, kQpcProp))->store(q.QuadPart);
        ShowWindow(h, SW_MINIMIZE);
        return 0;
    }
    case WM_FOREIGN_QUIT:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}
} // namespace

bool ForeignWindow::start(const RECT& rect, COLORREF color) {
    stop();
    std::atomic<bool> ready{false};
    thread_ = std::thread([&, rect, color] {
        HINSTANCE inst = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = foreignProc;
        wc.hInstance = inst;
        wc.lpszClassName = L"TahoeShell.ForeignTestWindow";
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        HWND h = CreateWindowExW(0, wc.lpszClassName, L"Чужое окно TahoeShell", WS_OVERLAPPEDWINDOW, rect.left, rect.top, rect.right - rect.left,
                                 rect.bottom - rect.top, nullptr, nullptr, inst, nullptr);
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

void ForeignWindow::stop() {
    if (hwnd_) PostMessageW(hwnd_, WM_FOREIGN_QUIT, 0, 0);
    if (thread_.joinable()) thread_.join();
    hwnd_ = nullptr;
}

} // namespace tahoe
