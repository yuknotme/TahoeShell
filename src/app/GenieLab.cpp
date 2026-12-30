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
constexpr UINT WM_LAB_MINIMIZE = WM_APP + 101, WM_LAB_RESTORE = WM_APP + 102, WM_LAB_QUIT = WM_APP + 103, WM_LAB_MAXIMIZE = WM_APP + 104,
               WM_LAB_MOVE = WM_APP + 105, WM_LAB_HIDE = WM_APP + 106, WM_LAB_PLACE = WM_APP + 107;
RECT g_labWin{}; // где окно лаборатории стоит (WM_LAB_PLACE — снова туда, показанным)

ScreenProbe g_probe;
// Угол окна в полном разрешении (у g_probe — каждая третья точка): видна ли подкладка из-под скруглённого угла, пока
// она лежит под окном до сворачивания ([M] пользователь, 30.10.2026: «видно, что край не скруглённый»)
ScreenProbe g_cornerProbe;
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
    case WM_LAB_MOVE:
    case WM_LAB_HIDE: {
        // Окно уходит само (программа двигает или закрывает его): под ним не должна остаться его картинка
        LARGE_INTEGER q{};
        QueryPerformanceCounter(&q);
        g_minimizedQpc = q.QuadPart;
        g_minimizedAt = g_probe.nowMs();
        if (msg == WM_LAB_HIDE) ShowWindow(h, SW_HIDE);
        else SetWindowPos(h, nullptr, g_labWin.left + (int)wp, g_labWin.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        return 0;
    }
    case WM_LAB_PLACE:
        SetWindowPos(h, nullptr, g_labWin.left, g_labWin.top, g_labWin.right - g_labWin.left, g_labWin.bottom - g_labWin.top,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_SHOWWINDOW);
        return 0;
    case WM_LAB_QUIT:
        PostQuitMessage(0);
        return 0;
    case WM_NCCALCSIZE:
        if (wp && GetPropW(h, L"frameless")) return 0; // без системной рамки — как Steam, Discord
        break;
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

// Право вывести чужое окно вперёд — как у Dock после щелчка по нему: щелчок SendInput (без движения мыши) по своему
// окошку прямо под курсором — не активируется (WS_EX_NOACTIVATE), почти прозрачное, но ввод получил наш процесс.
// [M] Без этого лаборатория чужие окна вперёд не выводит (замок переднего плана на этом ПК не истекает): окно
// разворачивалось позади других, а не свёрнутое — не было активным (и анимации Windows у него не выключены)
static LRESULT CALLBACK clickerProc(HWND h, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(h, msg, wp, lp);
}

static HWND g_clicker = nullptr;

bool clickForForeground() {
    if (!g_clicker) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = clickerProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"TahoeShell.LabClicker";
        RegisterClassExW(&wc);
        g_clicker = CreateWindowExW(WS_EX_LAYERED | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, wc.lpszClassName, L"", WS_POPUP, 0, 0, 1, 1,
                                    nullptr, nullptr, wc.hInstance, nullptr);
        if (!g_clicker) return false;
        SetLayeredWindowAttributes(g_clicker, 0, 1, LWA_ALPHA);
    }
    POINT c{};
    GetCursorPos(&c);
    SetWindowPos(g_clicker, HWND_TOPMOST, c.x - 20, c.y - 20, 40, 40, SWP_NOACTIVATE | SWP_SHOWWINDOW);
    if (WindowFromPoint(c) != g_clicker) { // под курсором не наше окошко (мышь двигают) — не щёлкать
        ShowWindow(g_clicker, SW_HIDE);
        return false;
    }
    INPUT in[2]{};
    in[0].type = in[1].type = INPUT_MOUSE;
    in[0].mi.dwExtraInfo=in[1].mi.dwExtraInfo=kTahoePointerReplay;
    in[0].mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
    in[1].mi.dwFlags = MOUSEEVENTF_LEFTUP;
    return SendInput(2, in, sizeof(INPUT)) == 2;
}


