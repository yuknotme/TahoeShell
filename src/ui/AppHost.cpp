// Процесс окна-приложения с несколькими окнами (ui/AppHost.h): общее устройство, стекло, меню, фон, кадр всех окон
#include "ui/AppHost.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "design/Design.h"
#include "platform/AppleIcons.h"
#include "platform/InputHooks.h"
#include "platform/WindowTracker.h"
#include "render/AppleIconDraw.h"

namespace tahoe {

namespace {

AppHost* g_host = nullptr; // одно приложение на процесс: обработчик WinEvent — статический

} // namespace

AppHost::~AppHost() { shutdown(); }

LRESULT CALLBACK AppHost::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_host && g_host->wnd_ == hwnd) return g_host->handle(msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void CALLBACK AppHost::winEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD) {
    if (!g_host || idObject != OBJID_WINDOW || idChild != CHILDID_SELF || !hwnd) return;
    if (event == EVENT_OBJECT_LOCATIONCHANGE && GetAncestor(hwnd, GA_ROOT) != hwnd) return;
    // Окна под нашими сдвинулись, появились или пропали — слои фона пересобираем (одним сообщением на пачку)
    if (!g_host->layersPending_) {
        g_host->layersPending_ = true;
        PostMessageW(g_host->wnd_, WM_APP_WINEVENT, 0, 0);
    }
}

bool AppHost::init(const Options& o) {
    opts_ = o;
    QueryPerformanceFrequency(&freq_);
    QueryPerformanceCounter(&lastTick_);
    if (!opts_.appearance.empty()) cfg_.forceAppearance(opts_.appearance == L"light" ? "light" : "dark");
    // Язык: --lang; у снимков и проверок без него — русский (их сверяют с записями русского Mac и русскими строками)
    if (!opts_.lang.empty()) lang::force(narrow(opts_.lang));
    else if (opts_.tool) lang::force("ru");
    if (opts_.uiScale > 0) cfg_.forceUiScale(opts_.uiScale);
    if (!opts_.backdrop.empty()) Backdrop::setWallpaperOverride(opts_.backdrop);
    if (!cfg_.load(opts_.configDir)) TLOG("%s: config incomplete", opts_.logTag);
    appleicons::load(opts_.configDir);
    applyAppleIconSettings(cfg_);
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.lpszClassName = opts_.appClass;
    RegisterClassExW(&wc);
    g_host = this;
    // Скрытое окно верхнего уровня (не message-only): ему приходят WM_SETTINGCHANGE и WM_DISPLAYCHANGE
    wnd_ = CreateWindowExW(WS_EX_TOOLWINDOW, opts_.appClass, opts_.title.c_str(), WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    if (!wnd_) return false;
    inited_ = true;
    if(!opts_.tool) InputHooks::get().start(wnd_); // меню: щелчок мимо, клавиши
    if (!dev_.create()) return false;
    dev_.lostNotify = wnd_;
    dev_.commitNotify = wnd_; // все окна — одним Commit в конце кадра (render/Surface)
    design().init(&dev_, &cfg_);
    design().setRendering(cfg_.theme().prefs.textGamma, cfg_.theme().prefs.textContrast);
    if (!glass_.init(dev_, opts_.shaderDir)) TLOG("%s: glass shader failed", opts_.logTag);
    clock_.start();
    menus_.init(MenuPanel::Env{&dev_, &cfg_, &glass_, [this] { requestFrame(); }});
    menus_.beforeOpen = [this] { updateLayers(); };
    menus_.afterClose = [this] { SetTimer(wnd_, kTimerLayers, (UINT)WindowCaptures::kGraceMs + 100, nullptr); };
    menus_.workArea = [](const MonitorInfo& m) {
        MONITORINFO mi{sizeof(mi)};
        RECT w = m.work;
        if (m.handle && GetMonitorInfoW(m.handle, &mi)) w = mi.rcWork;
        return w;
    };
    captures_.init(dev_, wnd_);
    captures_.conserve(true);
    captures_.onStarted = [this] {
        // Своих окон на экране нет (свёрнутому окну сменили монитор — его подложка попросила кадр) — захват не нужен:
        // остановится по сроку
        if (idle_) scheduleIdleCheck();
        else updateBackdrops();
    };
    // Фон стекла и слежение за чужими окнами — лениво, с первым окном (backdropFor, add → wake). Мониторы — сразу: новое
    // окно открывается на мониторе под курсором (monitorUnderCursor)
    monitors_ = enumerateMonitors();
    // Свои окна свернули и развернули — только свой процесс (событий мало): всё свёрнуто — захваты не нужны
    if(!opts_.tool) ownHook_ = SetWinEventHook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, nullptr, ownEventProc, GetCurrentProcessId(), 0,
                               WINEVENT_OUTOFCONTEXT);
    configWatch_ = FindFirstChangeNotificationW(opts_.configDir.c_str(), TRUE, FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME);
    return true;
}

