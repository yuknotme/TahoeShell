#include "app/App.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "platform/Monitors.h"

namespace tahoe {

namespace {
constexpr wchar_t kAppClass[] = L"TahoeShell.App";
constexpr UINT_PTR kTimerReload = 1;
constexpr UINT_PTR kTimerSnapshot = 2;
constexpr int kHotkeyQuit = 1;
App* g_app = nullptr;
Taskbar* g_taskbar = nullptr;

// Explorer иногда сам показывает панель задач (например, по клавише Win) — прячем обратно.
void CALLBACK explorerShowProc(HWINEVENTHOOK, DWORD, HWND hwnd, LONG idObject, LONG, DWORD, DWORD) {
    if (idObject == OBJID_WINDOW && g_taskbar && g_taskbar->isTaskbarWindow(hwnd)) g_taskbar->enforceHidden();
}

double seconds(LARGE_INTEGER a, LARGE_INTEGER b, LARGE_INTEGER freq) {
    return double(b.QuadPart - a.QuadPart) / double(freq.QuadPart);
}
} // namespace

LRESULT CALLBACK App::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_app && g_app->wnd_ == hwnd) return g_app->onMessage(msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool App::init() {
    QueryPerformanceFrequency(&freq_);
    QueryPerformanceCounter(&lastTick_);

    if (!cfg_.load(opts_.configDir)) TLOG("app: config incomplete, using defaults where missing");

    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.lpszClassName = kAppClass;
    RegisterClassExW(&wc);
    g_app = this;
    // Скрытое окно верхнего уровня (не message-only): ему приходят широковещательные сообщения
    // вроде TaskbarCreated и WM_SETTINGCHANGE.
    wnd_ = CreateWindowExW(WS_EX_TOOLWINDOW, kAppClass, L"TahoeShell", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    if (!wnd_) return false;
    taskbarCreatedMsg_ = RegisterWindowMessageW(L"TaskbarCreated");

    if (!dev_.create()) {
        MessageBoxW(nullptr, L"Не удалось инициализировать Direct3D 11.", L"TahoeShell", MB_ICONERROR);
        return false;
    }
    if (!glass_.init(dev_, opts_.shaderDir)) TLOG("app: glass shader failed");
    shaderTime_ = fileWriteTime(glass_.shaderPath());

    icons_.start(wnd_, appDataDir() + L"\\icons");
    tracker_.excludeWindow(wnd_);
    tracker_.start(wnd_); // обработчики подключаем после создания Dock

    taskbar_.hide();
    g_taskbar = &taskbar_;
    DWORD explorerPid = 0;
    if (HWND tray = FindWindowW(L"Shell_TrayWnd", nullptr)) GetWindowThreadProcessId(tray, &explorerPid);
    if (explorerPid)
        explorerShowHook_ = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr, explorerShowProc, explorerPid, 0,
                                            WINEVENT_OUTOFCONTEXT);

    clock_.start();

    Dock::Env env;
    env.dev = &dev_;
    env.cfg = &cfg_;
    env.glass = &glass_;
    env.icons = &icons_;
    env.tracker = &tracker_;
    env.appWindow = wnd_;
    env.requestFrame = [this] { requestFrame(); };
    dockMonitor_ = primaryMonitor();
    dock_.create(env, dockMonitor_);
    tracker_.onChanged = [this] { dock_.onWindowsChanged(); };
    tracker_.onFlash = [this](HWND h) { dock_.onFlash(h); };
    tracker_.onForeground = [this](HWND h) { dock_.onForeground(h); };

    tray_.create(wnd_);
    RegisterHotKey(wnd_, kHotkeyQuit, MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_NOREPEAT, 'Q');
    watchFiles();
    if (!opts_.snapshotPath.empty()) SetTimer(wnd_, kTimerSnapshot, 3000, nullptr);
    TLOG("app: started on %s, %d Hz, scale %.2f", narrow(dockMonitor_.device).c_str(), dockMonitor_.refreshHz, dockMonitor_.scale);
    return true;
}

void App::watchFiles() {
    if (configWatch_ != INVALID_HANDLE_VALUE) FindCloseChangeNotification(configWatch_);
    if (shaderWatch_ != INVALID_HANDLE_VALUE) FindCloseChangeNotification(shaderWatch_);
    configWatch_ = FindFirstChangeNotificationW(opts_.configDir.c_str(), FALSE, FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME);
    shaderWatch_ = INVALID_HANDLE_VALUE;
    if (!opts_.shaderDir.empty())
        shaderWatch_ = FindFirstChangeNotificationW(opts_.shaderDir.c_str(), FALSE, FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME);
}

void App::shutdown() {
    UnregisterHotKey(wnd_, kHotkeyQuit);
    if (explorerShowHook_) UnhookWinEvent(explorerShowHook_);
    explorerShowHook_ = nullptr;
    g_taskbar = nullptr;
    dock_.destroy();
    taskbar_.restore();
    tray_.destroy();
    tracker_.stop();
    clock_.stop();
    icons_.stop();
    if (configWatch_ != INVALID_HANDLE_VALUE) FindCloseChangeNotification(configWatch_);
    if (shaderWatch_ != INVALID_HANDLE_VALUE) FindCloseChangeNotification(shaderWatch_);
    configWatch_ = shaderWatch_ = INVALID_HANDLE_VALUE;
    if (wnd_) DestroyWindow(wnd_);
    wnd_ = nullptr;
    TLOG("app: shutdown complete");
}

void App::requestFrame() {
    if (!clock_.running()) QueryPerformanceCounter(&lastTick_); // после простоя dt считаем с этого момента
    clock_.setRunning(true);
}

void App::frame() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    double dt = std::clamp(seconds(lastTick_, now, freq_), 0.0, 0.05);
    lastTick_ = now;

    bool anim = dock_.tick(dt);
    dock_.render(cfg_.theme().fpsOverlay ? fpsText_ : std::wstring{});

    LARGE_INTEGER end;
    QueryPerformanceCounter(&end);
    if (cfg_.theme().fpsOverlay) {
        double work = seconds(now, end, freq_);
        ++frameCount_;
        statTime_ += dt;
        statWork_ += work;
        statWorkMax_ = std::max(statWorkMax_, work);
        if (statTime_ >= 0.5) {
            wchar_t buf[96];
            swprintf_s(buf, L"%.0f fps · CPU %.2f ms (max %.2f)", frameCount_ / statTime_, statWork_ / frameCount_ * 1000.0,
                       statWorkMax_ * 1000.0);
            fpsText_ = buf;
            frameCount_ = 0;
            statTime_ = statWork_ = statWorkMax_ = 0;
        }
    }
    // FPS-оверлей держит часы запущенными — иначе в простое кадров нет вовсе
    if (!anim && !dock_.needsRender() && !cfg_.theme().fpsOverlay) clock_.setRunning(false);
    if (cfg_.theme().fpsOverlay) dock_.invalidate(); // замер: рисуем каждый кадр композитора
}

