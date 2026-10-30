// Замер отставания накладки при перетаскивании окна.
//
// Окно-испытуемое ездит по экрану туда-обратно над синей подложкой (своё окно прямо под ним — чтобы край окна на кадре
// находился однозначно). Захват монитора (WGC) даёт каждый кадр композитора — то, что видит пользователь; в каждом
// кадре — центр красной кнопки накладки и край окна. Насколько красная съехала относительно окна (по сравнению с покоем),
// делённое на скорость окна, — отставание в миллисекундах и кадрах.
//
// Окно двигается так же, как при перетаскивании: SetWindowPos в потоке самого окна (своё окно-испытуемое двигает себя
// само, отдельным процессом) или настоящим перетаскиванием мышью (--real-drag, SendInput — модальный цикл Windows).
#include "Capture.h"
#include "Common.h"
#include "Modes.h"
#include "Overlay.h"

#include <dwmapi.h>
#include <dxgi1_2.h>
#include <wrl/client.h>

#include <algorithm>
#include <cmath>
#include <mutex>
#include <numeric>

using Microsoft::WRL::ComPtr;

namespace tl {

constexpr int kMaxMoves = 40000;
struct SharedMoves {
    volatile LONG count;
    volatile LONG done;
    double step;   // пикселей за шаг
    int steps;
    int range;
    int vblank;
    int64_t qpc[kMaxMoves];
    int x[kMaxMoves];
};

static ComPtr<IDXGIOutput> outputFor(HMONITOR mon) {
    ComPtr<IDXGIFactory1> f;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) return nullptr;
    ComPtr<IDXGIAdapter1> a;
    for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i, a.Reset()) {
        ComPtr<IDXGIOutput> o;
        for (UINT j = 0; a->EnumOutputs(j, &o) != DXGI_ERROR_NOT_FOUND; ++j, o.Reset()) {
            DXGI_OUTPUT_DESC d;
            if (SUCCEEDED(o->GetDesc(&d)) && d.Monitor == mon) return o;
        }
    }
    return nullptr;
}

static double refreshHz(HMONITOR mon) {
    MONITORINFOEXW mi{};
    mi.cbSize = sizeof(mi);
    GetMonitorInfoW(mon, &mi);
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1) return dm.dmDisplayFrequency;
    return 60;
}

// Один проход «туда-обратно»: шаг — на обновлении экрана или раз в 1 мс. Между шагами — разбор сообщений, как в
// модальном цикле перетаскивания Windows
static void moveLoop(HWND h, SharedMoves* sm, bool pump) {
    RECT r;
    GetWindowRect(h, &r);
    const int x0 = r.left, y0 = r.top;
    ComPtr<IDXGIOutput> out = sm->vblank ? outputFor(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST)) : nullptr;
    HANDLE timer = CreateWaitableTimerExW(nullptr, nullptr, CREATE_WAITABLE_TIMER_HIGH_RESOLUTION, TIMER_ALL_ACCESS);
    double pos = x0;
    int dir = 1;
    if (out) out->WaitForVBlank();
    for (int i = 0; i < sm->steps; ++i) {
        pos += dir * sm->step;
        if (pos >= x0 + sm->range) pos = x0 + sm->range, dir = -1;
        if (pos <= x0) pos = x0, dir = 1;
        const int x = (int)lround(pos);
        // Отметка — до вызова: событие о сдвиге приходит накладке раньше, чем SetWindowPos здесь вернётся
        const int64_t t = qpcNow();
        SetWindowPos(h, nullptr, x, y0, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        const LONG k = InterlockedIncrement(&sm->count) - 1;
        if (k < kMaxMoves) sm->qpc[k] = t, sm->x[k] = x;
        if (pump) {
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&m);
        }
        if (out) {
            out->WaitForVBlank();
        } else if (timer) {
            LARGE_INTEGER due{};
            due.QuadPart = -10000; // 1 мс
            SetWaitableTimer(timer, &due, 0, nullptr, nullptr, FALSE);
            WaitForSingleObject(timer, 5);
        }
    }
    if (timer) CloseHandle(timer);
    InterlockedExchange(&sm->done, 1);
}