void App::startGenieLab() {
    CreateDirectoryW(opts_.genieLabDir.c_str(), nullptr);
    const std::wstring dir = opts_.genieLabDir + L"\\";
    auto app = std::make_shared<LabApp>();
    const RECT& mr = dockMonitor_.rect;
    const int cx = (mr.left + mr.right) / 2, cy = (mr.top + mr.bottom) / 2 - 60;
    const RECT stage{cx - 520, cy - 380, cx + 520, cy + 380};
    const RECT win{cx - 330, cy - 220, cx + 330, cy + 220};
    g_labWin = win;
    auto displaced = std::make_shared<bool>(false); // окно сдвинули или спрятали — следующему способу вернуть
    auto underlaid = std::make_shared<bool>(false); // перед действием картинка окна лежала под ним
    auto cornerVis = std::make_shared<RECT>();      // видимые края окна, когда записывали угол
    auto pressMs = std::make_shared<double>(-1);    // когда нажали у угла (часы g_cornerProbe)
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
        bool frameless = false; // окно без системной рамки (как Steam)
        bool desktop = false;   // без сцены: за окном — рабочий стол и прочие окна (как в самопроверке)
        bool noUnderlay = false; // без подкладки (Dock::setLabNoUnderlay) — для сравнения
        bool move = false, hide = false; // не свернуть, а окно само сдвигается на 300 px вправо или прячется (как закрытое)
        bool hook = false; // на потоке окна — крючок сворачивания (TahoeHook.dll, как у программ: MinimizeGate)
        bool rounded = false; // Windows скругляет окно на экране (DWMWCP_ROUND) — как Discord и Steam со своим заголовком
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
                                 {"armed-repaint", 0, true, false, false, false, false, 6},
                                 {"frameless", 0, true, false, false, false, false, 0, 0, 700, false, true},
                                 {"frameless-2", 0, true, false, false, false, false, 0, 0, 700, false, true},
                                 {"frameless-3", 0, true, false, false, false, false, 0, 0, 700, false, true},
                                 {"frameless-4", 0, true, false, false, false, false, 0, 0, 700, false, true},
                                 // Скруглённое на экране окно (с рамкой и со своим заголовком): не видна ли из-под его углов картинка,
                                 // пока она лежит под окном (corner leak) и пока «Джинн» не начался
                                 {"corner-framed-1", 0, true, false, false, false, false, 0, 0, 700, true, false, true, false, false, false, false, true},
                                 {"corner-framed-2", 0, true, false, false, false, false, 0, 0, 700, true, false, true, false, false, false, false, true},
                                 {"corner-frameless-1", 0, true, false, false, false, false, 0, 0, 700, true, true, true, false, false, false, false, true},
                                 {"corner-frameless-2", 0, true, false, false, false, false, 0, 0, 700, true, true, true, false, false, false, false, true},
                                 {"desk-1", 0, true, false, false, false, false, 0, 0, 700, true, true, true},
                                 {"desk-2", 0, true, false, false, false, false, 0, 0, 700, true, true, true},
                                 {"desk-3", 0, true, false, false, false, false, 0, 0, 700, true, true, true},
                                 {"desk-4", 0, true, false, false, false, false, 0, 0, 700, true, true, true},
                                 {"desk-5", 0, true, false, false, false, false, 0, 0, 700, true, true, true},
                                 {"desk-6", 0, true, false, false, false, false, 0, 0, 700, true, true, true},
                                 {"desk-7", 0, true, false, false, false, false, 0, 0, 700, true, true, true},
                                 {"desk-8", 0, true, false, false, false, false, 0, 0, 700, true, true, true},
                                 {"desk-9", 0, true, false, false, false, false, 0, 0, 700, true, true, true},
                                 {"desk-10", 0, true, false, false, false, false, 0, 0, 700, true, true, true},
                                 {"desk-raw-1", 0, true, false, false, false, false, 0, 0, 700, true, true, true, true},
                                 {"desk-raw-2", 0, true, false, false, false, false, 0, 0, 700, true, true, true, true},
                                 {"desk-raw-3", 0, true, false, false, false, false, 0, 0, 700, true, true, true, true},
                                 {"desk-raw-4", 0, true, false, false, false, false, 0, 0, 700, true, true, true, true},
                                 {"desk-move-1", 0, true, false, false, false, false, 0, 0, 700, true, true, true, false, true},
                                 {"desk-move-2", 0, true, false, false, false, false, 0, 0, 700, true, true, true, false, true},
                                 {"desk-move-3", 0, true, false, false, false, false, 0, 0, 700, true, true, true, false, true},
                                 {"desk-hide-1", 0, true, false, false, false, false, 0, 0, 700, true, true, true, false, false, true},
                                 {"desk-hide-2", 0, true, false, false, false, false, 0, 0, 700, true, true, true, false, false, true},
                                 {"desk-hide-3", 0, true, false, false, false, false, 0, 0, 700, true, true, true, false, false, true},
                                 // Программа сворачивает себя сама, без нажатия (как меню заголовка, Win+D): с крючком и без.
                                 // armed — активное окно (анимации Windows выключены заранее), bg — не «вооружённое» (включены)
                                 {"hook-armed-1", 0, true, false, false, false, false, 0, 0, 700, false, false, true, true, false, false, true},
                                 {"hook-armed-2", 0, true, false, false, false, false, 0, 0, 700, false, false, true, true, false, false, true},
                                 {"hook-armed-3", 0, true, false, false, false, false, 0, 0, 700, false, false, true, true, false, false, true},
                                 {"hook-armed-4", 0, true, false, false, false, false, 0, 0, 700, false, false, true, true, false, false, true},
                                 {"hook-armed-5", 0, true, false, false, false, false, 0, 0, 700, false, false, true, true, false, false, true},
                                 {"hook-armed-6", 0, true, false, false, false, false, 0, 0, 700, false, false, true, true, false, false, true},
                                 {"hook-bg-1", 0, false, false, false, false, false, 0, 0, 700, false, false, true, true, false, false, true},
                                 {"hook-bg-2", 0, false, false, false, false, false, 0, 0, 700, false, false, true, true, false, false, true},
                                 {"hook-bg-3", 0, false, false, false, false, false, 0, 0, 700, false, false, true, true, false, false, true},
                                 {"nohook-armed-1", 0, true, false, false, false, false, 0, 0, 700, false, false, true, true},
                                 {"nohook-armed-2", 0, true, false, false, false, false, 0, 0, 700, false, false, true, true},
                                 {"nohook-armed-3", 0, true, false, false, false, false, 0, 0, 700, false, false, true, true},
                                 {"nohook-armed-4", 0, true, false, false, false, false, 0, 0, 700, false, false, true, true},
                                 {"nohook-armed-5", 0, true, false, false, false, false, 0, 0, 700, false, false, true, true},
                                 {"nohook-armed-6", 0, true, false, false, false, false, 0, 0, 700, false, false, true, true},
                                 {"nohook-bg-1", 0, false, false, false, false, false, 0, 0, 700, false, false, true, true},
                                 {"nohook-bg-2", 0, false, false, false, false, false, 0, 0, 700, false, false, true, true}};
    // TAHOE_LAB_ONLY=desk — только способы, чьё название так начинается (для повторов одного случая)
    char only[64] = "";
    GetEnvironmentVariableA("TAHOE_LAB_ONLY", only, sizeof(only));
    // Углы кадра захвата окна (с рамкой и без): прозрачны ли там пиксели, где Windows скругляет окно
    if (!only[0] || strncmp("corners", only, strlen(only)) == 0)
        for (int frameless = 0; frameless < 2; ++frameless) {
            S.push_back({300, [=]() mutable {
                if (frameless) SetPropW(app->window, L"frameless", (HANDLE)1);
                else RemovePropW(app->window, L"frameless");
                SetWindowPos(app->window, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
                activateWindowNow(app->window);
                captures_.want(app->window, 0);
                RedrawWindow(app->window, nullptr, nullptr, RDW_INVALIDATE | RDW_UPDATENOW | RDW_FRAME);
            }});
            S.push_back({700, [=]() mutable {
                RECT wr{}, vis{};
                GetWindowRect(app->window, &wr);
                DwmGetWindowAttribute(app->window, DWMWA_EXTENDED_FRAME_BOUNDS, &vis, sizeof(vis));
                ComPtr<ID3D11Texture2D> t;
                RECT crop{};
                char buf[160];
                if (!captures_.copyFrame(app->window, wr, vis, vis, t, crop)) {
                    testLog_ += "corners: no frame\n";
                    return;
                }
                D3D11_TEXTURE2D_DESC d{};
                t->GetDesc(&d);
                const UINT n = 12;
                for (int corner = 0; corner < 2; ++corner) { // верхний левый, нижний правый
                    D3D11_TEXTURE2D_DESC sd = d;
                    sd.Width = sd.Height = n;
                    sd.MipLevels = sd.ArraySize = 1;
                    sd.Usage = D3D11_USAGE_STAGING;
                    sd.BindFlags = 0;
                    sd.MiscFlags = 0;
                    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                    ComPtr<ID3D11Texture2D> st;
                    if (FAILED(dev_.d3d->CreateTexture2D(&sd, nullptr, &st))) return;
                    const UINT x = corner ? (UINT)crop.right - n : (UINT)crop.left, y = corner ? (UINT)crop.bottom - n : (UINT)crop.top;
                    const D3D11_BOX box{x, y, 0, x + n, y + n, 1};
                    dev_.ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, t.Get(), 0, &box);
                    D3D11_MAPPED_SUBRESOURCE m{};
                    if (FAILED(dev_.ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return;
                    std::string row;
                    for (UINT i = 0; i < n; ++i) {
                        const UINT k = corner ? n - 1 - i : i; // по диагонали от самого угла внутрь
                        const uint8_t* p = static_cast<const uint8_t*>(m.pData) + (size_t)k * m.RowPitch + (size_t)k * 4;
                        snprintf(buf, sizeof(buf), " %u:%02X%02X%02X/a%u", i, p[2], p[1], p[0], p[3]);
                        row += buf;
                    }
                    dev_.ctx->Unmap(st.Get(), 0);
                    snprintf(buf, sizeof(buf), "corners frameless %d, %s (frame %ux%u, crop %ld,%ld-%ld,%ld, window %ld,%ld-%ld,%ld vis %ld,%ld-%ld,%ld):", frameless,
                             corner ? "bottom right" : "top left", d.Width, d.Height, crop.left, crop.top, crop.right, crop.bottom, wr.left, wr.top, wr.right,
                             wr.bottom, vis.left, vis.top, vis.right, vis.bottom);
                    testLog_ += buf + row + "\n";
                }
            }});
        }
    // [M] Чужие программы — Проводник и браузер (отдельный экземпляр Zen с пустым профилем в папке лаборатории, данных
    // пользователя не касается): сворачивание их кнопкой «Свернуть» (WM_NCHITTEST → HTMINBUTTON, как от хука мыши, потом
    // SC_MINIMIZE, как от самой кнопки) и разворачивание из Dock — по кадрам: насколько кадр отличается от окна до
    // сворачивания, от того, что под ним, и от окна в конце. Только по TAHOE_LAB_ONLY=ext… (открывает окна программ)
    struct Ext {
        const char* name;
        const wchar_t* cls;
        std::wstring exe, args;
    };
    const std::vector<Ext> exts = {{"ext-explorer", L"CabinetWClass", L"explorer.exe", L"C:\\Windows"},
                                   {"ext-user-zen", L"MozillaWindowClass", L"", L""}, // exe пустой — окно уже открытое: не двигать, не закрывать
                                   // Диспетчер задач — программа администратора: место и размер ему не задать, закрыть нельзя
                                   {"ext-taskmgr", L"TaskManagerWindow", L"taskmgr.exe", L""},
                                   {"ext-zen", L"MozillaWindowClass", L"C:\\Program Files\\Zen Browser\\zen.exe",
                                    L"-no-remote -profile \"" + dir + L"zen-profile\" about:blank"}};
    // Средняя разница двух кадров (0…255 на канал, каждая вторая точка)
    auto frameDiff = [](const ScreenProbe::Frame& a, const ScreenProbe::Frame& b) {
        if (a.w != b.w || a.h != b.h || a.bgra.empty()) return -1.0;
        uint64_t sum = 0, n = 0;
        for (int y = 0; y < a.h; y += 2)
            for (int x = 0; x < a.w; x += 2) {
                const size_t i = ((size_t)y * a.w + x) * 4;
                sum += (uint64_t)(std::abs(a.bgra[i] - b.bgra[i]) + std::abs(a.bgra[i + 1] - b.bgra[i + 1]) + std::abs(a.bgra[i + 2] - b.bgra[i + 2]));
                n += 3;
            }
        return n ? (double)sum / (double)n : -1.0;
    };
    auto writeSheet = [this, dir](const std::vector<ScreenProbe::Frame>& frames, double fromMs, const std::wstring& name) {
        std::vector<const ScreenProbe::Frame*> pick;
        for (const auto& f : frames)
            if (f.ms >= fromMs && pick.size() < 36) pick.push_back(&f);
        if (pick.empty()) return;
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
        writePngFile(dev_, sheet, (UINT)(fw * cols), (UINT)(fh * rows), dir + name + L"-frames.png");
    };
    if (strncmp(only, "ext", 3) == 0)
        for (const Ext& e : exts) {
            if (strncmp(e.name, only, strlen(only)) != 0) continue;
            auto target = std::make_shared<HWND>(nullptr);
            auto before = std::make_shared<std::vector<HWND>>();
            auto place = std::make_shared<RECT>();
            auto press = std::make_shared<LPARAM>(0);
            auto findAll = [cls = std::wstring(e.cls)] {
                std::pair<std::wstring, std::vector<HWND>> s{cls, {}};
                EnumWindows(
                    [](HWND h, LPARAM l) {
                        auto& st = *reinterpret_cast<std::pair<std::wstring, std::vector<HWND>>*>(l);
                        wchar_t c[64] = L"";
                        GetClassNameW(h, c, 64);
                        if (st.first == c && IsWindowVisible(h)) st.second.push_back(h);
                        return TRUE;
                    },
                    reinterpret_cast<LPARAM>(&s));
                return s.second;
            };
            S.push_back({300, [=]() mutable {
                ShowWindowAsync(app->stage, SW_HIDE);
                ShowWindowAsync(app->window, SW_MINIMIZE);
                *before = findAll();
                if (!e.exe.empty()) ShellExecuteW(nullptr, L"open", e.exe.c_str(), e.args.c_str(), nullptr, SW_SHOWNORMAL);
            }});
            S.push_back({6900, [=]() mutable { clickForForeground(); }});
            S.push_back({100, [=]() mutable {
                if (g_clicker) ShowWindow(g_clicker, SW_HIDE);
                for (HWND h : findAll())
                    if (std::find(before->begin(), before->end(), h) == before->end() && !IsIconic(h)) *target = h;
                // Новое окно не появилось (Проводник открыл папку в уже открытом процессе по-своему) — уже открытое такое же
                if (!*target)
                    for (HWND h : findAll())
                        if (!IsIconic(h)) *target = h;
                char buf[160];
                snprintf(buf, sizeof(buf), "== %s ==\nwindow %p\n", e.name, (void*)*target);
                testLog_ += buf;
                if (!*target) return;
                if (!e.exe.empty()) {
                    if (IsZoomed(*target)) ShowWindow(*target, SW_RESTORE);
                    SetWindowPos(*target, nullptr, cx - 500, cy - 330, 1000, 660, SWP_NOZORDER | SWP_NOACTIVATE);
                }
                activateWindowNow(*target);
            }});
            for (int round = 0; round < 3; ++round) {
                S.push_back({1400, [=]() mutable { clickForForeground(); }});
                S.push_back({100, [=]() mutable {
                    if (g_clicker) ShowWindow(g_clicker, SW_HIDE);
                    if (!*target) return;
                    activateWindowNow(*target);
                    captures_.want(*target, 0);
                    dock_.armMinimize(*target);
                }});
                // Кнопка «Свернуть» окна: где WM_NCHITTEST отвечает HTMINBUTTON (правый верхний угол, справа налево)
                S.push_back({900, [=]() mutable {
                    if (!*target) return;
                    RECT wr{}, vis{};
                    GetWindowRect(*target, &wr);
                    DwmGetWindowAttribute(*target, DWMWA_EXTENDED_FRAME_BOUNDS, &vis, sizeof(vis));
                    *place = vis;
                    std::string hits;
                    POINT found{};
                    for (int y = vis.top + 6; y < vis.top + 60 && !found.x; y += 6)
                        for (int x = vis.right - 8; x > vis.right - 260 && !found.x; x -= 6) {
                            DWORD_PTR hit = 0;
                            SendMessageTimeoutW(*target, WM_NCHITTEST, 0, MAKELPARAM((SHORT)x, (SHORT)y), SMTO_ABORTIFHUNG, 50, &hit);
                            if (hit == HTMINBUTTON) found = POINT{x, y};
                        }
                    if (!found.x) found = POINT{vis.right - 140, vis.top + 16};
                    DWORD_PTR hit = 0;
                    SendMessageTimeoutW(*target, WM_NCHITTEST, 0, MAKELPARAM((SHORT)found.x, (SHORT)found.y), SMTO_ABORTIFHUNG, 50, &hit);
                    char buf[200];
                    int backdrop = -1;
                    DwmGetWindowAttribute(*target, DWMWA_SYSTEMBACKDROP_TYPE, &backdrop, sizeof(backdrop));
                    snprintf(buf, sizeof(buf), "minimize button at %ld,%ld (hit %d), window %ld,%ld-%ld,%ld, layered %d, backdrop %d\n", found.x, found.y, (int)hit,
                             vis.left, vis.top, vis.right, vis.bottom, (GetWindowLongPtrW(*target, GWL_EXSTYLE) & WS_EX_LAYERED) ? 1 : 0, backdrop);
                    testLog_ += buf;
                    *press = MAKELPARAM((SHORT)found.x, (SHORT)found.y);
                    g_probe.start(dockMonitor_.handle, vis, 3);
                }});
                S.push_back({150, [=]() mutable {
                    if (*target) minimizeSoon(0, *press);
                }});
                S.push_back({90, [=]() mutable {
                    if (!*target) return;
                    minimizeSoon(2, *press);
                    LARGE_INTEGER q{};
                    QueryPerformanceCounter(&q);
                    g_minimizedQpc = q.QuadPart;
                    g_minimizedAt = g_probe.nowMs();
                    PostMessageW(*target, WM_SYSCOMMAND, SC_MINIMIZE, 0);
                }});
                S.push_back({900, [=]() mutable {
                    if (!*target) return;
                    g_probe.stop();
                    const auto frames = g_probe.frames();
                    const double t0 = g_minimizedAt.load();
                    const ScreenProbe::Frame* win = nullptr;
                    for (const auto& f : frames)
                        if (f.ms - t0 < -2) win = &f;
                    if (!win || frames.empty()) return;
                    const ScreenProbe::Frame& bg = frames.back();
                    const auto info = dock_.testInfo();
                    char buf[200];
                    snprintf(buf, sizeof(buf), "-- minimize %d: frames %zu; prepared %d, stand-in %d, underlay %d (diff to window before / to what is under it)\n",
                             round + 1, frames.size(), (int)info.geniePrepared, (int)info.genieStandIn, (int)info.genieUnderlay);
                    std::string log = buf;
                    for (const auto& f : frames) {
                        const double t = f.ms - t0;
                        if (t < -10 || t > 120) continue;
                        snprintf(buf, sizeof(buf), "%+7.1f ms  window %5.1f  under %5.1f\n", t, frameDiff(f, *win), frameDiff(f, bg));
                        log += buf;
                    }
                    testLog_ += log;
                    writeSheet(frames, t0 - 10, widen(e.name) + L"-min-" + std::to_wstring(round + 1));
                    g_probe.start(dockMonitor_.handle, *place, 3);
                }});
                // Обратно из Dock: обратный «Джинн», окно — в его конце под картинкой. Щелчок — как по миниатюре в Dock
                S.push_back({250, [=]() mutable { clickForForeground(); }});
                S.push_back({50, [=]() mutable {
                    if (g_clicker) ShowWindow(g_clicker, SW_HIDE);
                    if (*target) activateWindow(*target);
                }});
                S.push_back({1800, [=]() mutable {
                    if (!*target) return;
                    g_probe.stop();
                    const auto frames = g_probe.frames();
                    if (frames.empty()) return;
                    const double hidden = g_probe.msAtQpc(dock_.genieReverseHiddenAt()), reveal = g_probe.msAtQpc(dock_.genieReverseRevealAt());
                    const ScreenProbe::Frame& fin = frames.back();
                    char buf[200];
                    snprintf(buf, sizeof(buf), "-- restore %d: frames %zu; window restored under the picture at %+.1f ms, picture gone at 0 (diff to the window at the end / to the previous frame)\n",
                             round + 1, frames.size(), reveal - hidden);
                    std::string log = buf;
                    const ScreenProbe::Frame* prev = nullptr;
                    for (const auto& f : frames) {
                        const double t = f.ms - hidden;
                        if (t >= reveal - hidden - 20 && t <= 600) {
                            snprintf(buf, sizeof(buf), "%+7.1f ms  end %5.1f  prev %5.1f\n", t, frameDiff(f, fin), prev ? frameDiff(f, *prev) : -1.0);
                            log += buf;
                        }
                        prev = &f;
                    }
                    RECT vis{};
                    DwmGetWindowAttribute(*target, DWMWA_EXTENDED_FRAME_BOUNDS, &vis, sizeof(vis));
                    const POINT mid{(vis.left + vis.right) / 2, (vis.top + vis.bottom) / 2};
                    HWND top = WindowFromPoint(mid);
                    snprintf(buf, sizeof(buf), "after: minimized %d, active %d, on top at its middle %d\n", (int)IsIconic(*target),
                             (int)(GetForegroundWindow() == *target), (int)(top && GetAncestor(top, GA_ROOT) == *target));
                    log += buf;
                    testLog_ += log;
                    writeSheet(frames, hidden - 40, widen(e.name) + L"-restore-" + std::to_wstring(round + 1));
                }});
            }
            S.push_back({600, [=]() mutable {
                if (*target && !e.exe.empty()) PostMessageW(*target, WM_CLOSE, 0, 0);
                ShowWindowAsync(app->window, SW_RESTORE);
            }});
        }
    for (const Mode& mode : modes) {
        if (only[0] && strncmp(mode.name, only, strlen(only)) != 0) continue;
        // Окно — снова на месте и активное, анимации Windows у него — как в этом способе
        S.push_back({300, [=]() mutable {
            dock_.setLabNoArm(!mode.arm);
            dock_.setLabMinRect(mode.minRect);
            dock_.setLabNoUnderlay(mode.noUnderlay);
            if (mode.hook) gate_.hookThread(GetWindowThreadProcessId(app->window, nullptr));
            else gate_.unhookThread(GetWindowThreadProcessId(app->window, nullptr));
            if (*displaced) PostMessageW(app->window, WM_LAB_PLACE, 0, 0);
            *displaced = false;
            // Своя кнопка — каждый раз как впервые (иначе со второго раза нажатие готовит «Джинна» заранее)
            if (mode.desktop) {
                minimizeButtons_.clear();
                minimizeButtonMisses_.clear();
            }
            if (mode.frameless != (GetPropW(app->window, L"frameless") != nullptr)) {
                if (mode.frameless) SetPropW(app->window, L"frameless", (HANDLE)1);
                else RemovePropW(app->window, L"frameless");
                SetWindowPos(app->window, nullptr, 0, 0, 0, 0, SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
            }
            if (mode.desktop == (IsWindowVisible(app->stage) != FALSE)) ShowWindowAsync(app->stage, mode.desktop ? SW_HIDE : SW_SHOWNOACTIVATE);
            const DWM_WINDOW_CORNER_PREFERENCE corner = mode.rounded ? DWMWCP_ROUND : DWMWCP_DEFAULT;
            DwmSetWindowAttribute(app->window, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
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
        S.push_back({700, [=]() mutable {
            g_probe.start(dockMonitor_.handle, stage, 3);
            if (mode.press) {
                DwmGetWindowAttribute(app->window, DWMWA_EXTENDED_FRAME_BOUNDS, cornerVis.get(), sizeof(RECT));
                g_cornerProbe.start(dockMonitor_.handle, RECT{cornerVis->right - 24, cornerVis->top - 4, cornerVis->right + 4, cornerVis->top + 24}, 1);
            }
        }});
        // Своя кнопка программы: нажатие у правого верхнего угла окна — как от хука мыши (WM_APP_MINIMIZE_SOON)
        const LPARAM pressAt = MAKELPARAM((SHORT)(win.right - 60), (SHORT)(win.top + 60));
        if (mode.press) S.push_back({120, [=]() mutable {
            *pressMs = g_cornerProbe.nowMs();
            minimizeSoon(0, pressAt);
        }});
        S.push_back({mode.press ? 80 : 120, [=]() mutable {
            if (mode.press) minimizeSoon(2, pressAt);
            tracker_.labWatch = app->window;
            tracker_.labIconicMoveQpc = tracker_.labForegroundQpc = 0;
            g_eventWindow = app->window;
            g_evIconicMove = g_evForeground = g_evMinimizeStart = g_evStateChange = 0;
            if (mode.prepare) prepareMinimize(app->window, 600);
            if (mode.suspend) dock_.suspendArm(app->window, (DWORD)mode.suspendMs);
            const UINT action = mode.move ? WM_LAB_MOVE : mode.hide ? WM_LAB_HIDE : mode.maximize ? WM_LAB_MAXIMIZE : WM_LAB_MINIMIZE;
            *underlaid = dock_.testInfo().genieUnderlay;
            PostMessageW(app->window, action, mode.move ? 300 : 0, 0);
            *displaced = mode.move || mode.hide;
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
            int blinks = 0, mixed = 0, firstGone = -1, gaps = 0, lost = 0, behind = 0;
            double lastBehind = -1;
            const POINT left = mode.move ? pts[1] : pts[0]; // откуда окно ушло само (сдвинулось — низ слева, спряталось — середина)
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
                if (t >= 0 && t <= 60 && row[0] != 'W') ++lost; // середина — не окно (без сцены фон любой)
                if (firstGone < 0 && t >= 0 && row[0] != 'W') firstGone = (int)t;
                if ((mode.move || mode.hide) && t >= 0 && classify(g_probe.colorAt(f, left)) == 'W') {
                    ++behind;
                    lastBehind = t;
                }
            }
            // Угол до сворачивания: точки за скруглением правого верхнего угла (радиус 8) — как в первом кадре, до нажатия
            int cornerLeak = -1, cornerFrames = 0;
            if (mode.press) {
                g_cornerProbe.stop();
                const auto cf = g_cornerProbe.frames();
                const double cm = g_cornerProbe.msAtQpc(g_minimizedQpc.load());
                const RECT& v = *cornerVis;
                const POINT outside[] = {{v.right - 1, v.top + 1}, {v.right - 2, v.top + 1}, {v.right - 2, v.top + 2}, {v.right - 3, v.top}};
                if (!cf.empty()) {
                    cornerLeak = 0;
                    for (const auto& f : cf) {
                        if (f.ms < *pressMs + 30 || f.ms > cm - 2) continue; // подкладка лежит: после нажатия, до сворачивания
                        ++cornerFrames;
                        for (POINT pt : outside) {
                            const uint32_t a = g_cornerProbe.colorAt(cf.front(), pt), b = g_cornerProbe.colorAt(f, pt);
                            for (int sh = 0; sh < 24; sh += 8)
                                cornerLeak = std::max(cornerLeak, std::abs((int)((a >> sh) & 255) - (int)((b >> sh) & 255)));
                        }
                    }
                }
                snprintf(buf, sizeof(buf), "corner: %d frames while the picture lies under the window, largest change outside the rounded corner %d/255\n",
                         cornerFrames, cornerLeak);
                log += buf;
            }
            if (mode.move || mode.hide)
                snprintf(buf, sizeof(buf), "SUMMARY %s: window or its picture still where the window left in %d frames (last at %+.1f ms), underlay %d\n\n",
                         mode.name, behind, lastBehind, (int)*underlaid);
            else
                snprintf(buf, sizeof(buf),
                         "SUMMARY %s: empty frames %d, blink frames %d, mixed corner frames %d (ghost), center lost %d, center left the window at %d ms, underlay %d, "
                         "corner leak %d\n\n",
                         mode.name, gaps, blinks, mixed, lost, firstGone, (int)*underlaid, cornerLeak);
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
        dock_.setLabNoUnderlay(false);
        PostMessageW(app->window, WM_LAB_QUIT, 0, 0);
        if (app->thread.joinable()) app->thread.join();
        writeFileUtf8(dir + L"lab.log", testLog_);
        PostMessageW(wnd_, WM_CLOSE, 0, 0);
    }});
    testIndex_ = 0;
    SetTimer(wnd_, kTimerSelfTest, testSteps_.front().delayMs, nullptr);
}

} // namespace tahoe