void CALLBACK AppHost::ownEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD) {
    if (!g_host || idObject != OBJID_WINDOW || idChild != CHILDID_SELF || !g_host->owns(hwnd)) return;
    // Развернули — проснуться сообщением (вызов пришёл посреди чьего-то ожидания сообщений: не перестраивать здесь)
    if (event == EVENT_SYSTEM_MINIMIZEEND) PostMessageW(g_host->wnd_, WM_APP_WINEVENT, 1, 0);
    else if (event == EVENT_SYSTEM_MINIMIZESTART) g_host->scheduleIdleCheck();
}

void AppHost::startWatchingWindows() {
    if (!hooks_.empty()) return;
    // Слежение за окнами под нашими (стекло боковой панели видит их)
    auto hook = [&](DWORD from, DWORD to) {
        if (HWINEVENTHOOK h = SetWinEventHook(from, to, nullptr, winEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS))
            hooks_.push_back(h);
    };
    hook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND);
    hook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND);
    hook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE);
    hook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED);
    hook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE);
}

void AppHost::stopWatchingWindows() {
    // [M] EVENT_OBJECT_LOCATIONCHANGE приходит и на каждое движение курсора в любой программе: без своих окон на экране
    // поток просыпался бы на каждое движение мыши
    for (HWINEVENTHOOK h : hooks_) UnhookWinEvent(h);
    hooks_.clear();
}

void AppHost::wake() {
    KillTimer(wnd_, kTimerIdle);
    trimmed_ = false;
    if(opts_.tool) return;
    if (idle_) {
        idle_ = false;
        startWatchingWindows();
        if(backdrops_.empty()) for(auto* w:windows_) if(!IsIconic(w->hwnd())) w->displaysChanged();
        TLOG("%s: a window is on screen - watching the windows below the glass", opts_.logTag);
    }
    updateLayers();
}

void AppHost::scheduleIdleCheck() {
    // Срок захватов (kGraceMs) — свернувшемуся окну последний кадр под ним ещё нужен; проверка — после него
    if (inited_) SetTimer(wnd_, kTimerIdle, (UINT)WindowCaptures::kGraceMs + 100, nullptr);
}

void AppHost::checkIdle() {
    KillTimer(wnd_, kTimerIdle);
    // Окно на экране или вот-вот появится (создано, ждёт свою папку — ещё не показано) — не простой. Скрытое окно у
    // приложения не живёт: спрятанное (закрытие) сразу уходит из списка (remove)
    for (AppWindow* w : windows_)
        if (w->hwnd() && !IsIconic(w->hwnd())) return;
    if (!idle_) {
        idle_ = true;
        stopWatchingWindows();
        TLOG("%s: no windows on screen (%zu minimized) - stopping %zu window captures", opts_.logTag, windows_.size(), captures_.count());
    }
    captures_.prune({}); // через service и фоновый closer (правила STA — CLAUDE.md)
    if(!backdrops_.empty()) {
        for(auto* w:windows_) w->forgetBackdrops();
        releaseBackdrops();
    }
    if (captures_.count() > 0) {
        // Срок ещё не вышел (окно перестало быть нужным только что) — остановятся при следующей проверке
        scheduleIdleCheck();
        return;
    }
    if (!trimmed_) {
        trimMemory();
        trimmed_ = true;
        TLOG("%s: idle - captures %zu, backdrops %zu, window events %zu, device memory trimmed", opts_.logTag, captures_.count(),
             backdrops_.size(), hooks_.size());
    }
}

void AppHost::updateBackdrops() {
    // [M] Своих окон на экране нет — фон стекла не пересобирается: сборка подложки (Backdrop::update) снова просит захваты
    // окон под стеклом (WindowCaptures::want) — у свёрнутого окна его область осталась, и захваты не доживали до срока:
    // свёрнутый Finder держал 6 захватов и рисовал ~6 кадров в секунду бесконечно (проверка P4b). Развернули — wake()
    if (idle_) return;
    for (auto& b : backdrops_) b->update();
}