// ---------- окно-испытуемое (отдельный процесс) ----------

static SharedMoves* g_helperShared = nullptr;

static LRESULT CALLBACK helperProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_APP + 1:
        if (g_helperShared) moveLoop(w, g_helperShared, true);
        return 0;
    case WM_DESTROY: PostQuitMessage(0); return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

int runHelper(const std::wstring& mapName, int x, int y, int w, int h) {
    HANDLE map = OpenFileMappingW(FILE_MAP_ALL_ACCESS, FALSE, mapName.c_str());
    if (map) g_helperShared = (SharedMoves*)MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedMoves));
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = helperProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
    wc.hbrBackground = CreateSolidBrush(RGB(236, 236, 236));
    wc.lpszClassName = L"TLProtoHelper";
    RegisterClassExW(&wc);
    CreateWindowExW(0, wc.lpszClassName, L"TL helper — окно для замера", WS_OVERLAPPEDWINDOW | WS_VISIBLE, x, y, w, h, nullptr, nullptr,
                    wc.hInstance, nullptr);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        TranslateMessage(&m);
        DispatchMessageW(&m);
    }
    return 0;
}

// ---------- синяя подложка ----------

static LRESULT CALLBACK backdropProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(w, msg, wp, lp);
}

static HWND createBackdrop(RECT r, HWND below) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = backdropProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hbrBackground = CreateSolidBrush(RGB(0, 0, 255));
    wc.lpszClassName = L"TLProtoBackdrop";
    RegisterClassExW(&wc);
    HWND h = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP, r.left, r.top, r.right - r.left,
                             r.bottom - r.top, nullptr, nullptr, wc.hInstance, nullptr);
    // Прямо под окном-испытуемым: оно и его накладка — над синим
    SetWindowPos(h, below, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    return h;
}

// ---------- разбор кадров ----------

struct FrameRec {
    int64_t qpc = 0;
    double red = -1; // центр красной кнопки (экран)
    int edgeL = -1, edgeR = -1;
    int cropX0 = 0;
    Image crop;
};

static bool isRed(const uint8_t* p) {
    const int b = p[0], g = p[1], r = p[2];
    return r > 170 && g < 150 && b < 150 && r - g > 70 && r - b > 70;
}

static bool isBackdrop(const uint8_t* p) {
    const int b = p[0], g = p[1], r = p[2];
    return b > 60 && r < 45 && g < 45 && b > 2 * std::max(r, g);
}

static double median(std::vector<double> v) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[v.size() / 2];
}

static double pct(std::vector<double> v, double p) {
    if (v.empty()) return 0;
    std::sort(v.begin(), v.end());
    return v[std::min(v.size() - 1, (size_t)(p * (v.size() - 1) + 0.5))];
}

static HWND findMainWindow(const std::wstring& exe) {
    struct Ctx {
        std::wstring exe;
        HWND best = nullptr;
        LONG area = 0;
    } c{lower(exe)};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto& c = *(Ctx*)lp;
            Filter f;
            if (skipReason(h, f)) return TRUE;
            if (lower(baseName(exeOfWindow(h))) != c.exe) return TRUE;
            RECT r = frameBounds(h);
            const LONG a = (r.right - r.left) * (r.bottom - r.top);
            if (a > c.area) c.area = a, c.best = h;
            return TRUE;
        },
        (LPARAM)&c);
    return c.best;
}

static void sendMouse(DWORD flags, int x, int y) {
    INPUT in{};
    in.type = INPUT_MOUSE;
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN), vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = GetSystemMetrics(SM_CXVIRTUALSCREEN), vh = GetSystemMetrics(SM_CYVIRTUALSCREEN);
    in.mi.dx = (LONG)lround((x - vx) * 65535.0 / (vw - 1));
    in.mi.dy = (LONG)lround((y - vy) * 65535.0 / (vh - 1));
    in.mi.dwFlags = flags | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    SendInput(1, &in, sizeof(in));
}

