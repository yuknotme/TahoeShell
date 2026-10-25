// Лаборатория «Джинна»: как сворачивается окно, которое программа сворачивает сама, без нашего предупреждения (так
// Discord и Steam сворачиваются своими кнопками), — с разными ответами Windows на HSHELL_GETMINRECT, с выключенными
// заранее анимациями Windows и с подготовкой (как кнопка «Свернуть»). Окно «чужое» — в своём потоке; экран
// записывается по кадрам композитора (ScreenProbe). Итог — lab.log: по каждому способу, кадр за кадром, что видно в
// точках окна (W — окно или его картинка, B — фон под окном, M — смесь: «призрак» или край воронки), и листы кадров.
//   TahoeShell.exe --child --config <…> --shaders <…> --genie-lab <папка>
// Основной TahoeShell перед этим остановить (.\stop.ps1): иначе на сворачивание отвечают обе оболочки

#include "app/App.h"
#include "app/ScreenProbe.h"
#include "core/Log.h"
#include "platform/Launcher.h"
#include "render/Snapshot.h"

#include <thread>

namespace tahoe {

namespace {
constexpr UINT_PTR kTimerSelfTest = 4; // тот же будильник, что у самопроверки (App::runSelfTestStep)
constexpr COLORREF kLabWindow = RGB(230, 30, 200), kLabStage = RGB(20, 200, 60);
constexpr UINT WM_LAB_MINIMIZE = WM_APP + 101, WM_LAB_RESTORE = WM_APP + 102, WM_LAB_QUIT = WM_APP + 103, WM_LAB_MAXIMIZE = WM_APP + 104;

ScreenProbe g_probe;
std::atomic<double> g_minimizedAt{0}; // по часам g_probe: когда программа вызвала ShowWindow(SW_MINIMIZE)
std::atomic<int64_t> g_minimizedQpc{0}; // то же — QPC
// Когда о сворачивании окна лаборатории сказали события Windows (свой крючок на поток окна: события своего процесса
// WindowTracker не слушает) — первые после сворачивания: окно сдвинуто свёрнутым, активно другое, начало сворачивания
HWND g_eventWindow = nullptr;
int64_t g_evIconicMove = 0, g_evForeground = 0, g_evMinimizeStart = 0, g_evStateChange = 0;
void CALLBACK labEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD) {
    if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF || !g_eventWindow) return;
    LARGE_INTEGER q{};
    QueryPerformanceCounter(&q);
    if (event == EVENT_OBJECT_LOCATIONCHANGE && hwnd == g_eventWindow && IsIconic(hwnd) && !g_evIconicMove) g_evIconicMove = q.QuadPart;
    if (event == EVENT_SYSTEM_FOREGROUND && hwnd != g_eventWindow && !g_evForeground) g_evForeground = q.QuadPart;
    if (event == EVENT_SYSTEM_MINIMIZESTART && hwnd == g_eventWindow && !g_evMinimizeStart) g_evMinimizeStart = q.QuadPart;
    if (event == EVENT_OBJECT_STATECHANGE && hwnd == g_eventWindow && !g_evStateChange) g_evStateChange = q.QuadPart;
}

LRESULT CALLBACK labProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_PAINT: {
        PAINTSTRUCT ps;
        HDC dc = BeginPaint(h, &ps);
        RECT rc;
        GetClientRect(h, &rc);
        HBRUSH b = CreateSolidBrush(GetPropW(h, L"stage") ? kLabStage : kLabWindow);
        FillRect(dc, &rc, b);
        DeleteObject(b);
        EndPaint(h, &ps);
        return 0;
    }
    case WM_LAB_MINIMIZE: {
        LARGE_INTEGER q{};
        QueryPerformanceCounter(&q);
        g_minimizedQpc = q.QuadPart;
        g_minimizedAt = g_probe.nowMs();
        ShowWindow(h, SW_MINIMIZE);
        return 0;
    }
    case WM_LAB_RESTORE:
        ShowWindow(h, SW_RESTORE);
        return 0;
    case WM_LAB_MAXIMIZE: {
        LARGE_INTEGER q{};
        QueryPerformanceCounter(&q);
        g_minimizedQpc = q.QuadPart;
        g_minimizedAt = g_probe.nowMs();
        ShowWindow(h, SW_MAXIMIZE);
        return 0;
    }
    case WM_LAB_QUIT:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(h, msg, wp, lp);
}

struct LabApp {
    HWND window = nullptr, stage = nullptr;
    std::thread thread;
};