void AppHost::releaseBackdrops() {
    // Подложки забывают все, кто их держит (меню; окон нет) — потом удаляются; новое окно создаст их заново (backdropFor)
    menus_.closeAll(false);
    menus_.forgetBackdrops();
    TLOG("%s: no windows - releasing %zu backdrops", opts_.logTag, backdrops_.size());
    backdrops_.clear();
}

void AppHost::trimMemory() {
    // Память устройства, которую держит драйвер (буферы окон, текстуры фона и захватов уже отпущены): D2D — свои кэши, D3D —
    // состояние (ссылки на последние цели рисования), потом Trim. Всё рисование заново ставит своё состояние перед кадром
    if (dev_.d2d) dev_.d2d->SetTarget(nullptr);
    if (dev_.d2dDevice) dev_.d2dDevice->ClearResources(0);
    if (dev_.ctx) {
        dev_.ctx->ClearState();
        dev_.ctx->Flush();
    }
    ComPtr<IDXGIDevice3> dxgi3;
    if (dev_.dxgi && SUCCEEDED(dev_.dxgi.As(&dxgi3))) dxgi3->Trim();
}

void AppHost::shutdown() {
    if (!inited_) return;
    inited_ = false;
    stopWatchingWindows();
    if (ownHook_) UnhookWinEvent(ownHook_);
    ownHook_ = nullptr;
    menus_.destroy();
    for (AppWindow* w : windows_) w->destroy();
    windows_.clear();
    if(!opts_.tool) InputHooks::get().stop();
    captures_.stopAll();
    backdrops_.clear();
    clock_.stop();
    if (configWatch_ != INVALID_HANDLE_VALUE) FindCloseChangeNotification(configWatch_);
    configWatch_ = INVALID_HANDLE_VALUE;
    if (wnd_) DestroyWindow(wnd_);
    wnd_ = nullptr;
    if (g_host == this) g_host = nullptr;
}

AppWindow::Env AppHost::env(AppWindow* w) {
    AppWindow::Env env;
    env.dev = &dev_;
    env.cfg = &cfg_;
    env.glass = &glass_;
    env.menus = &menus_;
    env.requestFrame = [this] { requestFrame(); };
    if(!opts_.tool) env.backdropFor = [this](HMONITOR m) { return backdropFor(m); };
    env.menuSoon = [this, w] {
        if(opts_.tool) return;
        captures_.want(w->hwnd(), 0);
        SetTimer(wnd_, kTimerLayers, (UINT)WindowCaptures::kGraceMs + 100, nullptr); // меню так и не открылось — остановить
    };
    return env;
}

void AppHost::add(AppWindow* w) {
    if (!w || std::find(windows_.begin(), windows_.end(), w) != windows_.end()) return;
    windows_.push_back(w);
    wake(); // слежение за окнами под стеклом и слои
    requestFrame();
}

void AppHost::remove(AppWindow* w) {
    menus_.closeAll(false);
    windows_.erase(std::remove(windows_.begin(), windows_.end(), w), windows_.end());
    updateLayers();
    scheduleIdleCheck(); // последнее окно на экране ушло — выключить лишнее (checkIdle)
}

bool AppHost::owns(HWND h) const { return windowFor(h) != nullptr; }

AppWindow* AppHost::windowFor(HWND h) const {
    for (AppWindow* w : windows_)
        if (w->hwnd() == h) return w;
    return nullptr;
}

std::vector<AppWindow*> AppHost::zOrder() const {
    std::vector<AppWindow*> out;
    for (HWND h = GetTopWindow(nullptr); h && out.size() < windows_.size(); h = GetWindow(h, GW_HWNDNEXT))
        if (AppWindow* w = windowFor(h)) out.push_back(w);
    return out;
}

MonitorInfo AppHost::monitorUnderCursor() const {
    if(opts_.tool) {
        MonitorInfo m;
        LONG x=GetSystemMetrics(SM_XVIRTUALSCREEN)-7200;
        m.work=m.rect={x,0,x+2450,1600};m.scale=1;return m;
    }
    POINT cur;
    GetCursorPos(&cur);
    HMONITOR hm = MonitorFromPoint(cur, MONITOR_DEFAULTTOPRIMARY);
    for (const MonitorInfo& m : monitors_)
        if (m.handle == hm) return m;
    return primaryMonitor();
}

void AppHost::requestFrame() {
    if (!clock_.running()) QueryPerformanceCounter(&lastTick_);
    clock_.setRunning(true);
}