// Настоящей мышью (SendInput): наведение на светофор — значки × − +; щелчок по зелёной — развернуть, ещё раз — вернуть,
// по красной — закрыть. Окно-испытуемое — на втором мониторе (или основном, если он один); курсор возвращается на место
int runClickTest(const std::wstring& outDir) {
    POINT cursorSaved{};
    GetCursorPos(&cursorSaved);
    HMONITOR mon = MonitorFromPoint(POINT{-100, 300}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    const int x0 = mi.rcWork.left + 40, y0 = mi.rcWork.top + 120;
    wchar_t exe[MAX_PATH];
    GetModuleFileNameW(nullptr, exe, MAX_PATH);
    wchar_t cmd[600];
    swprintf_s(cmd, L"\"%s\" --helper none %d %d %d %d", exe, x0, y0, 640, 360);
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) return 2;
    HWND target = nullptr;
    for (int i = 0; i < 100 && !target; ++i) {
        Sleep(30);
        HWND h = nullptr;
        while ((h = FindWindowExW(nullptr, h, L"TLProtoHelper", nullptr)) != nullptr) {
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid == pi.dwProcessId && IsWindowVisible(h)) target = h;
        }
    }
    if (!target) return 3;
    Sleep(300);
    Overlay ov(target, OverlayOptions{});
    ov.start();
    for (int i = 0; i < 200 && ov.state() == 0; ++i) Sleep(20);
    Sleep(300);
    auto lightCenter = [&](int k) {
        POINT r = ov.redCenterScreen();
        return POINT{r.x + (LONG)lround(k * 23 * GetDpiForWindow(target) / 96.0), r.y};
    };
    auto shot = [&](const wchar_t* name) {
        const RECT f = frameBounds(target);
        Image img;
        if (grabRect(RECT{f.right - 200, f.top - 6, f.right + 6, f.top + 36}, img)) savePng(zoomNearest(img, 3), outDir + L"\\" + name);
    };
    auto click = [&](POINT p) {
        SetCursorPos(p.x, p.y);
        Sleep(120);
        sendMouse(MOUSEEVENTF_LEFTDOWN, p.x, p.y);
        Sleep(60);
        sendMouse(MOUSEEVENTF_LEFTUP, p.x, p.y);
    };
    // Наведение
    POINT y = lightCenter(1);
    SetCursorPos(y.x - 40, y.y + 60);
    Sleep(150);
    SetCursorPos(y.x, y.y);
    sendMouse(MOUSEEVENTF_MOVE, y.x, y.y);
    Sleep(250);
    shot(L"mouse-hover.png");
    logf(L"мышь: наведение на жёлтую (%ld,%ld), окно %s", y.x, y.y, GetForegroundWindow() == target ? L"активно" : L"не активно");
    // Зелёная: развернуть
    click(lightCenter(2));
    Sleep(900);
    logf(L"мышь: щелчок по зелёной → %s", IsZoomed(target) ? L"развёрнуто" : L"не развернулось");
    shot(L"mouse-after-green.png");
    click(lightCenter(2));
    Sleep(900);
    logf(L"мышь: ещё щелчок по зелёной → %s", IsZoomed(target) ? L"всё ещё развёрнуто" : L"возвращено");
    // Нажать на красную и увести мышь — как на Mac, не закрывает
    POINT r = lightCenter(0);
    SetCursorPos(r.x, r.y);
    Sleep(120);
    sendMouse(MOUSEEVENTF_LEFTDOWN, r.x, r.y);
    Sleep(60);
    shot(L"mouse-pressed-red.png");
    sendMouse(MOUSEEVENTF_MOVE, r.x + 60, r.y + 60);
    Sleep(60);
    sendMouse(MOUSEEVENTF_LEFTUP, r.x + 60, r.y + 60);
    Sleep(500);
    logf(L"мышь: нажал на красную и увёл → окно %s", IsWindow(target) ? L"на месте (верно)" : L"закрылось (неверно)");
    click(lightCenter(0));
    Sleep(800);
    logf(L"мышь: щелчок по красной → %s", IsWindow(target) ? L"окно на месте (неверно)" : L"окно закрылось");
    SetCursorPos(cursorSaved.x, cursorSaved.y);
    ov.stop();
    ov.join();
    if (WaitForSingleObject(pi.hProcess, 1000) != WAIT_OBJECT_0) TerminateProcess(pi.hProcess, 0);
    CloseHandle(pi.hProcess);
    CloseHandle(pi.hThread);
    return 0;
}