// «Программа»: сцена (сплошной фон, чтобы отличать фон от окна) и окно перед ней — в своём потоке, как у чужого процесса
void startLabApp(LabApp& app, const RECT& stageRect, const RECT& windowRect) {
    std::atomic<bool> ready{false};
    app.thread = std::thread([&] {
        HINSTANCE inst = GetModuleHandleW(nullptr);
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = labProc;
        wc.hInstance = inst;
        wc.lpszClassName = L"TahoeShell.GenieLab";
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        app.stage = CreateWindowExW(0, wc.lpszClassName, L"Сцена", WS_POPUP, stageRect.left, stageRect.top, stageRect.right - stageRect.left,
                                    stageRect.bottom - stageRect.top, nullptr, nullptr, inst, nullptr);
        SetPropW(app.stage, L"stage", (HANDLE)1);
        app.window = CreateWindowExW(0, wc.lpszClassName, L"Лаборатория «Джинна»", WS_OVERLAPPEDWINDOW, windowRect.left, windowRect.top,
                                     windowRect.right - windowRect.left, windowRect.bottom - windowRect.top, nullptr, nullptr, inst, nullptr);
        ShowWindow(app.stage, SW_SHOWNOACTIVATE);
        ShowWindow(app.window, SW_SHOW);
        ready = true;
        MSG m;
        while (GetMessageW(&m, nullptr, 0, 0) > 0) {
            TranslateMessage(&m);
            DispatchMessageW(&m);
        }
        DestroyWindow(app.window);
        DestroyWindow(app.stage);
    });
    while (!ready) Sleep(5);
}

char classify(uint32_t c) {
    auto match = [](uint32_t a, COLORREF b) {
        const int r = (int)((a >> 16) & 255) - GetRValue(b), g = (int)((a >> 8) & 255) - GetGValue(b), bl = (int)(a & 255) - GetBValue(b);
        return std::abs(r) <= 40 && std::abs(g) <= 40 && std::abs(bl) <= 40;
    };
    return match(c, kLabWindow) ? 'W' : match(c, kLabStage) ? 'B' : 'M';
}
} // namespace