void AppHost::createBackdrops() {
    backdrops_.clear();
    monitors_ = enumerateMonitors();
    for (size_t i = 0; i < monitors_.size(); ++i) {
        const MonitorInfo& m = monitors_[i];
        auto b = std::make_unique<Backdrop>();
        // Фон стекла — обои и окна под нашими окнами (сами окна видны на скриншотах, поэтому не живой захват экрана)
        if (Backdrop::wallpaperOverridden() ||
            !b->startComposite(dev_, m.handle, m.rect, &captures_, cfg_.theme().desktopMaxFps, wnd_, (WPARAM)i))
            b->startWallpaper(dev_, m.handle, m.rect);
        backdrops_.push_back(std::move(b));
    }
}

Backdrop* AppHost::backdropFor(HMONITOR monitor) {
    if (backdrops_.empty() && inited_) createBackdrops(); // лениво: первое окно (или первое после простоя без окон)
    for (size_t i = 0; i < monitors_.size() && i < backdrops_.size(); ++i)
        if (monitors_[i].handle == monitor) return backdrops_[i].get();
    return backdrops_.empty() ? nullptr : backdrops_.front().get();
}

void AppHost::updateLayers() {
    if (updatingLayers_ || !inited_) return;
    if (idle_) {
        captures_.prune({}); // своих окон на экране нет — под стеклом смотреть нечего
        return;
    }
    updatingLayers_ = true;
    // Окна экрана в z-порядке (верхнее первым) от самого верхнего своего окна и ниже. Свои окна — слои: их видят меню над
    // ними, а стекло каждого своего окна — только то, что ниже него (Backdrop::setRegionOwner). Чужие — как у настроек
    std::vector<BackdropLayer> layers;
    bool below = false;
    const DWORD self = GetCurrentProcessId();
    for (HWND h = GetTopWindow(nullptr); h; h = GetWindow(h, GW_HWNDNEXT)) {
        if (owns(h)) {
            below = true;
            BackdropLayer own{h};
            if (IsWindowVisible(h) && !IsIconic(h) && GetWindowRect(h, &own.rect)) {
                own.frame = own.rect;
                layers.push_back(own);
            }
            continue;
        }
        if (!below || !IsWindowVisible(h) || IsIconic(h) || WindowTracker::isInvisible(h)) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid == self || !WindowTracker::isTaskbarWindow(h)) continue;
        // Спрятанное окно (DWMWA_CLOAKED) на экране не видно — в фон не брать (PrefsApp::updateLayers)
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) continue;
        BackdropLayer l{h};
        if (!GetWindowRect(h, &l.rect)) continue;
        l.frame = l.rect;
        DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &l.frame, sizeof(l.frame));
        Backdrop::describeShadow(l, cfg_, h == GetForegroundWindow());
        layers.push_back(l);
    }
    std::vector<HWND> keep;
    for (auto& b : backdrops_) {
        if (!b->compositeMode()) continue;
        b->setLayers(layers);
        for (HWND h : b->neededWindows()) keep.push_back(h);
    }
    captures_.prune(keep);
    updateBackdrops();
    updatingLayers_ = false;
}

void AppHost::frame() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const double dt = std::clamp(double(now.QuadPart - lastTick_.QuadPart) / double(freq_.QuadPart), 0.0, 0.05);
    lastTick_ = now;
    ++frames_;
    // Своя копия списка: окно, которое в такте закрылось (onClosed → remove), не ломает обход
    const std::vector<AppWindow*> list = windows_;
    bool anim = false;
    for (AppWindow* w : list) anim |= w->tick(dt);
    anim |= menus_.tick(dt);
    bool pending = false;
    for (AppWindow* w : list) {
        if (std::find(windows_.begin(), windows_.end(), w) == windows_.end()) continue;
        w->render(); // каждое — в свою поверхность; Commit — один, после кадра (run)
        pending |= w->needsRender();
    }
    menus_.render();
    if (!anim && !pending && !menus_.needsRender()) clock_.setRunning(false);
}

void AppHost::quit(int code) {
    exitCode_ = code;
    PostQuitMessage(code);
}