void App::reloadConfig() {
    cfg_.load(opts_.configDir);
    FILETIME t = fileWriteTime(glass_.shaderPath());
    if (CompareFileTime(&t, &shaderTime_) != 0) {
        shaderTime_ = t;
        glass_.reloadShader();
    }
    dock_.applyConfig();
}

void App::checkMonitors() {
    MonitorInfo m = primaryMonitor();
    if (EqualRect(&m.rect, &dockMonitor_.rect) && m.dpi == dockMonitor_.dpi && m.handle == dockMonitor_.handle) return;
    TLOG("app: monitor changed");
    dockMonitor_ = m;
    dock_.setMonitor(m);
}

void App::onTrayCommand(UINT cmd) {
    switch (cmd) {
    case Tray::kReload: reloadConfig(); break;
    case Tray::kFps:
        cfg_.setFpsOverlay(!cfg_.theme().fpsOverlay);
        requestFrame();
        dock_.applyConfig();
        break;
    case Tray::kOpenConfig: ShellExecuteW(nullptr, L"open", opts_.configDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
    case Tray::kQuit: PostMessageW(wnd_, WM_CLOSE, 0, 0); break;
    case Tray::kSnapshot: {
        std::wstring dir = appDataDir() + L"\\snapshots";
        CreateDirectoryW(dir.c_str(), nullptr);
        SYSTEMTIME st;
        GetLocalTime(&st);
        wchar_t name[64];
        swprintf_s(name, L"\\dock-%04d%02d%02d-%02d%02d%02d.png", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        dock_.requestSnapshot(dir + name, [dir] { ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL); });
        break;
    }
    default:
        if (cmd >= Tray::kGlassOff && cmd <= Tray::kGlassOff + 4) {
            cfg_.setGlassDebug((GlassDebug)(cmd - Tray::kGlassOff));
            dock_.applyConfig();
        }
    }
}

LRESULT App::onMessage(UINT msg, WPARAM wp, LPARAM lp) {
    if (tracker_.handleMessage(msg, wp, lp)) return 0;
    if (taskbarCreatedMsg_ && msg == taskbarCreatedMsg_) {
        // Explorer перезапустился: панель задач снова видна, иконка трея пропала
        taskbar_.enforceHidden();
        tray_.readd();
        return 0;
    }
    switch (msg) {
    case WM_APP_TRAY:
        if (LOWORD(lp) == WM_CONTEXTMENU || LOWORD(lp) == WM_RBUTTONUP || LOWORD(lp) == NIN_SELECT || LOWORD(lp) == WM_LBUTTONUP)
            onTrayCommand(tray_.showMenu(cfg_.theme().fpsOverlay, (int)cfg_.theme().glassDebug));
        return 0;
    case WM_APP_BACKDROP:
        dock_.onBackdropFrame();
        return 0;
    case WM_APP_ICON_READY:
        icons_.deliver([this](uint64_t id, IconImage img) { dock_.onIconReady(id, std::move(img)); });
        return 0;
    case WM_HOTKEY:
        if (wp == kHotkeyQuit) PostMessageW(wnd_, WM_CLOSE, 0, 0);
        return 0;
    case WM_TIMER:
        if (wp == kTimerReload) {
            KillTimer(wnd_, kTimerReload);
            reloadConfig();
        } else if (wp == kTimerSnapshot) {
            KillTimer(wnd_, kTimerSnapshot);
            if (opts_.hover >= 0) dock_.simulateHover(opts_.hover);
            dock_.requestSnapshot(opts_.snapshotPath, [this] {
                if (opts_.exitAfter) PostMessageW(wnd_, WM_CLOSE, 0, 0);
            });
        }
        return 0;
    case WM_SETTINGCHANGE:
        if (lp && wcscmp(reinterpret_cast<const wchar_t*>(lp), L"ImmersiveColorSet") == 0) {
            cfg_.refreshAppearance();
            dock_.applyConfig();
        }
        checkMonitors();
        return 0;
    case WM_DISPLAYCHANGE:
        checkMonitors();
        return 0;
    case WM_QUERYENDSESSION:
        return TRUE;
    case WM_ENDSESSION:
        if (wp) taskbar_.restore();
        return 0;
    case WM_CLOSE:
        quitting_ = true;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(wnd_, msg, wp, lp);
}

int App::run(const AppOptions& opts) {
    opts_ = opts;
    if (!init()) {
        shutdown();
        return 2;
    }
    for (;;) {
        HANDLE handles[3];
        DWORD n = 0;
        handles[n++] = clock_.tickEvent();
        DWORD cfgIndex = MAXDWORD, shaderIndex = MAXDWORD;
        if (configWatch_ != INVALID_HANDLE_VALUE) { cfgIndex = n; handles[n++] = configWatch_; }
        if (shaderWatch_ != INVALID_HANDLE_VALUE) { shaderIndex = n; handles[n++] = shaderWatch_; }
        DWORD r = MsgWaitForMultipleObjectsEx(n, handles, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (r == WAIT_OBJECT_0) {
            frame();
        } else if (r == WAIT_OBJECT_0 + cfgIndex || r == WAIT_OBJECT_0 + shaderIndex) {
            FindNextChangeNotification(handles[r - WAIT_OBJECT_0]);
            // Редакторы сохраняют файл в несколько шагов — ждём, пока запись закончится
            SetTimer(wnd_, kTimerReload, 150, nullptr);
        }
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                shutdown();
                return 0;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
    }
}

} // namespace tahoe