void App::startGenieLab() {
    CreateDirectoryW(opts_.genieLabDir.c_str(), nullptr);
    const std::wstring dir = opts_.genieLabDir + L"\\";
    auto app = std::make_shared<LabApp>();
    const RECT& mr = dockMonitor_.rect;
    const int cx = (mr.left + mr.right) / 2, cy = (mr.top + mr.bottom) / 2 - 60;
    const RECT stage{cx - 520, cy - 380, cx + 520, cy + 380};
    const RECT win{cx - 330, cy - 220, cx + 330, cy + 220};
    auto& S = testSteps_;
    // Сцена — поверх остальных окон (под окном лаборатории — только она)
    S.push_back({1500, [=]() mutable {
        startLabApp(*app, stage, win);
        activateWindowNow(app->stage);
    }});
    S.push_back({300, [=]() mutable {
        activateWindowNow(app->window);
        // Свой крючок на события потока окна лаборатории (только для замера, рядом с WindowTracker)
        const DWORD tid = GetWindowThreadProcessId(app->window, nullptr);
        SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, labEventProc, 0, 0, WINEVENT_OUTOFCONTEXT);
        SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZESTART, nullptr, labEventProc, 0, tid, WINEVENT_OUTOFCONTEXT);
        SetWinEventHook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, nullptr, labEventProc, 0, tid, WINEVENT_OUTOFCONTEXT);
        SetWinEventHook(EVENT_OBJECT_STATECHANGE, EVENT_OBJECT_STATECHANGE, nullptr, labEventProc, 0, tid, WINEVENT_OUTOFCONTEXT);
    }});
    struct Mode {
        const char* name;
        int minRect; // Dock::setLabMinRect
        bool arm, prepare;
        bool maximize = false, suspend = false; // развернуть, а не свернуть; анимации Windows на это время включить (suspendArm)
        bool reverse = false; // окно перед этим развернуть из Dock (обратный «Джинн»), а не самой программой
        int repaints = 0;     // перед сворачиванием окно перерисовывается столько раз (картинка наготове обновляется)
        int busyMs = 0;       // поток окон оболочки занят столько в миг сворачивания (стекло под живыми обоями и т. п.)
        int suspendMs = 700;  // suspend: анимации Windows включены столько
        bool press = false;   // перед сворачиванием — нажатие и отпускание у правого верхнего угла окна (своя кнопка программы)
    };
    // [M] Первый прогон (24.10.2026, кадры через 16.7 мс): с ответом «место окна», пустым прямоугольником и без ответа
    // Windows всё равно растворяет окно (призрак 100–130 мс); с выключенными заранее анимациями и с подготовкой — нет
    // [M] Второй (кадры 240 Гц): без подготовки окно исчезает через 7–10 мс, Windows сообщает о сворачивании через 4–6 мс —
    // картинка, нарисованная заранее (standBy), успевает всегда. Развернуть активное окно: анимации у него выключены —
    // мгновенно; включённые на время (suspendArm, как от двойного нажатия по заголовку) — анимирует Windows
    // [M] Третий: ответ Windows местом миниатюры «призрак» не убирает. Событие о сворачивании — первое (сдвиг окна в
    // свёрнутое место приходит тогда же, смена активного окна — через 12–17 мс); если поток окон в этот миг занят, он
    // разбирает событие позже — картинку наготове показывает сторож в своём потоке (busy)
    static const Mode modes[] = {{"own-rect", 0, false, false},
                                 {"armed", 0, true, false},   {"armed-2", 0, true, false},
                                 {"armed-busy", 0, true, false, false, false, false, 0, 15}, {"armed-busy-2", 0, true, false, false, false, false, 2, 25},
                                 {"prepared", 0, true, true},         {"max-armed", 0, true, false, true, false},
                                 {"max-suspended", 0, true, false, true, true},
                                 {"max-short", 0, true, false, true, true, false, 0, 0, 100},
                                 {"learn-1", 0, true, false, false, false, false, 0, 0, 700, true},
                                 {"learn-2", 0, true, false, false, false, false, 0, 0, 700, true},
                                 {"after-reverse", 0, true, false, false, false, true},
                                 {"after-reverse-2", 0, true, false, false, false, true},
                                 {"armed-repaint", 0, true, false, false, false, false, 6}};
    for (const Mode& mode : modes) {
        // Окно — снова на месте и активное, анимации Windows у него — как в этом способе
        S.push_back({300, [=]() mutable {
            dock_.setLabNoArm(!mode.arm);
            dock_.setLabMinRect(mode.minRect);
            if (mode.reverse && IsIconic(app->window)) activateWindow(app->window); // из миниатюры в Dock — обратный «Джинн»
            else if (IsIconic(app->window) || IsZoomed(app->window)) PostMessageW(app->window, WM_LAB_RESTORE, 0, 0);
        }});
        S.push_back({mode.reverse ? 1300 : 600, [=]() mutable {
            activateWindowNow(app->window);
            dock_.armMinimize(app->window);
            RedrawWindow(app->window, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW);
        }});
        // Окно перерисовывается — картинка наготове обновляется (не чаще раза в 0.1 с): цепочка кадров не должна застревать
        for (int k = 0; k < mode.repaints; ++k)
            S.push_back({160, [=]() mutable { RedrawWindow(app->window, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW); }});
        // Захват окна успел отдать кадр; запись экрана — с запасом до сворачивания
        S.push_back({700, [=]() mutable { g_probe.start(dockMonitor_.handle, stage, 3); }});
        // Своя кнопка программы: нажатие у правого верхнего угла окна — как от хука мыши (WM_APP_MINIMIZE_SOON)
        const LPARAM pressAt = MAKELPARAM((SHORT)(win.right - 60), (SHORT)(win.top + 60));
        if (mode.press) S.push_back({120, [=]() mutable { minimizeSoon(0, pressAt); }});
        S.push_back({mode.press ? 80 : 120, [=]() mutable {
            if (mode.press) minimizeSoon(2, pressAt);
            tracker_.labWatch = app->window;
            tracker_.labIconicMoveQpc = tracker_.labForegroundQpc = 0;
            g_eventWindow = app->window;
            g_evIconicMove = g_evForeground = g_evMinimizeStart = g_evStateChange = 0;
            if (mode.prepare) prepareMinimize(app->window, 600);
            if (mode.suspend) dock_.suspendArm(app->window, (DWORD)mode.suspendMs);
            PostMessageW(app->window, mode.maximize ? WM_LAB_MAXIMIZE : WM_LAB_MINIMIZE, 0, 0);
            if (mode.busyMs) Sleep((DWORD)mode.busyMs); // поток окон занят — события ждут его
        }});
        S.push_back({900, [=]() mutable {
            g_probe.stop();
            const auto frames = g_probe.frames();
            const double t0 = g_minimizedAt.load();
            const auto info = dock_.testInfo();
            const POINT pts[] = {{(win.left + win.right) / 2, (win.top + win.bottom) / 2},
                                 {win.left + 40, win.bottom - 40},
                                 {win.right - 40, win.bottom - 40},
                                 {(win.left + win.right) / 2, win.top + 110},
                                 {stage.left + 30, stage.top + 30}}; // за окном: развёрнутое окно накроет и его
            std::string log = std::string("== ") + mode.name + " ==\n";
            char buf[256];
            snprintf(buf, sizeof(buf), "frames %zu, minimize at %.1f ms; genie prepared %d, stand-in %d\n", frames.size(), t0,
                     (int)info.geniePrepared, (int)info.genieStandIn);
            log += buf;
            {
                LARGE_INTEGER f{};
                QueryPerformanceFrequency(&f);
                const double ms = 1000.0 / (double)f.QuadPart;
                const int64_t at = g_minimizedQpc.load();
                auto rel = [&](int64_t q) { return q ? (double)(q - at) * ms : -1.0; };
                snprintf(buf, sizeof(buf), "events: window moved minimized at %+.1f ms, other window active at %+.1f ms, minimize start at %+.1f ms, "
                         "state change at %+.1f ms\n", rel(g_evIconicMove), rel(g_evForeground), rel(g_evMinimizeStart), rel(g_evStateChange));
                log += buf;
                tracker_.labWatch = nullptr;
            }
            if (info.genieStandIn && info.standInFrom) {
                LARGE_INTEGER f{};
                QueryPerformanceFrequency(&f);
                const double ms = 1000.0 / (double)f.QuadPart;
                snprintf(buf, sizeof(buf), "stand-in: event at %+.1f ms, watcher showed it at %+.1f ms, Dock heard of it at %+.1f ms, picture up at %+.1f ms\n",
                         (double)(tracker_.lastMinimizeEventQpc - g_minimizedQpc.load()) * ms,
                         info.watchShownAt > g_minimizedQpc.load() ? (double)(info.watchShownAt - g_minimizedQpc.load()) * ms : -1.0,
                         (double)(info.standInFrom - g_minimizedQpc.load()) * ms, (double)(info.standInTo - g_minimizedQpc.load()) * ms);
                log += buf;
            }
            // По кадрам: время от сворачивания и что в точках (середина, низ слева, низ справа, верх)
            int blinks = 0, mixed = 0, firstGone = -1, gaps = 0;
            bool seenGone = false;
            for (const auto& f : frames) {
                const double t = f.ms - t0;
                if (t < -25 || t > 450) continue;
                std::string row;
                for (POINT p : pts) row += classify(g_probe.colorAt(f, p));
                snprintf(buf, sizeof(buf), "%+7.1f ms  %s  %06X\n", t, row.c_str(), g_probe.colorAt(f, pts[0]));
                log += buf;
                if (t >= 0 && t <= 90) {
                    if (row[0] == 'B') seenGone = true;
                    else if (seenGone && row[0] == 'W') ++blinks; // середина: фон, потом снова окно — мигание
                }
                if (t >= 0 && t <= 300 && (row[1] == 'M' || row[2] == 'M')) ++mixed;
                if (t >= 0 && t <= 60 && row[0] == 'B' && row[3] == 'B') ++gaps; // ни окна, ни его картинки
                if (firstGone < 0 && t >= 0 && row[0] != 'W') firstGone = (int)t;
            }
            snprintf(buf, sizeof(buf), "SUMMARY %s: empty frames %d, blink frames %d, mixed corner frames %d (ghost), center left the window at %d ms\n\n",
                     mode.name, gaps, blinks, mixed, firstGone);
            log += buf;
            testLog_ += log;
            TLOG("genie lab: %s", buf);
            // Лист кадров: от 10 мс до сворачивания, по шесть в ряд
            std::vector<const ScreenProbe::Frame*> pick;
            for (const auto& f : frames)
                if (f.ms - t0 >= -10 && pick.size() < 36) pick.push_back(&f);
            if (!pick.empty()) {
                const int fw = pick[0]->w, fh = pick[0]->h, cols = 6, rows = (int)(pick.size() + cols - 1) / cols;
                std::vector<uint8_t> sheet((size_t)fw * cols * fh * rows * 4, 40);
                for (size_t i = 0; i < pick.size(); ++i) {
                    const auto& f = *pick[i];
                    const int ox = (int)(i % cols) * fw, oy = (int)(i / cols) * fh;
                    for (int y = 0; y < fh && y < f.h; ++y)
                        for (int x = 0; x < fw && x < f.w; ++x) {
                            const uint8_t* s = &f.bgra[((size_t)y * f.w + x) * 4];
                            uint8_t* d = &sheet[((size_t)(oy + y) * fw * cols + ox + x) * 4];
                            d[0] = s[0], d[1] = s[1], d[2] = s[2], d[3] = 255;
                        }
                }
                writePngFile(dev_, sheet, (UINT)(fw * cols), (UINT)(fh * rows), dir + widen(mode.name) + L"-frames.png");
            }
            dock_.setLabMinRect(0);
        }});
        // «Джинн» доиграл; миниатюра — в Dock
        S.push_back({800, [=]() mutable {}});
    }
    S.push_back({300, [=]() mutable {
        dock_.setLabNoArm(false);
        PostMessageW(app->window, WM_LAB_QUIT, 0, 0);
        if (app->thread.joinable()) app->thread.join();
        writeFileUtf8(dir + L"lab.log", testLog_);
        PostMessageW(wnd_, WM_CLOSE, 0, 0);
    }});
    testIndex_ = 0;
    SetTimer(wnd_, kTimerSelfTest, testSteps_.front().delayMs, nullptr);
}

} // namespace tahoe