LRESULT AppHost::handle(UINT msg, WPARAM wp, LPARAM lp) {
    if (onMessage) {
        LRESULT r = 0;
        if (onMessage(msg, wp, lp, r)) return r;
    }
    switch (msg) {
    case WM_APP_WINCAPTURE:
        if (wp == WindowCaptures::kService) {
            captures_.service();
            return 0;
        }
        if (captures_.fetchAll()) {
            if (captures_.takeResized()) updateLayers();
            updateBackdrops();
            captures_.clearDirty();
        }
        return 0;
    case WM_APP_BACKDROP:
        if (wp < backdrops_.size() && !idle_) backdrops_[wp]->update();
        return 0;
    case WM_APP_WINEVENT:
        layersPending_ = false;
        if (wp == 1) {wake();for(auto* w:windows_) if(w->visible()) w->displaysChanged();} // своё окно развернули (ownEventProc)
        else updateLayers();
        return 0;
    case WM_APP_MENU_POINTER: {
        const auto input=InputHooks::get().takeMenuPointer(wp,lp);
        if(input.message && !input.popup) menus_.onHookMouse(input.message,input.point,input.opener);
        return 0;
    }
    case WM_APP_HOOK_MOUSE:
        InputHooks::get().acknowledge();
        if (wp == WM_MOUSEMOVE) InputHooks::get().moveConsumed();
        menus_.onHookMouse(wp, POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        return 0;
    case WM_APP_HOOK_KEY:
        InputHooks::get().acknowledge();
        menus_.onHookKey((DWORD)wp);
        return 0;
    case WM_SETTINGCHANGE:
        if (wp == SPI_SETDESKWALLPAPER) {
            for (auto& b : backdrops_) b->reloadWallpaper();
            updateBackdrops();
        }
        if (lp && wcscmp(reinterpret_cast<const wchar_t*>(lp), L"ImmersiveColorSet") == 0) cfg_.refreshAppearance();
        for (AppWindow* w : windows_) w->invalidate();
        return 0;
    case WM_DISPLAYCHANGE:
        // Старые подложки удаляются — сначала их забывают окна и меню, потом новые
        menus_.closeAll(false);
        menus_.forgetBackdrops();
        for (AppWindow* w : windows_) w->forgetBackdrops();
        if (!idle_ && (!backdrops_.empty() || !windows_.empty())) createBackdrops();
        else monitors_ = enumerateMonitors(); // окон нет — фон стекла создаст первое окно
        if(!idle_) for (AppWindow* w : windows_) w->displaysChanged();
        updateLayers();
        return 0;
    case WM_TIMER:
        if (wp == kTimerLayers) {
            KillTimer(wnd_, kTimerLayers);
            if (!menus_.tracking()) updateLayers(); // ненужные захваты (своё окно для меню) — на остановку
            return 0;
        }
        if (wp == kTimerIdle) {
            checkIdle();
            return 0;
        }
        if (wp == kTimerConfig) {
            KillTimer(wnd_, kTimerConfig);
            cfg_.load(opts_.configDir);
            applyAppleIconSettings(cfg_);
            design().reload();
            design().setRendering(cfg_.theme().prefs.textGamma, cfg_.theme().prefs.textContrast);
            for (AppWindow* w : windows_) w->invalidate();
            if (onConfigReloaded) onConfigReloaded();
        if(!idle_) for(auto* w:windows_) if(w->visible()) w->displaysChanged();
            TLOG("%s: config reloaded", opts_.logTag);
            return 0;
        }
        break;
    case WM_APP_COMMIT:
        dev_.flushCommit(); // модальный цикл (перетаскивание окна системой, диалог): главного цикла нет
        return 0;
    case WM_APP_DEVICELOST:
        // Видеодрайвер сбросился: окна на старом устройстве больше не рисуются — приложение выходит с этим кодом, кто его
        // запускал (оболочка) — запустит заново
        TLOG("%s: device lost", opts_.logTag);
        quit((int)kExitDeviceLost);
        return 0;
    }
    return DefWindowProcW(wnd_, msg, wp, lp);
}

int AppHost::run() {
    for (;;) {
        HANDLE handles[2];
        DWORD n = 0;
        handles[n++] = clock_.tickEvent();
        DWORD configIndex = MAXDWORD;
        if (configWatch_ != INVALID_HANDLE_VALUE) {
            configIndex = n;
            handles[n++] = configWatch_;
        }
        const DWORD r = MsgWaitForMultipleObjectsEx(n, handles, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if(r==WAIT_FAILED) {TLOG("application wait failed (%lu)",GetLastError());return 2;}
        if (r == WAIT_OBJECT_0) {
            frame();
            dev_.flushCommit(); // один Commit на кадр — на все окна
        } else if (configIndex!=MAXDWORD && r == WAIT_OBJECT_0 + configIndex) {
            FindNextChangeNotification(configWatch_);
            SetTimer(wnd_, kTimerConfig, 200, nullptr); // редактор пишет файл в несколько приёмов — ждём, пока затихнет
        }
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) return exitCode_;
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        dev_.flushCommit();
    }
}

} // namespace tahoe