int runLagTest(const LagOptions& o) {
    HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    const RECT work = mi.rcWork;
    const double hz = refreshHz(mon);
    const double step = o.vblank || o.realDrag ? o.speed / hz : o.speed / 1000.0;
    const int steps = (int)std::ceil(2.0 * o.range * o.cycles / step);

    HANDLE map = nullptr;
    SharedMoves* sm = nullptr;
    wchar_t mapName[100];
    swprintf_s(mapName, L"Local\\TLProtoMoves_%lu", GetCurrentProcessId());
    map = CreateFileMappingW(INVALID_HANDLE_VALUE, nullptr, PAGE_READWRITE, 0, sizeof(SharedMoves), mapName);
    sm = (SharedMoves*)MapViewOfFile(map, FILE_MAP_ALL_ACCESS, 0, 0, sizeof(SharedMoves));
    sm->count = 0, sm->done = 0, sm->step = step, sm->steps = steps, sm->range = o.range, sm->vblank = o.vblank ? 1 : 0;

    const int x0 = work.left + 160, y0 = work.top + 260;
    HWND target = nullptr;
    PROCESS_INFORMATION pi{};
    WINDOWPLACEMENT saved{sizeof(saved)};
    std::wstring name = o.target;
    if (o.target == L"helper") {
        wchar_t exe[MAX_PATH];
        GetModuleFileNameW(nullptr, exe, MAX_PATH);
        wchar_t cmd[600];
        swprintf_s(cmd, L"\"%s\" --helper %s %d %d %d %d", exe, mapName, x0, y0, 640, 360);
        STARTUPINFOW si{sizeof(si)};
        if (!CreateProcessW(nullptr, cmd, nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            logf(L"окно-испытуемое не запустилось: %lu", GetLastError());
            return 2;
        }
        for (int i = 0; i < 100 && !target; ++i) {
            Sleep(30);
            struct C {
                DWORD pid;
                HWND h;
            } c{pi.dwProcessId, nullptr};
            EnumWindows(
                [](HWND h, LPARAM lp) -> BOOL {
                    auto& c = *(C*)lp;
                    DWORD pid = 0;
                    GetWindowThreadProcessId(h, &pid);
                    if (pid == c.pid && IsWindowVisible(h) && classOf(h) == L"TLProtoHelper") c.h = h;
                    return !c.h;
                },
                (LPARAM)&c);
            target = c.h;
        }
        name = L"helper";
    } else {
        target = findMainWindow(o.target);
        if (target) {
            GetWindowPlacement(target, &saved);
            if (IsZoomed(target)) {
                logf(L"%s: окно развёрнуто — замер пропущен (не меняю окна пользователя)", o.target.c_str());
                return 3;
            }
            SetWindowPos(target, HWND_TOP, x0, y0, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE);
        }
    }
    if (!target) {
        logf(L"окно %s не найдено", o.target.c_str());
        return 2;
    }
    Sleep(300);
    RECT wr;
    GetWindowRect(target, &wr);
    const RECT fb0 = frameBounds(target);
    const int ww = fb0.right - fb0.left;
    RECT band{std::max(mi.rcMonitor.left, fb0.left - 40), fb0.top - 30, std::min(mi.rcMonitor.right, fb0.right + o.range + 40), fb0.top + 80};
    HWND backdrop = createBackdrop(band, target);

    OverlayOptions oo;
    oo.side = o.side;
    oo.forceActive = true;
    oo.logMoves = true;
    oo.child = o.child;
    oo.hookGlobal = o.hookGlobal;
    oo.follow = o.follow;
    Overlay ov(target, oo);
    ov.start();
    for (int i = 0; i < 200 && ov.state() == 0; ++i) Sleep(20);
    if (ov.state() != 1) {
        logf(L"накладка не встала (%d)", ov.state());
        ov.stop();
        ov.join();
        DestroyWindow(backdrop);
        if (pi.hProcess) TerminateProcess(pi.hProcess, 0);
        return 4;
    }
    Sleep(250);
    const POINT red0 = ov.redCenterScreen();
    const int cy = red0.y;
    logf(L"замер: %s, %s, %.0f пикс/с (%s), шаг %.2f пикс, экран %.0f Гц, окно %d пикс шириной, ряд y=%d", name.c_str(),
         o.side == Side::Right ? L"справа" : L"слева", o.speed, o.realDrag ? L"настоящее перетаскивание" : o.vblank ? L"шаг на обновлении экрана" : L"шаг раз в 1 мс",
         step, hz, ww, cy);

    // Захват: ряд кнопок по всей ширине подложки + 22 пикселя выше и ниже — для полосы кадров
    std::mutex fmx;
    std::vector<FrameRec> frames;
    frames.reserve(4000);
    MonitorCapture cap;
    const int half = 22;
    RECT rows{band.left, cy - half, band.right, cy + half + 1};
    cap.start(mon, [&](ID3D11Texture2D* tex, int64_t qpc) {
        Image img;
        if (!cap.read(tex, rows, img)) return;
        FrameRec fr;
        fr.qpc = qpc;
        const int ry = cy - rows.top;
        int best0 = -1, bestLen = 0, run0 = -1;
        for (int x = 0; x <= img.w; ++x) {
            const bool red = x < img.w && isRed(img.at(x, ry));
            if (red && run0 < 0) run0 = x;
            if (!red && run0 >= 0) {
                if (x - run0 > bestLen) bestLen = x - run0, best0 = run0;
                run0 = -1;
            }
        }
        if (best0 >= 0 && bestLen >= 4) fr.red = rows.left + best0 + (bestLen - 1) / 2.0;
        for (int x = 0; x < img.w; ++x)
            if (!isBackdrop(img.at(x, ry))) {
                fr.edgeL = rows.left + x;
                break;
            }
        for (int x = img.w - 1; x >= 0; --x)
            if (!isBackdrop(img.at(x, ry))) {
                fr.edgeR = rows.left + x;
                break;
            }
        if (fr.red >= 0) {
            const int cx0 = (int)fr.red - rows.left + (o.side == Side::Right ? -150 : -90);
            const int cw = 270;
            fr.cropX0 = rows.left + cx0;
            fr.crop.w = cw, fr.crop.h = img.h;
            fr.crop.px.assign((size_t)cw * img.h * 4, 0);
            for (int y = 0; y < img.h; ++y)
                for (int x = 0; x < cw; ++x)
                    if (cx0 + x >= 0 && cx0 + x < img.w) memcpy(fr.crop.at(x, y), img.at(cx0 + x, y), 4);
        }
        std::lock_guard lk(fmx);
        frames.push_back(std::move(fr));
    });

    Sleep(450); // покой
    const int64_t moveStart = qpcNow();
    POINT cursorSaved{};
    if (o.realDrag) {
        // Настоящее перетаскивание: нажать на заголовок и вести мышь (модальный цикл Windows двигает окно в его потоке)
        GetCursorPos(&cursorSaved);
        const RECT f = frameBounds(target);
        const int gx = f.left + 120, gy = f.top + 14;
        ComPtr<IDXGIOutput> out = outputFor(mon);
        SetCursorPos(gx, gy);
        if (out) out->WaitForVBlank();
        sendMouse(MOUSEEVENTF_LEFTDOWN, gx, gy);
        Sleep(60);
        double pos = 0;
        int dir = 1;
        for (int i = 0; i < steps; ++i) {
            pos += dir * step;
            if (pos >= o.range) pos = o.range, dir = -1;
            if (pos <= 0) pos = 0, dir = 1;
            sendMouse(MOUSEEVENTF_MOVE, gx + (int)lround(pos), gy);
            if (out) out->WaitForVBlank();
            else Sleep(4);
        }
        sendMouse(MOUSEEVENTF_LEFTUP, gx + (int)lround(pos), gy);
        Sleep(50);
        SetCursorPos(cursorSaved.x, cursorSaved.y);
    } else if (pi.hProcess) {
        PostMessageW(target, WM_APP + 1, 0, 0);
        for (int i = 0; i < 6000 && !sm->done; ++i) Sleep(5);
    } else {
        moveLoop(target, sm, false);
    }
    const int64_t moveEnd = qpcNow();
    Sleep(450);
    cap.stop();
    Sleep(50);

    const std::vector<MoveRecord> om = ov.moves();
    ov.stop();
    ov.join();
    DestroyWindow(backdrop);
    if (pi.hProcess) {
        PostMessageW(target, WM_CLOSE, 0, 0);
        WaitForSingleObject(pi.hProcess, 2000);
        CloseHandle(pi.hProcess);
        CloseHandle(pi.hThread);
    } else {
        SetWindowPlacement(target, &saved);
    }

    // ---------- разбор ----------
    std::lock_guard lk(fmx);
    LARGE_INTEGER fq;
    QueryPerformanceFrequency(&fq);
    auto ms = [&](int64_t q) { return q * 1000.0 / fq.QuadPart; };
    const bool right = o.side == Side::Right;
    auto rel = [&](const FrameRec& f) { return f.red - (right ? f.edgeR : f.edgeL); };
    std::vector<double> rest;
    for (auto& f : frames)
        if (f.red >= 0 && f.edgeL >= 0 && (f.qpc < moveStart || ms(f.qpc - moveEnd) > 150)) rest.push_back(rel(f));
    const double rest0 = median(rest);
    // Скорость окна в кадре — по краю окна в соседних кадрах
    struct Row {
        double t, off, v, lagMs;
        int idx;
    };
    std::vector<Row> rowsOut;
    std::vector<double> absOff, lagMsV;
    int inStep = 0, moving = 0;
    for (size_t i = 1; i + 1 < frames.size(); ++i) {
        const FrameRec &a = frames[i - 1], &f = frames[i], &b = frames[i + 1];
        if (f.red < 0 || f.edgeL < 0 || a.edgeL < 0 || b.edgeL < 0) continue;
        const double ea = right ? a.edgeR : a.edgeL, eb = right ? b.edgeR : b.edgeL;
        const double dt = ms(b.qpc - a.qpc);
        if (dt <= 0) continue;
        const double v = (eb - ea) / dt; // пикс/мс
        const double off = rel(f) - rest0;
        Row r{ms(f.qpc - moveStart), off, v, 0, (int)i};
        // Отставание: накладка позади окна по ходу движения; только при ровном ходе (не на развороте)
        const double va = (right ? f.edgeR : f.edgeL) - ea, vb = eb - (right ? f.edgeR : f.edgeL);
        const bool steady = std::fabs(v) > o.speed / 1000.0 * 0.5 && va * vb > 0;
        if (steady) {
            r.lagMs = -off / v;
            lagMsV.push_back(r.lagMs);
            absOff.push_back(std::fabs(off));
            ++moving;
            if (std::fabs(off) < 1.01) ++inStep;
        }
        rowsOut.push_back(r);
    }
    const double frameMs = 1000.0 / hz;
    const double capSec = frames.size() > 1 ? ms(frames.back().qpc - frames.front().qpc) / 1000.0 : 0;
    // Задержка события: сдвиг окна (журнал испытуемого) → накладка сдвинута (журнал накладки)
    std::vector<double> evLat, doneLat;
    const LONG nMoves = std::min<LONG>((LONG)sm->count, kMaxMoves);
    for (const MoveRecord& m : om) {
        int64_t best = 0;
        for (LONG k = 0; k < nMoves; ++k)
            if (sm->x[k] == m.x && sm->qpc[k] <= m.eventQpc && sm->qpc[k] > best) best = sm->qpc[k];
        if (best && ms(m.eventQpc - best) < 200) evLat.push_back(ms(m.eventQpc - best)), doneLat.push_back(ms(m.doneQpc - best));
    }

    wchar_t tag[200];
    swprintf_s(tag, L"%s-%s-%d%s%s%s", name.c_str(), right ? L"right" : L"left", (int)o.speed, o.realDrag ? L"-drag" : o.vblank ? L"" : L"-1ms",
               o.child ? L"-child" : L"", !o.follow ? L"-nofollow" : o.hookGlobal ? L"" : L"-pid");
    const std::wstring base = o.outDir + L"\\lag-" + tag;
    FILE* fo = nullptr;
    _wfopen_s(&fo, (base + L".txt").c_str(), L"w, ccs=UTF-8");
    auto both = [&](const wchar_t* fmt, auto... args) {
        wchar_t buf[1000];
        swprintf_s(buf, fmt, args...);
        logf(L"%s", buf);
        if (fo) fwprintf(fo, L"%s\n", buf);
    };
    both(L"Замер %s: %.0f пикс/с, экран %.0f Гц (кадр %.2f мс), захват %zu кадров за %.1f с (%.0f к/с)", tag, o.speed, hz, frameMs,
         frames.size(), capSec, capSec > 0 ? frames.size() / capSec : 0);
    both(L"Покой: красная в %.1f пикс от %s края окна (%zu кадров)", rest0, right ? L"правого" : L"левого", rest.size());
    if (moving) {
        std::vector<double> lagF;
        for (double l : lagMsV) lagF.push_back(l / frameMs);
        int f0 = 0, f1 = 0, f2 = 0;
        for (double l : lagF) (l < 0.5 ? f0 : l < 1.5 ? f1 : f2)++;
        both(L"В движении %d кадров: накладка вровень с окном (±1 пикс) в %.0f%%", moving, 100.0 * inStep / moving);
        both(L"Сдвиг накладки: медиана %.1f пикс, 90%% — до %.1f, худший %.1f пикс", median(absOff), pct(absOff, 0.9), pct(absOff, 1.0));
        both(L"Отставание: медиана %.2f мс (%.2f кадра), 90%% — до %.2f мс, худшее %.2f мс", median(lagMsV), median(lagMsV) / frameMs,
             pct(lagMsV, 0.9), pct(lagMsV, 1.0));
        both(L"Кадры: вровень %d, на 1 кадр позади %d, на 2+ кадра %d", f0, f1, f2);
    } else {
        both(L"В движении кадров с накладкой не нашлось");
    }
    if (!evLat.empty())
        both(L"Событие о сдвиге окна приходит через %.2f мс (90%% — %.2f), накладка сдвинута через %.2f мс (90%% — %.2f), сдвигов %zu",
             median(evLat), pct(evLat, 0.9), median(doneLat), pct(doneLat, 0.9), evLat.size());
    else
        both(L"Событий о сдвиге, совпавших с журналом окна: 0 (накладка сдвигов: %zu, окно сдвигов: %ld)", om.size(), nMoves);
    if (fo) fclose(fo);

    // Все кадры — CSV
    if (_wfopen_s(&fo, (base + L"-frames.csv").c_str(), L"w, ccs=UTF-8") == 0 && fo) {
        fwprintf(fo, L"t_ms,red_x,edge_l,edge_r,off_px,v_px_per_ms,lag_ms\n");
        size_t ri = 0;
        for (size_t i = 0; i < frames.size(); ++i) {
            const FrameRec& f = frames[i];
            double off = f.red >= 0 && f.edgeL >= 0 ? rel(f) - rest0 : NAN, v = NAN, lag = NAN;
            while (ri < rowsOut.size() && rowsOut[ri].idx < (int)i) ++ri;
            if (ri < rowsOut.size() && rowsOut[ri].idx == (int)i) v = rowsOut[ri].v, lag = rowsOut[ri].lagMs;
            fwprintf(fo, L"%.2f,%.1f,%d,%d,%.1f,%.3f,%.2f\n", ms(f.qpc - moveStart), f.red, f.edgeL, f.edgeR, off, v, lag);
        }
        fclose(fo);
    }

    // Журналы сдвигов: окна (его поток) и накладки (событие → SetWindowPos)
    if (_wfopen_s(&fo, (base + L"-moves.csv").c_str(), L"w, ccs=UTF-8") == 0 && fo) {
        fwprintf(fo, L"who,t_ms,done_ms,x\n");
        for (LONG k = 0; k < nMoves; ++k) fwprintf(fo, L"window,%.3f,,%d\n", ms(sm->qpc[k] - moveStart), sm->x[k]);
        for (const MoveRecord& m : om) fwprintf(fo, L"overlay,%.3f,%.3f,%d\n", ms(m.eventQpc - moveStart), ms(m.doneQpc - moveStart), m.x);
        fclose(fo);
    }

    // Полоса кадров: покой, затем подряд кадры на ходу вправо и влево (увеличение 2×)
    std::vector<int> pick;
    for (size_t i = 0; i < frames.size(); ++i)
        if (frames[i].qpc < moveStart && !frames[i].crop.px.empty()) {
            pick.push_back((int)i);
            break;
        }
    auto pickRun = [&](int sign) {
        for (const Row& r : rowsOut)
            if (r.t > 80 && r.v * sign > 0 && std::fabs(r.v) > o.speed / 1000.0 * 0.6 && !frames[r.idx].crop.px.empty()) {
                for (int k = 0; k < 8 && r.idx + k < (int)frames.size(); ++k)
                    if (!frames[r.idx + k].crop.px.empty()) pick.push_back(r.idx + k);
                return;
            }
    };
    pickRun(1);
    pickRun(-1);
    if (!pick.empty()) {
        const int z = 2, cw = 270 * z, ch = (2 * half + 1) * z, labelW = 230;
        Image strip;
        strip.w = cw + labelW, strip.h = (int)pick.size() * (ch + 4);
        strip.px.assign((size_t)strip.w * strip.h * 4, 40);
        for (size_t n = 0; n < pick.size(); ++n) {
            const FrameRec& f = frames[pick[n]];
            blit(strip, zoomNearest(f.crop, z), labelW, (int)n * (ch + 4));
            wchar_t lab[120];
            const double off = f.red >= 0 && f.edgeL >= 0 ? rel(f) - rest0 : 0;
            double v = 0;
            for (const Row& r : rowsOut)
                if (r.idx == pick[n]) v = r.v;
            swprintf_s(lab, L"%+.1f мс  сдвиг %+.0f пикс", ms(f.qpc - moveStart), off);
            drawLabel(strip, 8, (int)n * (ch + 4) + 10, n == 0 ? L"покой" : lab);
            if (n) {
                swprintf_s(lab, L"окно %s %.0f пикс/с", v > 0 ? L"→" : L"←", std::fabs(v) * 1000);
                drawLabel(strip, 8, (int)n * (ch + 4) + 34, lab, RGB(200, 200, 200));
            }
        }
        savePng(strip, base + L"-strip.png");
    }
    UnmapViewOfFile(sm);
    CloseHandle(map);
    return 0;
}

} // namespace tl
