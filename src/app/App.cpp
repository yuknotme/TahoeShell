#include "app/App.h"
#include "HookProtocol.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "platform/ShellOps.h"
#include "core/Stats.h"
#include "core/Version.h"
#include "core/Paths.h"
#include "design/Design.h"
#include "platform/AppCategories.h"
#include "platform/AppleIcons.h"
#include "platform/AppStoreIcons.h"
#include "render/AppleIconDraw.h"
#include "platform/Autostart.h"
#include "platform/DesktopShell.h"
#include "platform/FinderWindow.h"
#include "platform/UiaMenus.h"
#include "platform/Launcher.h"
#include "render/SettingsIcon.h"
#include "platform/CaptureVisibility.h"
#include "platform/InputHooks.h"
#include "platform/InputLanguage.h"
#include "platform/JumpLists.h"
#include "platform/SystemOverrides.h"
#include "platform/WindowAnimations.h"
#include "platform/UiSounds.h"
#include "settings/WinSettings.h"
#include "ui/MenuActions.h"
#include "platform/Monitors.h"

#include <filesystem>
#include <wtsapi32.h>
#include <dbt.h>

namespace tahoe {

namespace {
constexpr wchar_t kAppClass[] = L"TahoeShell.App";
constexpr UINT_PTR kTimerReload = 1;
constexpr UINT_PTR kTimerSnapshot = 2;
constexpr UINT_PTR kTimerSnapshotShoot = 3;
constexpr UINT_PTR kTimerSelfTest = 4;
constexpr UINT_PTR kTimerTrayResync = 5;
constexpr UINT_PTR kTimerControls = 6;   // лупа, экранный диктор… включаются не сразу — состояние перечитываем позже
constexpr UINT_PTR kTimerSnapshotCc = 7; // снимок: Пункт управления уже открыт — открыть подробную панель
constexpr UINT_PTR kTimerSnapshotQuit = 8; // снимок: страховка — выйти, даже если какое-то окно так и не перерисовалось
constexpr UINT_PTR kTimerSnapshotHover = 42; // снимок: курсор над точкой острова — когда вид проявился (шапка, плитки)
constexpr UINT_PTR kTimerDemoQuit = 43;      // --island-demo: время вышло
constexpr UINT_PTR kTimerDemoPeek = 44;      // --island-demo peek: песня сменилась (баннер новой песни)
constexpr int kHotkeyQuit = 1;
constexpr int kHotkeySpotlight = 2;     // сочетание из настроек
constexpr int kHotkeySpotlightAlt = 3;  // запасное, пока сочетание из настроек занято другой программой
constexpr int kHotkeyRestart = 4;
constexpr int kHotkeyIsland = 6;      // раскрыть / свернуть «Остров» (theme.island.hotkey)
constexpr UINT_PTR kTimerKeyboard = 40; // раскладка меняется у окна чуть позже клавиши
constexpr UINT_PTR kTimerCaps = 41;
constexpr UINT_PTR kTimerDockMove = 11;   // курсор задержался у края другого монитора — Dock переезжает (moveDockTo)
constexpr UINT_PTR kTimerHotkeyRetry = 10; // сочетание Spotlight занято — попробовать снова (событие «освободилось» нет)
constexpr UINT_PTR kTimerTrackpadBattery = 60; // заряд трекпада: событий нет — спрашивать, пока плитка видна
// Проводник перезапустился, сменились мониторы, вышли из сна: рабочую область он пересчитывает не сразу — резерв строки
// меню и Dock проверяем, когда он закончит (AppBar::verifyAll)
constexpr UINT_PTR kTimerAppBarCheck = 12;
constexpr UINT_PTR kTimerCapturePrune = 46;
constexpr UINT_PTR kTimerLayoutLabel = 47; // выбор из меню асинхронный, приложение вправе отказать
constexpr UINT_PTR kTimerDisplays = 48;
constexpr UINT_PTR kTimerUserFile = 49;
constexpr UINT_PTR kTimerAttached=65,kTimerAttachedLate=66;
constexpr UINT kDisplaySettleMs = 160; // пачка WM_DISPLAYCHANGE / WM_DPICHANGED при выходе из игры
constexpr UINT kAppBarCheckMs = 1500;
// Свёрнутое мимо Dock окно получает миниатюру-заглушку не сразу: свёрнутое у нас за это время получит настоящую
constexpr UINT_PTR kTimerAdopt = 15;
constexpr ULONGLONG kAdoptMs = 1500;
App* g_app = nullptr;
Taskbar* g_taskbar = nullptr;
HWND g_appWnd = nullptr;

// Explorer иногда сам показывает панель задач (например, по клавише Win) — прячем обратно. Заодно он поднимает
// своё окно Shell_TrayWnd выше нашего — проверим трей (из цикла сообщений, не из обратного вызова)
void CALLBACK explorerShowProc(HWINEVENTHOOK, DWORD, HWND hwnd, LONG idObject, LONG, DWORD, DWORD) {
    if (idObject != OBJID_WINDOW || !g_taskbar || !g_taskbar->isTaskbarWindow(hwnd)) return;
    g_taskbar->enforceHidden();
    if (g_appWnd) PostMessageW(g_appWnd, WM_APP_TRAYCHECK, 0, 0);
}

double seconds(LARGE_INTEGER a, LARGE_INTEGER b, LARGE_INTEGER freq) {
    return double(b.QuadPart - a.QuadPart) / double(freq.QuadPart);
}

bool isDesktopWindow(HWND hwnd) {
    if (!hwnd) return true;
    wchar_t cls[64] = {};
    GetClassNameW(hwnd, cls, (int)std::size(cls));
    // [M 03.11] DesktopMagicOwner — окно Проводника во все мониторы без заголовка: на ≈ 0.3 с смены языка (Win+Пробел), пока
    // активен рабочий стол, Windows делает его владельцем Progman, и корень активного окна — оно. Им не было в списке: «во весь
    // монитор, без заголовка» — полноэкранная программа, строка меню пряталась на 1.5 с и уводила остров с подсказкой языка
    return wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 || wcscmp(cls, L"Shell_TrayWnd") == 0 ||
           wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 || wcscmp(cls, L"DesktopMagicOwner") == 0;
}

// Раз в 5 с (только когда что-то происходит) пишем в лог, чем был занят процесс
void maybeLogStats(bool enabled) {
    if (!enabled) return;
    static ULONGLONG last = GetTickCount64();
    ULONGLONG now = GetTickCount64();
    if (now - last < 5000) return;
    double s = (now - last) / 1000.0;
    last = now;
    TLOG("stats/s: ticks %.0f dock %.0f bar %.0f menu %.0f | capture %.0f updates %.0f copies %.0f luma %.0f",
         g_stats.ticks.exchange(0) / s, g_stats.dockRenders.exchange(0) / s, g_stats.barRenders.exchange(0) / s,
         g_stats.panelRenders.exchange(0) / s, g_stats.captureFrames.exchange(0) / s, g_stats.backdropUpdates.exchange(0) / s,
         g_stats.regionCopies.exchange(0) / s, g_stats.lumaReads.exchange(0) / s);
}

} // namespace

LRESULT CALLBACK App::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_app && g_app->wnd_ == hwnd) return g_app->onMessage(msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

// ───────────────────────────── мониторы ─────────────────────────────

Backdrop* App::backdropFor(HMONITOR monitor) {
    for (size_t i = 0; i < monitors_.size(); ++i)
        if (monitors_[i].handle == monitor && i < backdrops_.size()) return backdrops_[i].get();
    return nullptr;
}

void App::createDisplays(std::vector<MonitorInfo> monitors) {
    monitors_ = std::move(monitors);
    for (size_t i = 0; i < monitors_.size(); ++i) {
        auto b = std::make_unique<Backdrop>();
        if (Backdrop::wallpaperOverridden()) {
            // --backdrop: стекло видит только заданную картинку (сравнение снимков с кадрами Mac)
            b->startWallpaper(dev_, monitors_[i].handle, monitors_[i].rect);
        } else if (capture::visible()) {
            // Панели видны на скриншотах — захват экрана видел бы и сами панели. Фон собираем сами:
            // обои + захваты окон, лежащих под панелями
            if (!b->startComposite(dev_, monitors_[i].handle, monitors_[i].rect, &captures_, cfg_.theme().desktopMaxFps, wnd_, (WPARAM)i))
                b->startWallpaper(dev_, monitors_[i].handle, monitors_[i].rect);
        } else {
            // Там, где нет Dock, фон нужен только для цвета текста строки меню — хватит 10 кадров в секунду
            if (!sessionLocked_) b->start(dev_, monitors_[i].handle, wnd_, (WPARAM)i, monitors_[i].primary ? 0 : 100);
        }
        backdrops_.push_back(std::move(b));
    }
    MenuBar::Env env;
    env.dev = &dev_;
    env.cfg = &cfg_;
    env.glass = &glass_;
    env.menus = &menus_;
    env.tray = &trayHost_;
    env.onControlCenter = [this](MenuBar* b) { toggleControlCenter(b); };
    env.onSpotlight = [this] { toggleSpotlight(); };
    env.isTrayPinned = [this](const TrayIcon& i) { return trayPins_.isPinned(i); };
    env.onTrayMore = [this](MenuBar* b) { toggleTrayPopup(b); };
    env.onTrayUnpin = [this](const TrayIcon& icon) {
        trayPins_.setPinned(icon, false);
        trayLayoutChanged();
    };
    env.onTrayPress = [this](MenuBar* b, const TrayIcon& icon, bool right, RECT r) { trayPress(b, false, icon, right, r); };
    env.onTrayRelease = [this](const TrayIcon& icon, bool right) { trayRelease(icon, right); };
    env.controls = &controls_;
    env.onControl = [this](MenuBar* b, ControlId id, RECT r) { menuBarControl(b, id, r); };
    env.onControlMenu = [this](MenuBar* b, ControlId id, POINT at) {
        MenuItem remove;
        remove.title = L"Убрать из строки меню";
        remove.action = [this, id] { setMenuBarControl(id, false); };
        MenuItem edit;
        edit.title = L"Изменить элементы управления…";
        edit.action = [this] { startEditingControls(); };
        menus_.openAt({remove, MenuItem::sep(), edit}, POINT{at.x, at.y + (LONG)std::round(cfg_.theme().menu.gap * b->scale())},
                      b->monitor(), b->backdrop());
    };
    env.appWindow = wnd_;
    env.onKeyboardLayout = [this](MenuBar* b) { showKeyboardLayouts(b); };
    env.requestFrame = [this] { requestFrame(); };
    // «Остров» лежит над строкой меню: строка пропускает к нему мышь и, встав наверх заново, поднимает его обратно
    env.passThrough = [this](POINT p) { return island_.ownsScreenPoint(p); };
    env.raised = [this] {
        if (captureOverlay_.isOpen()) captureOverlay_.raise(); // замёрзший экран — над строкой меню, остров — над ним
        island_.keepOnTop("menu bar raised");
    };
    const auto privacy = privacyWatch_.state();
    for (size_t i = 0; i < monitors_.size(); ++i) {
        if (!monitors_[i].primary && !cfg_.theme().menuBar.allMonitors) continue;
        auto bar = std::make_unique<MenuBar>();
        bar->create(env, monitors_[i], backdrops_[i].get());
        bar->setPrivacy(privacy.mic, privacy.camera);
        tracker_.excludeWindow(bar->window());
        bars_.push_back(std::move(bar));
    }
    refreshKeyboardLayout(true);
    syncIsland();
}

void App::destroyDisplays() {
    board_.stop();
    finishEditingControls();
    menus_.forgetBackdrops();
    cc_.forgetBackdrops();
    gallery_.forgetBackdrops();
    ghost_.forgetBackdrops();
    ccBar_ = nullptr;
    hud_.forgetBackdrops();
    island_.forgetBackdrops();
    switcher_.forgetBackdrops();
    stack_.forgetBackdrops();
    preview_.forgetBackdrops();
    trayPopup_.forgetBackdrops();
    about_.forgetMaterial();
    about_.dropBackdrops();
    spotlight_.forgetBackdrops();
    // Окна (не всплывающие) — остаются открытыми, фон им — заново после пересоздания (checkMonitors)
    viewOptions_.dropBackdrops();
    quickLook_.dropBackdrops();
    for (auto& w : infos_) w->dropBackdrops();
    for (auto& w : pins_) w->dropBackdrops();
    mission_.reset();
    missionSave_.clear();missionUndo_.clear();missionDisplays_=0;
    expose_.reset();
    exposeRegions_.clear();
    wallBackdrops_.clear();
    wallStale_.clear(); // новые фоны «только рабочий стол» прочитают обои сами
    // Меню значка трея помнит строку меню, под которой открыто (trayMenu_.bar), а строки сейчас уничтожаются. Событие меню
    // программы, пришедшее позже (Opened, Silent — ждём его до нескольких секунд), открывало наше меню под удалённой
    // строкой. Ожидание — отменить (меню программы, если открыто, закрывается), запись — забыть: события старого
    // ожидания дальше не совпадают ни с чем (onNativeMenu). Наше меню уже закрыто выше (menus_.forgetBackdrops). Выбранный
    // пункт программы (chosen) выполняется — его не прерываем, как и при обычном закрытии меню
    if (trayMenu_.token && !trayMenu_.chosen) nativeMenus_.cancel(trayMenu_.token);
    trayMenu_ = TrayMenu{};
    for (auto& b : bars_) {
        tracker_.forgetWindow(b->window());
        b->destroy();
    }
    bars_.clear();
}

void App::scheduleMonitorCheck(bool force) {
    if (quitting_ || !ready_) return;
    displayForce_ |= force;
    // Разбор — в главном цикле. Из вложенной очереди COM нельзя удалять панель, которая ещё в ABM_REMOVE.
    if (!SetTimer(wnd_, kTimerDisplays, displayForce_ ? 1 : kDisplaySettleMs, nullptr)) {
        displayPending_ = true;
        PostMessageW(wnd_, WM_NULL, 0, 0);
    }
}

void App::checkMonitors(bool force) {
    if (quitting_) return;
    if (displayUpdating_) {
        scheduleMonitorCheck(force);
        return;
    }
    auto now = enumerateMonitors();
    if (!validDisplays(now)) {
        // Драйвер ещё меняет режим: не уничтожать работающие панели ради пустого снимка.
        if (++displayRetries_ <= 5) scheduleMonitorCheck(force);
        return;
    }
    displayRetries_ = 0;
    const bool changed = !sameDisplays(now, monitors_);
    if (!force && !changed) {
        for (auto& old : monitors_)
            for (const auto& m : now)
                if (m.handle == old.handle) old.work = m.work;
        return;
    }
    displayUpdating_ = true;
    ++displayEpoch_;
    TLOG("app: monitors changed");
    if (changed) brightness_.reprobe();
    KillTimer(wnd_, kTimerDockMove);
    dockMoveTo_ = nullptr;
    dockEdgeDocks_.clear();
    dockEdgeMonitors_.clear();
    InputHooks::get().setDockEdges({});
    previewWarm_.clear();
    previewWarmDock_ = nullptr;
    destroyDisplays();
    for (auto& d : extraDocks_) d->destroy();
    extraDocks_.clear();
    auto old = std::move(backdrops_);
    backdrops_.clear();
    createDisplays(std::move(now));
    // Dock остаётся на своём мониторе, если тот ещё подключён (переехал туда за курсором), иначе — на основной
    const MonitorInfo primary = primaryDisplay(monitors_);
    MonitorInfo keep = primary;
    if (cfg_.theme().dock.followCursor)
        for (const MonitorInfo& m : monitors_)
            if (m.device == dockMonitor_.device) keep = m;
    dockMonitor_ = keep;
    dock_.setMonitor(dockMonitor_, backdropFor(dockMonitor_.handle));
    syncExtraDocks();
    // Строка трея остаётся на главном экране даже при переезде Dock за курсором.
    trayHost_.setTaskbarRect(RECT{primary.rect.left, primary.rect.top, primary.rect.right,
                                  primary.rect.top + (LONG)std::round(cfg_.theme().menuBar.height * cfg_.scaleFor(primary.scale))});
    for (auto& m : monitors_) {
        MONITORINFO mi{sizeof(mi)};
        if (GetMonitorInfoW(m.handle, &mi)) m.work = mi.rcWork;
    }
    // Открытые окна — на фон своего монитора (с прежним они бы читали удалённое)
    auto rebind = [this](GlassPopup& p) {
        if (!p.isOpen()) return;
        const RECT c = p.contentRect();
        const HMONITOR h = MonitorFromRect(&c, MONITOR_DEFAULTTONEAREST);
        for (const MonitorInfo& m : monitors_)
            if (m.handle == h) {
                p.relocate(m, &p == &about_ ? deskBackdrop(m) : nullptr);
                return;
            }
        p.hide(false);
    };
    rebind(about_);
    rebind(viewOptions_);
    rebind(quickLook_);
    for (auto& w : infos_) rebind(*w);
    for (auto& w : pins_) rebind(*w);
    old.clear(); // старые захваты — после того как Dock переключился на новые
    displayUpdating_ = false;
    syncBoard();
    menuWindow_ = nullptr;
    updateAppMenus(GetForegroundWindow());
    refreshKeyboardLayout(true);
    forDocks([](Dock& d) { d.onWindowsChanged(); });
    adoptMinimized();
    updateDockEdges();
    updateImmersive();
    updateLayers();
    armActive(GetForegroundWindow());
    requestFrame();
}

// Окружение Dock: общее у всех Dock (на каждом мониторе — свой, theme.dock.monitor = "all"); стопка открывается над тем
// Dock, из которого её открыли
Dock::Env App::dockEnv(Dock* dock) {
    Dock::Env env;
    env.dev = &dev_;
    env.cfg = &cfg_;
    env.glass = &glass_;
    env.icons = &icons_;
    env.tracker = &tracker_;
    env.menus = &menus_;
    env.openStack = [this, dock](const std::wstring& folder, const std::wstring& title, POINT anchor, const std::string& sort) {
        if (stack_.isOpen()) {
            stack_.hide();
            return;
        }
        menus_.closeAll(false);
        stack_.open(folder, title, anchor, dock->monitor(), backdropFor(dock->monitor().handle), dock->edge(), sort);
    };
    // Окна программы при наведении на значок (theme.dock.windowPreviews): панель над значком того Dock, где курсор
    env.showPreviews = [this, dock](const std::vector<HWND>& windows, const std::wstring& name, const IconImage& icon, POINT anchor) {
        // Дальше захваты держат только показанные карточки.
        if (previewWarmDock_ == dock) {
            previewWarmDock_ = nullptr;
            previewWarm_.clear();
            captures_.requestPrune();
        }
        if (menus_.tracking() || stack_.isOpen()) return; // открыто меню или стопка — не поверх них
        preview_.open(windows, name, icon, anchor, dock->monitor(), backdropFor(dock->monitor().handle), dock->edge());
    };
    env.previewHover = [this](bool over) { preview_.setDockHover(over); };
    // Курсор остановился на значке — захваты окон программы запускаются сразу: к появлению панели картинки уже есть
    env.previewWarm = [this, dock](const std::vector<HWND>& windows) {
        if (windows.empty() && previewWarmDock_ != dock) return;
        previewWarmDock_ = windows.empty() ? nullptr : dock;
        previewWarm_.clear();
        // Тот же порядок и предел, что в Dock::showPreviewFor и WindowPreview::open.
        for (HWND w : windows)
            if (IsWindow(w)) previewWarm_.push_back(w);
        std::stable_sort(previewWarm_.begin(), previewWarm_.end(),
                         [this](HWND a, HWND b) { return tracker_.createdOrder(a) < tracker_.createdOrder(b); });
        const size_t limit = (size_t)cfg_.theme().windowPreview.maxCards;
        if (previewWarm_.size() > limit) previewWarm_.resize(limit);
        std::erase_if(previewWarm_, [](HWND w) { return IsIconic(w) != FALSE; });
        for (HWND w : previewWarm_) captures_.want(w);
        captures_.requestPrune();
    };
    env.hidePreviews = [this] {
        if (preview_.isOpen()) preview_.hide();
    };
    env.previewsOpen = [this] { return preview_.isOpen(); };
    env.previewRect = [this] { return preview_.screenRect(); };
    // Снимок окна для миниатюры в Dock: последний кадр захвата окна, иначе кусок кадра экрана
    env.captureWindow = [this](HWND h, const RECT& windowRect, const RECT& visible, const RECT& part, IconImage& img) {
        if (captures_.readback(h, windowRect, visible, part, 384, img)) return true;
        for (auto& b : backdrops_)
            if (b->readScreen(part, 384, img)) return true;
        return false;
    };
    env.captureFrame = [this](HWND h, const RECT& windowRect, const RECT& visible, const RECT& part, ComPtr<ID3D11Texture2D>& tex, RECT& crop) {
        if (captures_.copyFrame(h, windowRect, visible, part, tex, crop)) return true;
        for (auto& b : backdrops_)
            if (b->copyScreen(part, tex)) {
                // Кусок кадра монитора — только то, что на нём (за краем монитора — обрезан)
                D3D11_TEXTURE2D_DESC d{};
                tex->GetDesc(&d);
                crop = RECT{0, 0, (LONG)d.Width, (LONG)d.Height};
                return true;
            }
        return false;
    };
    env.captureFrames = [this](HWND h) -> uint64_t {
        const WindowCapture* c = captures_.get(h);
        return c ? c->frameCount() : 0;
    };
    env.freshContent = [this](HWND h, ULONGLONG since) -> int {
        const WindowCapture* c = captures_.get(h);
        if (!c) return GetTickCount64() - since > 400 ? -1 : 0; // захват ещё запускается; так и нет — не узнать
        if (c->lastFrameAt() <= since) return 0;
        return captures_.frameLooksBlank(h) ? 2 : 1;
    };
    env.frameBlank = [this](HWND h) { return captures_.get(h) && captures_.frameLooksBlank(h); };
    env.quitting = [this](HWND h) {
        DWORD pid = 0;
        if (GetWindowThreadProcessId(h, &pid)) transition_.quitting(pid);
    };
    env.windowGrid = [this](HWND h, const RECT& part, std::vector<uint8_t>& grid) {
        RECT wr{}, vis{};
        if (!GetWindowRect(h, &wr)) return false;
        vis = visibleFrame(h, wr);
        return captures_.frameGrid(h, wr, vis, part, Dock::kRevealGridCols, Dock::kRevealGridRows, grid);
    };
    env.setUser = [this](const std::string& path, Json value) {
        cfg_.setUser(path, std::move(value));
        reloadConfig();
    };
    env.openSettings = [this] { showSettings(L"dock"); };
    env.showAllWindows = [this, dock](const std::vector<HWND>& windows) { showAppWindows(*dock, windows); };
    env.appWindow = wnd_;
    env.requestFrame = [this] { requestFrame(); };
    // Список закреплённых сменился в одном Dock (перетащили, убрали, добавили разделитель) — остальные перечитывают его
    env.pinnedChanged = [this, dock] {
        forDocks([dock](Dock& d) {
            if (&d != dock) d.reloadPinned();
        });
    };
    return env;
}

// ───────────────────────────── край экрана у Dock, переезд Dock ─────────────────────────────

void App::updateDockEdges() {
    std::vector<RECT> zones;
    std::vector<Dock*> docks;
    std::vector<HMONITOR> mons;
    // У каждого Dock — полоса у края вдоль него, пока он спрятан
    forDocks([&](Dock& d) {
        zones.push_back(d.edgeZone());
        docks.push_back(&d);
        mons.push_back(d.monitorHandle());
        if (IsRectEmpty(&zones.back())) d.edgeTouch(false); // не прячется — край ему не нужен
    });
    // [M] Как у Mac (theme.dock.monitor = "follow"): Dock один, а курсор, задержавшийся у того же края другого монитора,
    // уводит его туда — полоса в 2 px во всю длину края. В самопроверке — нет (её окна и проверки — на мониторе Dock)
    if (cfg_.theme().dock.followCursor && extraDocks_.empty() && monitors_.size() > 1 && opts_.selfTestDir.empty() &&
        opts_.genieLabDir.empty()) {
        const DockEdge e = dock_.edge();
        for (const MonitorInfo& m : monitors_) {
            if (m.handle == dockMonitor_.handle) continue;
            const RECT& r = m.rect;
            zones.push_back(e == DockEdge::Left    ? RECT{r.left, r.top, r.left + 2, r.bottom}
                            : e == DockEdge::Right ? RECT{r.right - 2, r.top, r.right, r.bottom}
                                                   : RECT{r.left, r.bottom - 2, r.right, r.bottom});
            docks.push_back(nullptr);
            mons.push_back(m.handle);
        }
    }
    const bool any = std::any_of(zones.begin(), zones.end(), [](const RECT& z) { return !IsRectEmpty(&z); });
    dockEdgeMonitors_ = std::move(mons);
    dockEdgeDocks_ = std::move(docks);
    InputHooks::get().setDockEdges(any ? zones : std::vector<RECT>{});
}

void App::moveDockTo(HMONITOR handle) {
    if (handle == dockMonitor_.handle || !cfg_.theme().dock.followCursor) return;
    POINT p{};
    GetCursorPos(&p);
    if (MonitorFromPoint(p, MONITOR_DEFAULTTONULL) != handle) return; // курсор уже ушёл с того монитора
    for (const MonitorInfo& m : monitors_) {
        if (m.handle != handle) continue;
        TLOG("dock: moves to %s (the pointer stayed at its edge)", narrow(m.device).c_str());
        menus_.closeAll(false);
        if (stack_.isOpen()) stack_.hide();
        if (preview_.isOpen()) preview_.hide(false);
        dockMonitor_ = m;
        dock_.moveTo(m, backdropFor(m.handle));
        armActive(GetForegroundWindow()); // картинка активного окна наготове — на мониторе Dock
        updateImmersive();
        updateLayers();
        requestFrame();
        return;
    }
}

// ───────────────────────────── Dock на каждом мониторе ─────────────────────────────

void App::syncExtraDocks() {
    // Самопроверка, лаборатория и снимки — с одним Dock (их окна и замеры — на мониторе Dock)
    const bool all = cfg_.theme().dock.allMonitors && opts_.selfTestDir.empty() && opts_.genieLabDir.empty() && opts_.snapshotPath.empty();
    std::vector<MonitorInfo> want;
    if (all)
        for (const MonitorInfo& m : monitors_)
            if (m.handle != dockMonitor_.handle) want.push_back(m);
    const size_t before = extraDocks_.size();
    std::erase_if(extraDocks_, [&](std::unique_ptr<Dock>& d) {
        const bool keep = std::any_of(want.begin(), want.end(), [&](const MonitorInfo& m) { return m.handle == d->monitorHandle(); });
        if (!keep) {
            if (previewWarmDock_ == d.get()) {
                previewWarmDock_ = nullptr;
                previewWarm_.clear();
                captures_.requestPrune();
            }
            dockEdgeDocks_.clear();
            dockEdgeMonitors_.clear();
            d->destroy();
        }
        return !keep;
    });
    for (const MonitorInfo& m : want) {
        if (std::any_of(extraDocks_.begin(), extraDocks_.end(), [&](auto& d) { return d->monitorHandle() == m.handle; })) continue;
        auto d = std::make_unique<Dock>();
        Dock::Env env = dockEnv(d.get());
        env.backdrop = backdropFor(m.handle);
        d->create(env, m);
        TLOG("dock: one more on %s", narrow(m.device).c_str());
        extraDocks_.push_back(std::move(d));
    }
    if (extraDocks_.size() != before || !extraDocks_.empty()) {
        armActive(GetForegroundWindow());
        updateImmersive();
        if (!displayUpdating_ && ready_) updateDockEdges();
        requestFrame();
    }
}

Dock& App::dockOn(HMONITOR monitor) {
    for (auto& d : extraDocks_)
        if (d->monitorHandle() == monitor) return *d;
    return dock_;
}

Dock& App::dockFor(HWND window) {
    if (extraDocks_.empty() || !window) return dock_;
    HWND root = GetAncestor(window, GA_ROOT);
    if (!root) root = window;
    Dock* owner = nullptr;
    forDocks([&](Dock& d) {
        if (!owner && d.ownsWindow(root)) owner = &d;
    });
    if (owner) return *owner;
    // Для свёрнутого окна Windows берёт прежний прямоугольник. rcNormalPosition здесь в другой системе координат.
    return dockOn(MonitorFromWindow(root, MONITOR_DEFAULTTONEAREST));
}

// [M] У Mac каждое свёрнутое окно — миниатюра в Dock. Окна, свёрнутые мимо нас (до запуска оболочки, программой из
// скрытого состояния — главное окно Steam, пока Dock был спрятан), получают миниатюру-заглушку в Dock своего монитора
void App::adoptMinimized() {
    const ULONGLONG now = GetTickCount64();
    ULONGLONG wait = 0;
    std::unordered_map<HWND, ULONGLONG> seen;
    for (const TrackedWindow& w : tracker_.windows()) {
        if (!w.minimized) continue;
        auto it = minimizedSeen_.find(w.hwnd);
        const ULONGLONG since = it != minimizedSeen_.end() ? it->second : now;
        seen[w.hwnd] = since;
        bool owned = false;
        forDocks([&owned, &w](Dock& d) { owned |= d.ownsWindow(w.hwnd); });
        if (owned) continue;
        if (now - since < kAdoptMs) {
            wait = std::max(wait, kAdoptMs - (now - since));
            continue;
        }
        dockFor(w.hwnd).adoptMinimized(w.hwnd, w.app);
    }
    minimizedSeen_ = std::move(seen);
    if (wait) SetTimer(wnd_, kTimerAdopt, (UINT)wait + 50, nullptr);
}

void App::armActive(HWND window) {
    if (sessionLocked_ || memory_.constrained()) window=nullptr;
    Dock& owner = extraDocks_.empty() || !window ? dock_ : dockOn(MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST));
    forDocks([&owner](Dock& d) {
        if (&d != &owner) d.armMinimize(nullptr);
    });
    owner.armMinimize(window);
}

// ───────────────────────────── «Погружение» ─────────────────────────────
// По мотивам MyDockFinder (запись пользователя): развёрнутое окно — во весь экран под строкой меню, строка меню — его верх,
// растянутый вверх, Dock уходит, пока окно впереди, и выезжает от края экрана. Как у Mac (окно до Dock, строка над
// обоями) — когда режим выключен

namespace {

// [M] Развёрнутое окно — или окно, которое программа сама растянула на всю рабочую область, не помечая «развёрнутым»
// (свои кнопки заголовка у части программ; «Заполнить экран» двойным нажатием на заголовок): строка меню и Dock видят их
// одинаково, как Mac. Раньше — только IsZoomed: у таких программ строка меню не перенимала цвет окна (пользователь).
// Окно во весь монитор (игра, видео) — не «развёрнутое»: его прячет режим полного экрана
bool looksMaximized(HWND h) {
    if (IsZoomed(h)) return true;
    if (GetWindowLongW(h, GWL_STYLE) & WS_CHILD) return false;
    RECT r{};
    if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) GetWindowRect(h, &r);
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONULL), &mi)) return false;
    const RECT& w = mi.rcWork;
    const bool fills = r.left <= w.left + 2 && r.top <= w.top + 2 && r.right >= w.right - 2 && r.bottom >= w.bottom - 2;
    const bool wholeMonitor = r.top <= mi.rcMonitor.top && r.bottom >= mi.rcMonitor.bottom;
    return fills && !wholeMonitor;
}

// Окно программы для «Погружения»: окно панели задач или растянутое на рабочую область (у части программ главное окно
// принадлежит скрытому владельцу — панели задач его не видно, а развёрнуто именно оно)
// Полноэкранная программа: окно закрывает весь свой монитор и это не обычное развёрнутое окно с заголовком (видео во
// весь экран в браузере, игра, демонстрация экрана Discord во весь экран)
bool fullscreenWindow(HWND h) {
    if (!h || !IsWindowVisible(h) || IsIconic(h) || WindowTracker::isInvisible(h)) return false;
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return false;
    const LONG style = GetWindowLongW(h, GWL_STYLE), ex = GetWindowLongW(h, GWL_EXSTYLE);
    if ((style & WS_CHILD) || (ex & WS_EX_TRANSPARENT)) return false;
    if ((style & WS_CAPTION) == WS_CAPTION) return false;                // окно с заголовком Windows
    if (IsZoomed(h) && (style & WS_THICKFRAME)) return false;           // развёрнутое со своим заголовком (Chromium)
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONULL), &mi)) return false;
    RECT r{};
    GetWindowRect(h, &r);
    const RECT& m = mi.rcMonitor;
    return r.left <= m.left && r.top <= m.top && r.right >= m.right && r.bottom >= m.bottom;
}

bool immersiveCandidate(HWND h) {
    // [M] Невидимая накладка на всю рабочую область (помощник HyperX NGENUITY: прозрачность 0): похожа на развёрнутое окно,
    // а её захват — сплошной фон формы 240,240,240. Строка меню и Dock продолжали его и становились белыми
    if (WindowTracker::isInvisible(h)) return false;
    if (WindowTracker::isTaskbarWindow(h)) return true;
    const LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
    if (ex & (WS_EX_TRANSPARENT | WS_EX_NOACTIVATE)) return false; // накладки, подсказки
    return looksMaximized(h);
}

} // namespace

HWND App::activeAppWindow() const {
    HWND fg = GetForegroundWindow();
    if (!fg) return nullptr;
    // Свои окна оболочки (Dock, строка меню, меню, Spotlight) активное приложение не меняют — берём программу, чьи
    // меню в строке. Окна других потоков (и «чужое» окно самопроверки) — как окна программ
    if (GetWindowThreadProcessId(fg, nullptr) == GetCurrentThreadId()) return menuWindow_;
    HWND root = GetAncestor(fg, GA_ROOTOWNER);
    if (!root) root = fg;
    return isDesktopWindow(root) ? nullptr : root;
}

HWND App::maximizedUnderBar(const MenuBar& bar) const {
    // Сверху вниз по окнам экрана: первое окно программы, которое заходит на полосу сразу под строкой. Развёрнутое — оно и
    // есть (строка продолжает его, даже если небольшое окно поверх заходит на полосу — тогда строка продолжает оба);
    // обычное окно во всю ширину полосы — развёрнутого под строкой нет
    const MonitorInfo& m = bar.monitor();
    const LONG y = bar.screenBottom();
    const RECT strip{m.rect.left, y, m.rect.right, y + 2};
    for (HWND h = GetTopWindow(nullptr); h; h = GetWindow(h, GW_HWNDNEXT)) {
        if (!IsWindowVisible(h) || IsIconic(h)) continue;
        if (GetWindowThreadProcessId(h, nullptr) == GetCurrentThreadId()) continue; // сама оболочка
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) continue;
        if (!immersiveCandidate(h)) continue; // подсказки, меню, прозрачные накладки поверх экрана
        RECT r{};
        if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) GetWindowRect(h, &r);
        RECT hit{};
        if (!IntersectRect(&hit, &r, &strip)) continue;
        if (looksMaximized(h)) return MonitorFromWindow(h, MONITOR_DEFAULTTONULL) == m.handle ? h : nullptr;
        if (r.left <= strip.left && r.right >= strip.right) return nullptr;
    }
    return nullptr;
}

void App::updateImmersive() {
    if (displayUpdating_) return;
    // Полноэкранная программа на мониторе активного окна — строка меню и Dock там прячутся (AppBar), в любом режиме
    HWND fg = activeAppWindow();
    AppBar::setActiveFullscreen(fullscreenWindow(fg) ? MonitorFromWindow(fg, MONITOR_DEFAULTTONULL) : nullptr);
    const bool on = cfg_.theme().immersive;
    immersiveWaiting_ = false;
    for (auto& b : bars_) {
        HWND under = on ? maximizedUnderBar(*b) : nullptr;
        // Составной фон видит окно через его захват: пока первого кадра нет, полоса под строкой — обои, и переход начинался
        // бы с полос обоев. Первый кадр нужен и при переходе с другого развёрнутого окна.
        bool ready = under != nullptr;
        if (under && capture::visible() && b->immersiveWindow() != under) {
            WindowCapture* c = captures_.get(under);
            ready = c && c->texture();
            immersiveWaiting_ = immersiveWaiting_ || !ready;
        }
        b->setImmersive(ready ? under : nullptr);
    }
    // Dock уступает развёрнутому окну своего монитора: активному или — активное на другом мониторе — верхнему окну
    // программы на своём (Dock на каждом мониторе)
    HWND active = on ? activeAppWindow() : nullptr;
    const bool notApp = active && !immersiveCandidate(active); // меню значка в трее, подсказка: Dock — как был
    forDocks([&](Dock& d) {
        bool dodge = false;
        HWND w = nullptr;
        if (on && notApp) {
            dodge = d.dodging();
        } else if (on) {
            const HMONITOR mon = d.monitorHandle();
            w = active && MonitorFromWindow(active, MONITOR_DEFAULTTONULL) == mon ? active : nullptr;
            if (!w && monitors_.size() > 1) w = topAppWindowOn(mon);
            dodge = w && !IsIconic(w) && looksMaximized(w) && MonitorFromWindow(w, MONITOR_DEFAULTTONULL) == mon;
        }
        if (dodge != d.dodging()) {
            wchar_t cls[64] = L"";
            if (w) GetClassNameW(w, cls, 64);
            TLOG("immersive: window %p [%s] %s", (void*)w, narrow(cls).c_str(), dodge ? "is maximized" : "is not maximized");
        }
        d.setDodge(dodge);
    });
}

HWND App::topAppWindowOn(HMONITOR monitor) const {
    for (HWND h = GetTopWindow(nullptr); h; h = GetWindow(h, GW_HWNDNEXT)) {
        if (!IsWindowVisible(h) || IsIconic(h) || GetWindowThreadProcessId(h, nullptr) == GetCurrentThreadId()) continue;
        if (MonitorFromWindow(h, MONITOR_DEFAULTTONULL) != monitor) continue;
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) continue;
        if (immersiveCandidate(h)) return h;
    }
    return nullptr;
}

// ───────────────────────────── меню приложения ─────────────────────────────

void App::updateAppMenus(HWND foreground) {
    DWORD pid = 0;
    if (foreground) GetWindowThreadProcessId(foreground, &pid);
    bool skip = foreground && pid == GetCurrentProcessId(); // наши окна не меняют «активное приложение»
    // [M] Как у Mac, всплывающие окна программы — её меню значка трея (Discord, Steam, WPF), подсказки — и невидимое окно,
    // которое программа делает активным перед своим меню, программу активной не делают: строка меню остаётся, открытые
    // меню — тоже. Иначе наше меню значка трея закрывалось, едва меню программы, прочитанное вместо него, уходило
    if (!skip && foreground && !isDesktopWindow(foreground)) {
        const LONG style = GetWindowLongW(foreground, GWL_STYLE), ex = GetWindowLongW(foreground, GWL_EXSTYLE);
        skip = !IsWindowVisible(foreground) || ((style & WS_POPUP) && (ex & WS_EX_TOOLWINDOW) && !(ex & WS_EX_APPWINDOW));
    }
    // [M] Строка меню ещё пуста (запуск оболочки), а активным Windows считает скрытое окно (Discord, закрытый в трей),
    // наше или никакое: логотипа и меню не было, пока пользователь не щёлкнет по другому окну. Как у Mac, строка меню
    // не бывает пустой — верхнее окно программы, а если окон нет — рабочий стол (Finder)
    if ((skip || !foreground) && (bars_.empty() || bars_.front()->titleCount() == 0)) {
        skip = false;
        foreground = nullptr;
        for (auto& b : bars_)
            if (!foreground) foreground = topAppWindowOn(b->monitor().handle);
    }
    if (skip) return;
    HWND root = foreground ? GetAncestor(foreground, GA_ROOTOWNER) : nullptr;
    if (!root) root = foreground;
    const bool desktop = isDesktopWindow(root);
    for (auto& b : bars_) b->setDesktopActive(desktop); // автоскрытие строки меню «на рабочем столе»
    if (desktop) root = nullptr;
    if (root == menuWindow_ && !bars_.empty() && bars_.front()->titleCount() > 0) return;
    // Открытое меню программы устарело — закрыть. Меню значка трея от активной программы не зависит: его не трогаем
    // (меню программы, прочитанное вместо него, уходя, возвращает фокус окну, бывшему до щелчка, — меню закрывалось)
    if (menus_.tracking() && !trayMenu_.shown) menus_.closeAll(false);
    menuWindow_ = root;

    AppContext ctx;
    ctx.hwnd = root;
    if (desktop) {
        // Рабочий стол — это Finder (как в macOS)
        wchar_t win[MAX_PATH];
        GetWindowsDirectoryW(win, MAX_PATH);
        ctx.app.exePath = toLower(std::wstring(win) + L"\\explorer.exe");
        ctx.app.aumid = L"Microsoft.Windows.Explorer";
    } else {
        ctx.app = identifyWindow(root);
        if (ctx.app.empty() && root) {
            // Рамка UWP, в которую приложение ещё не загрузилось, — пока по её собственному процессу
            GetWindowThreadProcessId(root, &ctx.app.pid);
            ctx.app.exePath = exePathForPid(ctx.app.pid);
        }
    }
    ctx.name = dock_.appNameFor(ctx.app);
    if (ctx.name.empty()) ctx.name = provider_.profileName(ctx.app);
    if (ctx.name.empty() && !ctx.app.aumid.empty() && (ctx.app.exePath.empty() || ctx.app.exePath.find(L"\\windowsapps\\") != std::wstring::npos))
        ctx.name = displayNameForAumid(ctx.app.aumid);
    if (ctx.name.empty()) ctx.name = displayNameForExe(ctx.app.exePath);
    auto titles = provider_.build(ctx);
    for (auto& b : bars_) b->setTitles(titles);
}

// ───────────────────────────── жизненный цикл ─────────────────────────────

bool App::init() {
    QueryPerformanceFrequency(&freq_);
    QueryPerformanceCounter(&lastTick_);

    if (!opts_.appearance.empty()) cfg_.forceAppearance(opts_.appearance == L"light" ? "light" : "dark");
    // Язык: --lang; самопроверка и снимки без него — по-русски (их сверяют с русскими строками и записями русского Mac)
    if (!opts_.lang.empty()) lang::force(narrow(opts_.lang));
    else if (!opts_.selfTestDir.empty() || !opts_.snapshotPath.empty()) lang::force("ru");
    if (!opts_.accent.empty()) cfg_.forceAccent(narrow(opts_.accent));
    if (!opts_.iconStyle.empty()) cfg_.forceIconAppearance(narrow(opts_.iconStyle));
    if (!opts_.backdropImage.empty()) Backdrop::setWallpaperOverride(opts_.backdropImage);
    if (opts_.noUser) cfg_.ignoreUserForTest(true);
    if (!cfg_.load(opts_.configDir)) TLOG("app: config incomplete, using defaults where missing");
    appleicons::load(opts_.configDir); // значки Apple из выгрузки с Mac (если она есть)
    appcategories::load(opts_.configDir); // категории программ для плашек «Приложений» Spotlight
    applyAppleIconSettings(cfg_);
    uisound::setEnabled(cfg_.theme().uiSounds, cfg_.theme().volumeFeedback);
    // Снимок (--snapshot) показывает Dock: автоскрытие из личных настроек спрятало бы его. Только в памяти — user.json не трогаем
    if (!opts_.snapshotPath.empty()) cfg_.setAutohideForTest(false);
    capture::setVisible(cfg_.theme().captureVisible);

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
    safeUpdateMsg_=RegisterWindowMessageW(L"TahoeShell.SafeUpdate.v1");
    gate_.create([this](HWND w, bool foreign) { return onMinimizing(w, foreign); });
    gate_.onTransition = [this](HWND w, LPARAM what) { return onWindowTransition(w, what); };
    gate_.onCaptureKey = [this](WPARAM what, LPARAM vk) { captureKey(what, vk); };
    gate_.onBattery = [this](int level, int source) {
        if (level == trackpadBattery_ && trackpadCharging_ == (source == tahoehook::kBatteryUsb)) return;
        trackpadBattery_ = level;
        trackpadCharging_ = source == tahoehook::kBatteryUsb;
        TLOG("trackpad battery: %d%% (source %d)", level, source);
        for (auto& b : bars_) b->controlsChanged();
        cc_.statsChanged(); // перерисовать плитки
        if (gallery_.isOpen()) gallery_.refresh();
        requestFrame();
    };
    InputHooks::get().start(wnd_);
    // Разблокировку сеанса — знать (WM_WTSSESSION_CHANGE): хуки ввода тогда ставятся заново. Не вышло (служба сеансов ещё
    // не запущена — ранний автозапуск) — останется только пробуждение после сна
    if (!WTSRegisterSessionNotification(wnd_, NOTIFY_FOR_THIS_SESSION)) TLOG("app: no session notifications (%lu)", GetLastError());

    if (!dev_.create()) {
        MessageBoxW(nullptr, lang::tr(L"Не удалось инициализировать Direct3D 11.").c_str(), L"TahoeShell", MB_ICONERROR);
        return false;
    }
    dev_.lostNotify = wnd_;
    dev_.commitNotify = wnd_; // кадры окон — одним Commit в конце кадра (render/Surface)
    transition_.init(dev_, cfg_, [this] { requestFrame(); });
    transition_.setReport([this](CloseResult result) { publishMotion(result); });
    publishMotion(CloseResult::Ready);
    transition_.setStillFrame([this](HWND h, const RECT& window, const RECT& visible) {
        if (quitting_ || sessionLocked_ || displayUpdating_ || !capture::visible()) return ComPtr<ID3D11Texture2D>{};
        return captures_.stillFrame(h,window,visible);
    });
    transition_.setCapture([this](HWND h) { captures_.want(h); }, [this](HWND h) -> uint64_t {
        const WindowCapture* c = captures_.get(h);
        return c ? c->frameCount() : 0;
    });
    // Окно оболочки («Разметка», «Свойства») вышло на экран со своим первым кадром: захват, который не запустился, пока его
    // картинки ещё не было, — сейчас (иначе свёрнутое сразу окно уходило в Dock без «Джинна»)
    GlassPopup::onPictureShown = [this](HWND h) { captures_.retry(h); };
    design().init(&dev_, &cfg_);
    if (!glass_.init(dev_, opts_.shaderDir)) TLOG("app: glass shader failed");
    shaderTime_ = fileWriteTime(glass_.shaderPath());

    icons_.start(wnd_, appDataDir() + L"\\icons");
    tracker_.excludeWindow(wnd_);
    tracker_.start(wnd_); // обработчики подключаем после создания Dock

    taskbar_.hide();
    // Прошлый экземпляр упал, выключив анимацию сворачивания Windows для окна администратора, — вернуть
    if (opts_.selfTestDir.empty() && opts_.genieLabDir.empty()) winanim::restoreFromDisk();
    g_taskbar = &taskbar_;
    g_appWnd = wnd_;
    hookExplorerShow();

    clock_.start();
    memory_.start();
    provider_.load(opts_.configDir, &cfg_, &tracker_);
    // Строка меню программы пришла через UI Automation позже — заголовки заново (открытое меню не трогаем)
    provider_.setRefresh([this](HWND hwnd) {
        if (hwnd != menuWindow_ || menus_.tracking()) return;
        menuWindow_ = nullptr;
        updateAppMenus(GetForegroundWindow());
    });
    // Программы, которые отдают меню сами (Lumity), узнают по общей памяти, что строка меню здесь
    MenuProvider::startAppMenuHost(wnd_);
    provider_.setHost(wnd_, [this](const std::string& path, Json v) {
        cfg_.setUser(path, std::move(v));
        reloadConfig();
    });
    MenuPanel::Env menuEnv{&dev_, &cfg_, &glass_, [this] { requestFrame(); }};
    menus_.init(menuEnv);
    // Меню значка трея: наше закрылось — меню программы (спрятанное) тоже; другое меню на его месте — так же
    menus_.afterClose = [this] { trayMenuClosed(); };
    menus_.beforeOpen = [this] {
        if (!openingTrayMenu_) trayMenuClosed();
    };
    nativeMenus_.start(wnd_);
    // [M] rec20: меню у нижнего края встаёт над Dock (нижний контур в 7 pt над плашкой), а не на него; рабочую область
    // берём заново — Dock мог занять место после того, как запомнили монитор
    menus_.workArea = [this](const MonitorInfo& m) {
        RECT work = m.work;
        MONITORINFO mi{sizeof(mi)};
        if (m.handle && GetMonitorInfoW(m.handle, &mi)) work = mi.rcWork;
        RECT dock{};
        forDocks([&](Dock& d) {
            if (d.monitorHandle() == m.handle) dock = d.platterScreenRect();
        });
        if (!IsRectEmpty(&dock)) {
            const LONG gap = (LONG)std::lround(cfg_.theme().menu.dockGap * cfg_.scaleFor(m.scale));
            switch (dock_.edge()) {
            case DockEdge::Left: work.left = std::max<LONG>(work.left, dock.right + gap); break;
            case DockEdge::Right: work.right = std::min<LONG>(work.right, dock.left - gap); break;
            default:
                if (dock.top > work.top) work.bottom = std::min<LONG>(work.bottom, dock.top - gap);
                break;
            }
        }
        return work;
    };
    // Системные службы для Пункта управления и индикатора громкости
    audio_.start(wnd_);
    brightness_.start(wnd_);
    net_.start(wnd_);
    media_.start(wnd_);
    spectrum_.start(wnd_);
    GlassPopup::Env popupEnv{&dev_, &cfg_, &glass_, [this] { requestFrame(); }};
    popupEnv.relocate = [this](GlassPopup& p, HMONITOR h, std::optional<POINT> cursor) {
        if (displayUpdating_ || quitting_) return false;
        for (const MonitorInfo& m : monitors_)
            if (m.handle == h) {
                p.relocate(m, &p == &about_ ? deskBackdrop(m) : nullptr, cursor);
                return true;
            }
        return false;
    };
    cc_.init(popupEnv);
    // Пункт управления подбирали по несжатым снимкам Mac, пересчитывая наш кадр в профиль монитора, — значит, и на экране
    // он должен идти через этот пересчёт (render/ColorProfile.h), а фон под его стеклом — обратно в sRGB
    // (GlassPopup::inverseBackdrop); остальные окна оболочки подбирались без него
    cc_.colorManaged = true;
    search_.start(wnd_);
    syncAppStoreIcons();
    if (systemTouchAllowed()) clipboard_.start(wnd_);
    spotlight_.init(popupEnv);
    spotlight_.setServices(&search_, &icons_, systemTouchAllowed() ? &clipboard_ : nullptr, wnd_);
    spotlight_.onAction = [this](const std::string& a) { runSpotlightAction(a); };
    // «Действия»: включён ли переключатель Пункта управления (справа в строке — «Вкл.» / «Выкл.»)
    spotlight_.actionState = [this](const std::wstring& target) {
        if (target.rfind(L"control:", 0) != 0) return -1;
        const ControlInfo* info = controlInfo(narrow(target.substr(8)));
        if (!info || info->style != ControlStyle::Toggle) return -1;
        return controls_.isOn(info->id) ? 1 : 0;
    };
    // Меню «···» панели режима — наше стеклянное меню; открыто нажатием — отпускание на пункте выбирает его
    spotlight_.onMenu = [this](std::vector<MenuItem> items, POINT anchor, const MonitorInfo& monitor) {
        menus_.openAt(std::move(items), anchor, monitor, backdropFor(monitor.handle));
        POINT press;
        if (GetKeyState(VK_LBUTTON) < 0 && GetCursorPos(&press)) menus_.armPressRelease(press);
    };
    spotlight_.setUser = [this](const std::string& path, Json value) {
        if (!opts_.selfTestDir.empty()) return; // самопроверка user.json не трогает
        cfg_.setUser(path, std::move(value));
        reloadConfig();
    };
    spotlight_.setQuickKeys(cfg_.theme().spotlight.quickKeys);
    bindSearchTools();
    devices_.start(wnd_);
    stats_.start(wnd_);
    {
        Controls::Services cs;
        cs.audio = &audio_;
        cs.brightness = &brightness_;
        cs.net = &net_;
        cs.media = &media_;
        cs.devices = &devices_;
        cs.stats = &stats_;
        cs.tracker = &tracker_;
        cs.cfg = &cfg_;
        cs.appWindow = wnd_;
        cs.trackpadBattery = [this] { return std::pair{trackpadBattery_, trackpadCharging_}; };
        cs.setUser = [this](const std::string& path, Json value) {
            if (!opts_.selfTestDir.empty()) return; // самопроверка user.json не трогает
            cfg_.setUser(path, std::move(value));
            reloadConfig();
        };
        controls_.setServices(cs);
    }
    // Элементы Пункта управления — ещё и действия Spotlight («Тёмный режим», «Не беспокоить», «Секундомер»…), как
    // элементы управления у Mac: находятся поиском и лежат в «Действиях» разделами по программе. Совпавшие по названию
    // со своими действиями («Заблокировать экран», «Снимок экрана») не дублируются
    {
        std::vector<SearchItem> acts;
        std::vector<std::wstring> taken;
        for (const SearchItem& a : search_.browseActions(L"")) taken.push_back(a.title);
        for (const ControlInfo& c : controlCatalog()) {
            if ((c.style != ControlStyle::Button && c.style != ControlStyle::Toggle) || c.id == ControlId::Edit || c.id == ControlId::None) continue;
            if (std::find(taken.begin(), taken.end(), std::wstring(c.title)) != taken.end()) continue;
            SearchItem it;
            it.kind = SearchItem::Kind::Action;
            it.title = c.title;
            if (c.tileTitle) it.aliases.push_back(c.tileTitle);
            if (c.id==ControlId::Overview) {it.aliases.push_back(L"Обзор окон");it.aliases.push_back(L"Windows overview");}
            it.target = L"control:" + widen(c.key);
            it.symbol = c.symbol;
            it.detail = L"Действие";
            for (const ControlCategory& cat : controlCategories())
                if (std::string_view(cat.key) == c.category) {
                    it.subtitle = cat.title;
                    if (cat.apple) it.apple = widen(cat.apple);
                }
            acts.push_back(std::move(it));
        }
        search_.addActions(std::move(acts));
    }
    cc_.setServices({&audio_, &brightness_, &net_, &media_, &devices_, &icons_});
    cc_.setControls(&controls_);
    cc_.onHidden = [this] {
        setCcActive(hud_.isOpen());
        finishEditingControls(); // клик мимо Пункта управления и галереи — правка закончена
    };
    cc_.onEditControls = [this] { startEditingControls(); };
    cc_.onModulesChanged = [this](std::vector<ModuleSlot> slots) { saveModules(std::move(slots)); };
    cc_.onModuleMenu = [this](ControlId id, ControlSize size, POINT at) { showModuleMenu(id, size, at); };
    // Правый клик по рабочему столу — меню Finder (своё меню, свои потоки для Проводника)
    desktopMenu_.init(DesktopMenu::Env{wnd_, &menus_, [this](POINT p, MonitorInfo& m, Backdrop*& b) { return menuPlaceAt(p, m, b); },
                                       [this] { requestFrame(); }});
    desktopMenu_.onGetInfo = [this](const std::wstring& p) { showInfo(p); };
    desktopMenu_.onViewOptions = [this] {
        POINT c;
        GetCursorPos(&c);
        MenuBar* bar = barAt(c);
        if (!bar) return;
        const RECT& w = bar->monitor().work;
        viewOptions_.openNear(bar->monitor(), POINT{w.left + (w.right - w.left) / 2 - 190, w.top + 120});
        desktopMenu_.viewInfo([this](desk::ViewInfo vi) { viewOptions_.setInfo(vi); });
    };
    desktopMenu_.onQuickLook = [this](const std::vector<std::wstring>& items) {
        POINT c;
        GetCursorPos(&c);
        if (MenuBar* bar = barAt(c)) quickLook_.openFor(items, bar->monitor());
    };
    popupEnv_ = popupEnv;
    about_.init(popupEnv);
    about_.setAppWindow(wnd_);
    // Окно закрыли — захват рабочего стола для его фона больше не нужен (в составном режиме оболочки его и так держит
    // общий фон — там захваты чистит updateLayers)
    about_.onHidden = [this] {
        if (!capture::visible())
            if (HWND desk = FindWindowW(L"Progman", nullptr)) captures_.release(desk);
    };
    setAboutComputerHook([this] { showAbout(); });
    {
        AppExpose::Env ee;
        ee.dev = &dev_;
        ee.cfg = &cfg_;
        ee.captures = &captures_;
        ee.requestFrame = [this] { requestFrame(); };
        ee.minimizedPicture = [this](HWND w, ComPtr<ID3D11Texture2D>& tex, RECT& crop) {
            bool ok = false;
            forDocks([&](Dock& d) { ok = ok || d.minimizedPicture(w, tex, crop); });
            return ok;
        };
        // Открыто — стекло Dock видит только обои (окна под нами спрятаны), захваты окон программы держим
        ee.onOpenChanged = [this](bool) {
            if(!quitting_ && !sessionLocked_ && ready_ && !displayUpdating_) updateLayers();
        };
        ee.background = [this](const MonitorInfo& m, RECT& crop) -> ComPtr<ID3D11Texture2D> {
            Backdrop* desk = deskBackdrop(m);
            if (!desk) return nullptr;
            int region = -1;
            for (auto& [b, r] : exposeRegions_)
                if (b == desk) region = r;
            if (region < 0) {
                region = desk->addRegion([this] { expose_.backgroundChanged(); });
                exposeRegions_.emplace_back(desk, region);
            }
            const RECT full{0, 0, m.rect.right - m.rect.left, m.rect.bottom - m.rect.top};
            desk->setRegionRect(region, full); // зовут, только пока «Показать все окна» ждёт обои
            desk->update();
            crop = full;
            ComPtr<ID3D11Texture2D> tex = desk->regionTexture(region);
            if (tex) desk->setRegionRect(region, RECT{}); // снимок взят — область больше не нужна
            return tex;
        };
        expose_.init(std::move(ee));
        bindMission();
        bindBoard();
    }
    viewOptions_.init(popupEnv);
    viewOptions_.onSort = [this](desk::SortKey k) { desktopMenu_.setSort(k, true); };
    viewOptions_.onIconSize = [this](int px) { desktopMenu_.setIconSize(px); };
    viewOptions_.onSnap = [this](bool on) { desktopMenu_.setSnapToGrid(on); };
    viewOptions_.onIconsHidden = [this](bool hidden) { desktopMenu_.setIconsHidden(hidden); };
    viewOptions_.onPopupMenu = [this](std::vector<MenuItem> items, POINT at) {
        if (MenuBar* bar = barAt(at)) menus_.openAt(std::move(items), at, bar->monitor(), bar->backdrop());
    };
    quickLook_.init(popupEnv);
    quickLook_.setAppWindow(wnd_);
    // Меню Finder в строке меню открывают те же окна, что меню рабочего стола
    MenuProvider::FinderHooks fh;
    fh.getInfo = [this](const std::wstring& p) { showInfo(p); };
    fh.quickLook = [this](const std::vector<std::wstring>& items) { desktopMenu_.onQuickLook(items); };
    fh.viewOptions = [this] { desktopMenu_.onViewOptions(); };
    fh.cleanUp = [this] { desktopMenu_.cleanUp(); };
    provider_.setFinderHooks(std::move(fh));
    InputHooks::get().desktopBusy = [this] { return desktopMenu_.busy(); };
    InputHooks::get().setDesktopMenu(cfg_.theme().desktopMenu);
    applyWindowPrefs();
    gallery_.init(popupEnv);
    gallery_.setControls(&controls_);
    gallery_.artwork = [this] { return cc_.artwork(); };
    gallery_.onDone = [this] { finishEditingControls(); };
    gallery_.onHidden = [this] {
        finishEditingControls();
        updateStats();
    };
    gallery_.onAddMenu = [this](ControlId id, ControlSize size, POINT at) { showAddControlMenu(id, size, at); };
    gallery_.onDrag = [this](ControlGallery::Drag d, ControlId id, ControlSize size, POINT at) { galleryDrag(d, id, size, at); };
    // Галерея и Пункт управления в режиме правки — одно целое: клик по одному не закрывает другое
    gallery_.keepOpenAt = [this](POINT p) { return cc_.isOpen() && PtInRect(&cc_.contentRect(), p); };
    ghost_.init(popupEnv);
    ghost_.setControls(&controls_);
    ghost_.artwork = [this] { return cc_.artwork(); };
    // «Системные настройки» — отдельный процесс того же exe с теми же папками конфигурации и шейдеров:
    // ms-settings:… (меню, Пункт управления, Spotlight) открываются в нём
    {
        wchar_t exe[MAX_PATH * 2];
        GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
        std::wstring args = L"--app settings --config \"" + opts_.configDir + L"\"";
        if (!opts_.shaderDir.empty()) args += L" --shaders \"" + opts_.shaderDir + L"\"";
        setSettingsApp(exe, args);
    }
    stack_.init(popupEnv);
    preview_.init(popupEnv);
    preview_.setSources(&captures_, [this](HWND w, ComPtr<ID3D11Texture2D>& tex, RECT& crop) {
        bool ok = false;
        forDocks([&](Dock& d) { ok = ok || d.minimizedPicture(w, tex, crop); });
        return ok;
    });
    stack_.setIconLoader(&icons_);
    hud_.init(popupEnv);
    hud_.onHidden = [this] { setCcActive(cc_.isOpen()); };
    island_.init(popupEnv);
    island_.setServices(Island::Services{&media_, &spectrum_, &icons_, &notices_, &downloadWatch_, &privacyWatch_});
    island_.initShape(opts_.shaderDir, systemTouchAllowed() ? appDataDir() : std::wstring{});
    island_.onShelfPreview = [this](const std::wstring& path, const std::wstring& name,std::wstring note) {
        POINT c{};
        GetCursorPos(&c);
        if (MenuBar* bar = barAt(c)) quickLook_.openFor({path}, bar->monitor(), shelfops::convertible(path)?&icons_:nullptr, name,std::move(note));
    };
    island_.backdropFor = [this](HMONITOR monitor) { return backdropFor(monitor); };
    island_.onGapChanged = [this](HMONITOR monitor, float px) {
        for (auto& b : bars_)
            if (b->monitor().handle == monitor) b->setCenterGap(px);
    };
    island_.onOpenApp = [this](const std::wstring& appId) { openMediaApp(appId); };
    island_.onOpenNotice = [this](const Notice& n) { notices_.activate(n, cfg_.motion().island.notifyOpenWait); };
    island_.onReplyNotice = [this](const Notice& n, const std::wstring& text, uint32_t request) { return notices_.reply(n, text, request); };
    island_.onNoticeApp = [this](const std::wstring& aumid) {
        if (bannersOn_ && notices_.delivering() && !quitting_) sysover::suppressBannerFor(aumid);
    };
    island_.onOpenSettings = [this] { showSettings(L"island"); };
    island_.onAudioOutput = [this](POINT at) {
        // Плеер острова → вывод звука: меню «Звук» (как у значка строки меню) под кнопкой; остров остаётся раскрытым под ним
        MenuBar* bar = barAt(at);
        if (!bar) bar = primaryBar();
        if (!bar) return;
        if (cc_.isOpen()) cc_.hide(false);
        menus_.closeAll(false);
        hud_.hide(false);
        cc_.openMenu(ControlId::Sound, at, bar->monitor(), bar->backdrop());
        ccBar_ = bar;
        setCcActive(true);
    };
    island_.pumpFrame = [this] {
        // Внутри цикла перетаскивания Windows (файл с полки острова): кадр, если часы его ждут; сам в себя — никогда
        if (framePumping_ || WaitForSingleObject(clock_.tickEvent(), 0) != WAIT_OBJECT_0) return;
        framePumping_ = true;
        frame();
        dev_.flushCommit();
        framePumping_ = false;
    };
    island_.onMenu = [this](std::vector<MenuItem> items, POINT at) {
        const HMONITOR h = MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST);
        for (const MonitorInfo& m : monitors_)
            if (m.handle == h) menus_.openAt(std::move(items), at, m, backdropFor(h), MenuPlace::Below);
    };
    island_.cursorMonitor = [] {
        POINT c{};
        GetCursorPos(&c);
        return MonitorFromPoint(c, MONITOR_DEFAULTTOPRIMARY);
    };
    island_.monitorInfo = [this](HMONITOR h) {
        for (const MonitorInfo& m : monitors_)
            if (m.handle == h) return m;
        return MonitorInfo{};
    };
    // «Таймер» и «Секундомер» Пункта управления — страница таймера острова, а не «Часы» Windows
    controls_.intercept = [this](ControlId id) {
        if(id==ControlId::Overview) {toggleMission();return true;}
        const auto& t = cfg_.theme().island;
        if ((id == ControlId::Screenshot || id == ControlId::ScreenshotFull) && captureEnabled()) {
            // Снимок экрана — в острове; сначала уходит Пункт управления (на снимке его быть не должно)
            if (cc_.isOpen()) cc_.hide(false);
            beginCapture(id == ControlId::Screenshot ? 0 : 2, 300);
            return true;
        }
        if (!t.enabled || !t.timer || (id != ControlId::Timer && id != ControlId::Stopwatch)) return false;
        if (id == ControlId::Stopwatch) island_.openStopwatch(); // секундомер — сразу идёт (в выборе таймера iOS 27 его нет)
        else island_.openPage(Island::Page::Timer);
        return true;
    };
    // «Снимок экрана»: замёрзший экран и плашка «вживую» в острове (src/app/CaptureActions.cpp)
    captureOverlay_.init(CaptureOverlay::Env{&dev_, &cfg_, [this] { requestFrame(); }, [this] { island_.keepOnTop("capture"); },
                                             [this] { return island_.visualWindow(); }});
    captureOverlay_.onPick = [this](const CaptureOverlay::Pick& p) { capturePicked(p); };
    island_.onRecordStop = [this] { stopRecording(); };
    island_.onShotText = [this](const std::wstring& path) { shotText(path); };
    island_.onShotPin = [this](const std::wstring& path) {
        std::vector<uint8_t> px;
        UINT w = 0, h = 0;
        if (loadShot(path, px, w, h)) pinShot(std::move(px), w, h);
    };
    captureOverlay_.onColor = [this](const std::wstring& hex) { captureColor(hex); };
    // «Вживую»: разметка поменялась — плашке; клавиши, которые не взяла разметка; нажатие мимо окошка плашки — закрыть его
    captureOverlay_.onLiveChanged = [this] { liveState(); };
    captureOverlay_.onLiveKey = [this](UINT vk, bool ctrl, bool shift) { return liveKey(vk, ctrl, shift); };
    captureOverlay_.onLivePress = [this] { return island_.closeLivePopover(); };
    island_.onLiveAction = [this](Island::LiveAction act, int value) { liveAction(act, value); };
    syncIslandServices();
    // Переключатель программ (Alt+Tab ≈ Cmd+Tab): клавиши — из хука, программы и значки — из Dock
    switcher_.init(popupEnv);
    switcher_.onActivate = [this](const AppSwitcher::App& a) { activateSwitcherApp(a); };
    InputHooks::get().setAppSwitcher(cfg_.theme().appSwitcher.enabled);
    captures_.init(dev_, wnd_, kTimerCapturePrune);
    captures_.onStarted = [this] {
        for (auto& b : backdrops_) b->update();
        for (auto& [mon, b] : wallBackdrops_) b->update();
    };
    auto displays = enumerateMonitors();
    if (!validDisplays(displays)) {
        TLOG("app: no usable display at startup");
        return false;
    }
    createDisplays(std::move(displays));
    // Значки трея других приложений — в строку меню
    trayHost_.onChanged = [this] { trayLayoutChanged(); };
    trayHost_.onYielded = [this] { scheduleTrayResync(); };
    // Самопроверка не меняет user.json — закрепление живёт только в памяти
    trayPins_.load(&cfg_, opts_.selfTestDir.empty() && opts_.snapshotPath.empty());
    trayPopup_.init(popupEnv);
    trayPopup_.setSources(&trayHost_, &trayPins_);
    // Ctrl+клик (⌘ на Mac): из полосы — в строку меню, из строки меню — в полосу; и переключатели в настройках
    trayPopup_.onPin = [this](const TrayIcon& icon) {
        trayPins_.setPinned(icon, true);
        trayLayoutChanged();
    };
    trayPopup_.onTrayPress = [this](const TrayIcon& icon, bool right, RECT cell) { trayPress(nullptr, true, icon, right, cell); };
    trayPopup_.onTrayRelease = [this](const TrayIcon& icon, bool right) { trayRelease(icon, right); };
    trayPopup_.onHidden = [this] {
        trayPopup_.holdForMenu(false);
        // Полоса закрылась — меню её значка вместе с ней, а не висит одно
        if (trayMenu_.inPopup && trayMenu_.shown && menus_.tracking()) menus_.closeAll(true);
        for (auto& b : bars_) b->setStatusActive(MenuBar::Status::TrayMore, false);
    };
    // Щелчок в меню программы, открытом правым щелчком по её значку в полосе, — не «мимо»: полоса остаётся
    trayPopup_.keepOpenAt = [this](POINT pt) {
        HWND w = WindowFromPoint(pt);
        HWND root = w ? GetAncestor(w, GA_ROOT) : nullptr;
        return root && trayPopup_.keepOpenFor(root);
    };
    {
        const MonitorInfo pm = primaryDisplay(monitors_);
        RECT bar{pm.rect.left, pm.rect.top, pm.rect.right, pm.rect.top + (LONG)std::round(cfg_.theme().menuBar.height * cfg_.scaleFor(pm.scale))};
        if (!trayHost_.start(bar)) TLOG("app: tray host failed");
    }

    dockMonitor_ = primaryDisplay(monitors_);
    Dock::Env env = dockEnv(&dock_);
    env.backdrop = backdropFor(dockMonitor_.handle);
    dock_.create(env, dockMonitor_);
    syncExtraDocks();
    tracker_.onHidden = [this](HWND h) {
        if (quitting_ || sessionLocked_ || expose_.isOpen() || mission_.isOpen() || displayUpdating_ || !ready_ || !capture::visible() || IsIconic(h) || IsWindowVisible(h)) return;
        bool busy=false;
        forDocks([&](Dock& d){busy |= d.isHidden(h) || d.minimizeWaiting()==h || d.genieBusy(h);});
        if (!busy && transition_.hidden(h)) TLOG("window transition: %p already hidden, restored last frame (style=%s)",
            (void*)h,cfg_.motion().windowTransition.closeStyle.c_str());
    };
    tracker_.onChanged = [this] {
        if (displayUpdating_) return;
        mission_.changed();
        forDocks([](Dock& d) { d.onWindowsChanged(); });
        adoptMinimized();
        if (switcher_.choosing()) switcher_.refresh(switcherApps(switcherMonitor_)); // Q закрыл программу — её значок уходит
        if (menuWindow_ && !IsWindow(menuWindow_)) updateAppMenus(GetForegroundWindow());
        // «Погружение» — раньше фона: строка, которая уходит с окна, гаснет с его последним кадром (MenuBar::setImmersive)
        updateImmersive();
        updateLayers();
    };
    tracker_.onMoved = [this] {
        if (displayUpdating_) return;
        mission_.changed();
        // Части — по времени: медленное срабатывание (Win+D вернул много окон — 133 мс) пишется в журнал с разбивкой
        LARGE_INTEGER t0{}, t1{}, t2{}, t3{}, f{};
        QueryPerformanceCounter(&t0);
        updateImmersive(); // развернули, вернули, сдвинули к верху экрана
        QueryPerformanceCounter(&t1);
        updateLayers();
        QueryPerformanceCounter(&t2);
        forDocks([](Dock& d) {
            d.preparedMoved();
            d.armedMoved();
        });
        QueryPerformanceCounter(&t3);
        QueryPerformanceFrequency(&f);
        const double ms = 1000.0 / (double)f.QuadPart;
        if ((double)(t3.QuadPart - t0.QuadPart) * ms > 15)
            TLOG("windows moved: slow %.1f ms (immersive %.1f, layers %.1f, docks %.1f)", (double)(t3.QuadPart - t0.QuadPart) * ms,
                 (double)(t1.QuadPart - t0.QuadPart) * ms, (double)(t2.QuadPart - t1.QuadPart) * ms, (double)(t3.QuadPart - t2.QuadPart) * ms);
        if (!extraDocks_.empty()) armActive(GetForegroundWindow()); // окно перенесли на другой монитор — наготове у его Dock
        // Окно отпустили: если его прилепят к краю — анимирует Windows, ещё немного
        if (movingArmed_ && !tracker_.movingWindow()) {
            movingArmed_ = false;
            dockFor(GetForegroundWindow()).suspendArm(GetForegroundWindow(), kWindowsAnimateMs);
        }
    };
    tracker_.onMoveStart = [this](HWND h) {
        requestFrame(); // дальше — каждый кадр, см. trackLiveMove
        // Окно тащат: прилепить к краю и развернуть у верха экрана — анимации Windows, пусть играют
        dockFor(h).suspendArm(h, 60000);
        movingArmed_ = dockFor(h).armSuspended();
    };
    updateLayers(); // слои фона и захват активного окна — сразу, а не с первого события окон
    tracker_.onFlash = [this](HWND h) { forDocks([h](Dock& d) { d.onFlash(h); }); };
    // Сворачивание окон «в Dock»: куда Windows анимирует окно, и миниатюра свёрнутого окна
    tracker_.onMinRect = [this](HWND h, RECT& rc) { return dockFor(h).onMinRect(h, rc); }; // Dock монитора окна
    tracker_.onMinimizeStart = [this](HWND h) {
        if (dockFor(h).onMinimizeStart(h)) learnMinimizeButton(h); // свернули без предупреждения — может, кнопкой программы
    };
    // Сворачиваем сами («Скрыть», переключатель, меню программы): анимацию Windows — выключить заранее, «Джинн» свой
    setBeforeMinimize([this](HWND h) { prepareMinimize(h, 600); });
    // Разворачиваем сами (миниатюра в Dock, переключатель, значок программы): обратный «Джинн» из Dock
    setRestoreHook([this](HWND h) { return dockFor(h).restoreWithGenie(h); });
    // «Скрыть» и «Показать все» (Dock, меню программы, переключатель) — Dock: без миниатюр, вернуть щелчком по значку
    setHideHooks([this](const std::vector<HWND>& w) { dock_.hideWindows(w); }, [this] { dock_.showAllHidden(); });
    tracker_.onLanguage = [this] {
        if (cfg_.theme().menuBar.showKeyboardLayout) SetTimer(wnd_, kTimerLayoutLabel, 40, nullptr);
    };
    tracker_.onForeground = [this](HWND h) {
        if (displayUpdating_) return;
        board_.wake();
        refreshKeyboardLayout();
        // Dock и строка меню — наверху слоя «поверх всех»: опустил ли их кто-то под обычные окна (keepTopmost)
        forDocks([](Dock& d) { d.keepOnTop(); });
        for (auto& b : bars_)
            if (keepTopmost(b->window())) TLOG("menubar: was under ordinary windows - back on top");
        // Порядок программ в переключателе: когда окно (или рабочий стол — это Finder) стало активным
        if (h) {
            if (isDesktopWindow(h)) {
                desktopAt_ = ++activeTick_;
            } else {
                activeAt_[h] = ++activeTick_;
                if (HWND root = GetAncestor(h, GA_ROOTOWNER); root && root != h) activeAt_[root] = activeTick_;
            }
            if (activeAt_.size() > 512) std::erase_if(activeAt_, [](const auto& p) { return !IsWindow(p.first); });
        }
        AppBar::recheckFullscreen(); // Windows всё ещё говорит «полноэкранная программа» — а она ли сейчас наверху
        forDocks([h](Dock& d) { d.onForeground(h); });
        armActive(h); // анимации Windows у активного окна — выключены заранее: «Джинн» без «призрака»
        updateAppMenus(h);
        updateImmersive();
        updateLayers();
        // Программа из окна трея открыла своё окно или меню (или пользователь ушёл в другое окно) — окно трея закрываем
        // Меню значка, открытое правым щелчком в окне трея, его не закрывает (keepOpenFor)
        if (trayPopup_.isOpen() && !trayPopup_.keepOpenFor(h) && !trayPopup_.keepOpenFor(GetForegroundWindow())) {
            wchar_t cls[64] = L"";
            if (h) GetClassNameW(h, cls, 64);
            TLOG("tray: bar closes - active window [%s]", narrow(cls).c_str());
            trayPopup_.hide();
        }
        trayCheck();
    };
    updateAppMenus(GetForegroundWindow());

    tray_.create(wnd_);
    RegisterHotKey(wnd_, kHotkeyQuit, MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_NOREPEAT, 'Q');
    RegisterHotKey(wnd_, kHotkeyRestart, MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_NOREPEAT, 'R');
    registerSpotlightHotkey();
    // Всё создано — уведомления о смене экранов и настроек дальше обрабатываем; смену мониторов, пропущенную
    // во время запуска, догоняем сразу
    ready_ = true;
    checkMonitors();
    syncBoard();
    watchFiles();
    if (!opts_.snapshotPath.empty()) SetTimer(wnd_, kTimerSnapshot, 3000, nullptr);
    if (opts_.islandDemo) {
        SetTimer(wnd_, kTimerSnapshot, 1500, nullptr); // пример в остров — как перед снимком, но без снимка
        SetTimer(wnd_, kTimerDemoQuit, (UINT)opts_.demoSeconds * 1000, nullptr);
        InputHooks::get().setIslandInjected(true);
    }
    if (!opts_.selfTestDir.empty()) startSelfTest();
    else if (!opts_.genieLabDir.empty()) startGenieLab();
    // Крючок сворачивания — в программы пользователя (проверки свои окна ставят на крючок сами). Живая проверка острова
    // (--island-demo) — без него: сборка из другой папки просила бы Windows заново создать задание администратора (окно UAC)
    else if (opts_.snapshotPath.empty() && !opts_.islandDemo) gate_.startHosts();
    // Автозапуск со старым путём: папку программы перенесли или переименовали — в Run и в задаче остался путь, которого
    // больше нет, при входе в Windows ничего не стартовало, а переключатель показывал «включено». Чинится здесь, в фоне
    // (чтение задачи — COM, запись — schtasks, до секунд), и только в обычной работе: проверки, снимки и лаборатория
    // автозапуск не трогают. Записанная программа на месте — repairAutostart ничего не меняет
    if (systemTouchAllowed() && opts_.genieLabDir.empty() && !opts_.noUser)
        std::thread([cmd = autostartCommand()] { repairAutostart(cmd); }).detach();
    TLOG("app: started on %s, %d Hz, scale %.2f, %zu monitors", narrow(dockMonitor_.device).c_str(), dockMonitor_.refreshHz,
         dockMonitor_.scale, monitors_.size());
    return true;
}

// Spotlight — Alt+Пробел (Cmd+Пробел на Mac); сочетание — theme.json → spotlight.hotkey. Занято другой программой (Raycast,
// PowerToys Run) — не отбираем, берём запасное и пробуем своё снова, пока не освободится: при входе в Windows такие
// программы бывают запущены на секунды (Raycast — 3 с после старта; пользователь: «после перезагрузки перестал вызываться»)
void App::registerSpotlightHotkey() {
    UnregisterHotKey(wnd_, kHotkeySpotlight);
    UnregisterHotKey(wnd_, kHotkeySpotlightAlt);
    KillTimer(wnd_, kTimerHotkeyRetry);
    spotlightHotkey_ = cfg_.theme().spotlightHotkey;
    if (retrySpotlightHotkey()) return;
    for (const wchar_t* combo : {L"Ctrl+Alt+Space", L"Alt+Shift+Space", L"Ctrl+Shift+Space"}) {
        if (combo == spotlightHotkey_) continue;
        KeyCombo k = parseKeys(combo);
        UINT mods = (k.ctrl ? MOD_CONTROL : 0) | (k.alt ? MOD_ALT : 0) | (k.shift ? MOD_SHIFT : 0) | (k.win ? MOD_WIN : 0) | MOD_NOREPEAT;
        if (k.valid() && RegisterHotKey(wnd_, kHotkeySpotlightAlt, mods, k.vk)) {
            TLOG("app: spotlight hotkey %s for now", narrow(combo).c_str());
            break;
        }
    }
}

bool App::retrySpotlightHotkey() {
    KeyCombo k = parseKeys(spotlightHotkey_);
    UINT mods = (k.ctrl ? MOD_CONTROL : 0) | (k.alt ? MOD_ALT : 0) | (k.shift ? MOD_SHIFT : 0) | (k.win ? MOD_WIN : 0) | MOD_NOREPEAT;
    if (k.valid() && RegisterHotKey(wnd_, kHotkeySpotlight, mods, k.vk)) {
        const bool wasBusy = KillTimer(wnd_, kTimerHotkeyRetry);
        UnregisterHotKey(wnd_, kHotkeySpotlightAlt);
        TLOG("app: spotlight hotkey %s%s", narrow(spotlightHotkey_).c_str(), wasBusy ? " (free now)" : "");
        return true;
    }
    if (!k.valid()) return false;
    // Первый раз — в журнал; дальше молча, раз в 3 с (одна попытка — микросекунды)
    if (!KillTimer(wnd_, kTimerHotkeyRetry)) TLOG("app: spotlight hotkey %s busy — trying again every 3 s", narrow(spotlightHotkey_).c_str());
    SetTimer(wnd_, kTimerHotkeyRetry, 3000, nullptr);
    return false;
}

void App::watchFiles() {
    if (configWatch_ != INVALID_HANDLE_VALUE) FindCloseChangeNotification(configWatch_);
    if (shaderWatch_ != INVALID_HANDLE_VALUE) FindCloseChangeNotification(shaderWatch_);
    if (userWatch_ != INVALID_HANDLE_VALUE) FindCloseChangeNotification(userWatch_);
    userWatch_ = INVALID_HANDLE_VALUE;
    // С подпапками — профили меню лежат в config\menus
    configWatch_ = FindFirstChangeNotificationW(opts_.configDir.c_str(), TRUE, FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME);
    shaderWatch_ = INVALID_HANDLE_VALUE;
    // user.json записывается атомарной заменой. Нет наблюдения за каждой строкой логов.
    if (!opts_.noUser && systemTouchAllowed())
        userWatch_ = FindFirstChangeNotificationW(appDataDir().c_str(),FALSE,FILE_NOTIFY_CHANGE_FILE_NAME);
    if (!opts_.shaderDir.empty())
        shaderWatch_ = FindFirstChangeNotificationW(opts_.shaderDir.c_str(), FALSE, FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME);
}

// Значки из App Store (platform/AppStoreIcons): включили — поиск в фоне для программ без значка Apple, выключили — стоп.
// В самопроверке и снимках — нет: они не ходят в сеть
void App::syncAppStoreIcons() {
    if (cfg_.theme().appStoreIcons && opts_.selfTestDir.empty() && opts_.snapshotPath.empty()) appstore::start(wnd_, WM_APP_APPLEICONS);
    else appstore::stop();
}

void App::shutdown() {
    // Выход по просьбе пользователя («Выйти», Ctrl+Alt+Shift+Q; не «Перезапустить» и не потеря видеоустройства — там
    // exitCode_ свой и новый запуск нужен): отметка для сторожа (quitMarkName, main.cpp → waitChild). Ниже останавливаются
    // десятки потоков; застрял один (Проводник не отвечает) — через 8 с сторож завершал процесс как зависший и запускал
    // оболочку заново, хотя её закрывали. С отметкой он завершает и возвращает всё, но не запускает. Дескриптор не
    // закрываем: событие живёт до конца процесса
    if (exitCode_ == 0) CreateEventW(nullptr, TRUE, TRUE, quitMarkName(GetCurrentProcessId()).c_str());
    quitting_ = true; // остров больше не выключает баннеры Windows (syncIslandServices из вложенной очереди сообщений)
    // Смена экранов и настроек во время выхода — не наша забота: вложенный WM_SETTINGCHANGE (его шлёт Проводник прямо
    // внутри возврата панели задач ниже) пересоздавал бы строки меню и сверял резервы места уходящих окон
    ready_ = false;
    board_.stop();boardPending_.clear();
    UnregisterHotKey(wnd_, kHotkeyQuit);
    UnregisterHotKey(wnd_, kHotkeyRestart);
    UnregisterHotKey(wnd_, kHotkeySpotlight);
    UnregisterHotKey(wnd_, kHotkeySpotlightAlt);
    if (explorerShowHook_) UnhookWinEvent(explorerShowHook_);
    explorerShowHook_ = nullptr;
    g_taskbar = nullptr;
    g_appWnd = nullptr;
    // Панель задач и то, что остров менял в Windows, — сразу, до остановки потоков: раньше возврат стоял почти в конце, и
    // зависшая остановка (join без таймаута) оставляла пользователя без панели задач, пока процесс не завершит сторож.
    // Порядок прежний: сначала уходит наше окно трея (класс Shell_TrayWnd) — пока оно есть и первое, сообщения панели
    // (ABM_SETSTATE) и поиск окна панели находят его, а не окно Проводника, и trayCheck опускал бы окно Проводника вниз.
    // Рассылку TaskbarCreated, которую делает stop (программам — вернуть значки Проводнику), наше окно получает сразу же,
    // внутри вызова: при выходе её не разбираем (значок оболочки, сверка резервов уходящих окон, вызовы в Проводник)
    taskbarCreatedMsg_ = 0;
    trayHost_.stop();
    taskbar_.restore();
    if (bannersOn_) sysover::restoreBanners();
    bannersOn_ = false;
    menus_.destroy();
    nativeMenus_.stop();
    jumplist::shutdown();
    editingControls_ = false;
    gallery_.destroy();
    ghost_.destroy();
    dim_.destroy();
    cc_.destroy();
    hud_.destroy();
    cancelCapture();
    if (captureState_==CaptureState::Recording) stopRecording();
    if (recorder_.busy()) {
        recorder_.finish(4000); // запись при выходе — дописывается, не пропадает (деструктор отменил бы недописанную)
    }
    freezeJobs_.close();
    shotWrites_.wait(std::chrono::milliseconds(1500));
    shotWrites_.close();
    recentWrites_.waitIdle(std::chrono::milliseconds(350));
    recentWrites_.close();
    captureOverlay_.destroy();
    for (auto& p : pins_) p->destroy();
    pins_.clear();
    InputHooks::get().setCaptureKeys(false);
    island_.shutdown();
    island_.destroy();
    // Баннеры уведомлений, которые остров выключал, уже возвращены в начале; хук клавиш уходит вместе с InputHooks
    switcher_.destroy();
    KillTimer(wnd_,kTimerSearchPower);
    searchPower_.cancel();
    spotlight_.stopTools();
    spotlight_.destroy();
    clipboard_.stop();
    search_.stop();
    appstore::stop();
    devices_.stop();
    stats_.stop();
    stack_.destroy();
    preview_.destroy();
    trayPopup_.destroy();
    for (auto& w : infos_) w->destroy();
    setAboutComputerHook(nullptr);
    about_.destroy();
    transition_.destroy();
    mission_.reset();
    expose_.destroy();
    infos_.clear();
    viewOptions_.destroy();
    quickLook_.stopJobs();
    quickLook_.destroy();
    InputHooks::get().setDesktopMenu(false);
    InputHooks::get().setHotCorners(0);
    InputHooks::get().setTitleDoubleClick(false);
    InputHooks::get().setWallpaperClick(false);
    InputHooks::get().setMinimizeWatch(false);
    setBeforeMinimize(nullptr);
    setRestoreHook(nullptr);
    setHideHooks(nullptr, nullptr);
    winanim::releaseAll(); // общая анимация сворачивания Windows — как была
    InputHooks::get().setShortcuts({});
    InputHooks::get().stop();
    desktopMenu_.shutdown();
    uiamenu::Reader::get().stop();
    finder::stop();
    spectrum_.stop();
    notices_.stop();
    downloadWatch_.stop();
    steamTransfers_.stop();
    privacyWatch_.stop();
    media_.stop();
    net_.stop();
    brightness_.stop();
    audio_.stop();
    captures_.stopAll();
    retop(true); // окна «поверх всех», опущенные на время «Джинна», — обратно
    if (wnd_) RemovePropW(wnd_,MotionStatus::name);
    gate_.destroy();
    destroyDisplays();
    for (auto& d : extraDocks_) d->destroy();
    extraDocks_.clear();
    dock_.destroy();
    backdrops_.clear();
    tray_.destroy();
    tracker_.stop();
    memory_.stop();
    clock_.stop();
    icons_.stop();
    if (configWatch_ != INVALID_HANDLE_VALUE) FindCloseChangeNotification(configWatch_);
    if (shaderWatch_ != INVALID_HANDLE_VALUE) FindCloseChangeNotification(shaderWatch_);
    if (userWatch_ != INVALID_HANDLE_VALUE) FindCloseChangeNotification(userWatch_);
    userWatch_ = INVALID_HANDLE_VALUE;
    configWatch_ = shaderWatch_ = INVALID_HANDLE_VALUE;
    if (wnd_) WTSUnRegisterSessionNotification(wnd_); // до уничтожения окна (так требует Windows)
    if (wnd_) DestroyWindow(wnd_);
    wnd_ = nullptr;
    TLOG("app: shutdown complete");
}

// ───────────────────────────── кадр ─────────────────────────────

void App::setSessionLocked(bool locked) {
    if (locked==sessionLocked_) return;
    sessionLocked_=locked;
    transition_.cancel();
    captures_.suspend(locked);
    if (!ready_ || quitting_) return;
    if (locked) {
        board_.stop();boardPending_.clear();
        island_.shelfLocked();
        if (spotlight_.isOpen()) spotlight_.hide(false);
        spotlight_.clearPrivate();
        mission_.reset();
        missionSave_.clear();missionUndo_.clear();missionDisplays_=0;
        expose_.reset();
        searchTarget_=nullptr;searchOrder_=0;searchPid_=0;
        KillTimer(wnd_,kTimerSearchPower);searchPower_.cancel();
        clipboard_.discard();
        clipboardWrite_.reset();
        if (captureState_==CaptureState::Freezing) cancelCapture();
        if (captureState_==CaptureState::Recording) stopRecording();
        for (auto& b:backdrops_) if (!b->wallpaperMode() && !b->compositeMode()) b->stop();
        armActive(nullptr);
        forDocks([](Dock& d) { d.releaseFrameCache(); });
        trimIdle_=true;
        requestFrame(); // drain any active minimization before pausing
    } else {
        for (size_t i=0;i<backdrops_.size() && i<monitors_.size();++i) {
            auto& b=backdrops_[i];
            if (!b->wallpaperMode() && !b->compositeMode() && !b->active())
                b->start(dev_,monitors_[i].handle,wnd_,WPARAM(i),monitors_[i].primary?0:100);
        }
        trimIdle_=false;
        syncBoard();
        armActive(GetForegroundWindow());
        updateLayers();
        requestFrame();
    }
    syncIslandServices();
}

void App::requestFrame() {
    if (sessionLocked_ && !trimIdle_) return;
    if (!clock_.running()) QueryPerformanceCounter(&lastTick_); // после простоя dt считаем с этого момента
    clock_.setRunning(true);
}

void App::frame() {
    if (displayUpdating_) return;
    if (sessionLocked_) {
        bool running=false;
        forDocks([&](Dock& d){running|=d.genieActive();});
        if (!running) {
            clock_.setRunning(false);
            return;
        }
    }
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const double gap = seconds(lastTick_, now, freq_);
    double dt = std::clamp(gap, 0.0, 0.05);
    // Вход в режим правки и выход из него: поток занят (первый кадр галереи, смена фокуса), а анимации только что начались.
    // Отсчёт — от первого свободного кадра: первый шаг в 50 мс проглатывал половину пути, и галерея разом теряла половину
    // яркости (самопроверка cc-edit, по кадрам экрана)
    if (softFrames_ > 0) {
        --softFrames_;
        dt = std::min(dt, 1.0 / 240);
    }
    lastTick_ = now;
    // [M] Пользователь: «иногда сворачивание чуть подлагивает». Провал — промежуток больше 2.5 кадров экрана, пока играет
    // «Джинн»: в журнал — чем был занят поток (сообщение между кадрами или сам прошлый кадр)
    {
        bool genie = false;
        forDocks([&genie](Dock& d) { genie |= d.genieActive(); });
        if (genie && !genieWas_) {
            hitchLogs_ = 0;
            genieFrames_ = 0;
            genieTime_ = 0;
            genieWorst_ = 0;
        }
        if (genie && genieWas_) {
            ++genieFrames_;
            genieTime_ += gap;
            genieWorst_ = std::max(genieWorst_, gap);
        }
        if (!genie && genieWas_ && genieFrames_ > 0)
            TLOG("genie: %d frames in %.0f ms (%.0f per second), longest gap %.1f ms", genieFrames_, genieTime_ * 1000.0,
                 genieFrames_ / std::max(genieTime_, 0.001), genieWorst_ * 1000.0);
        if (genie && genieWas_) {
            static double period = 0;
            if (period <= 0) {
                DWM_TIMING_INFO ti{sizeof(ti)};
                period = SUCCEEDED(DwmGetCompositionTimingInfo(nullptr, &ti)) && ti.qpcRefreshPeriod
                             ? (double)ti.qpcRefreshPeriod / (double)freq_.QuadPart
                             : 1.0 / 60;
            }
            if (gap > period * 2.5 && hitchLogs_ < 8) {
                ++hitchLogs_;
                wchar_t cls[64] = L"";
                if (slowest_.hwnd) GetClassNameW(slowest_.hwnd, cls, 64);
                TLOG("hitch: %.1f ms between frames during the genie (frame %.1f ms): last frame's work %.1f ms (longest: %s %.1f ms), slowest message 0x%X wp %llu [%s] %.1f ms; "
                     "in PeekMessage (sent messages, events) %.1f ms",
                     gap * 1000.0, period * 1000.0, lastWork_, lastSlowPart_.name, lastSlowPart_.ms, slowest_.msg, (unsigned long long)slowest_.wp,
                     narrow(cls).c_str(), slowest_.ms, peekMs_);
            }
        }
        genieWas_ = genie;
        slowest_ = SlowMessage{};
        peekMs_ = 0;
    }

    ++g_stats.ticks;
    maybeLogStats(cfg_.theme().statsLog);
    bool anim = trackLiveMove(); // до Dock: в этом же кадре он нарисует уже новое место окна
    // Части кадра по времени — для строки о провале (самая долгая)
    LARGE_INTEGER mark = now;
    auto part = [this, &mark](const char* name) {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        if (const double ms = seconds(mark, t, freq_) * 1000.0; ms > slowPart_.ms) slowPart_ = SlowPart{ms, name};
        mark = t;
    };
    slowPart_ = SlowPart{};
    part("start");
    forDocks([&anim, dt](Dock& d) { anim |= d.tick(dt); anim |= d.tickTheme(dt); });
    part("dock tick");
    for (auto& b : bars_) { anim |= b->tick(dt); anim |= b->tickTheme(dt); }
    part("menu bar tick");
    updateDockEdges();
    // Хук верхнего края — только пока какая-то строка меню спрятана автоскрытием
    {
        bool edge = false;
        for (auto& b : bars_) edge |= b->autohideWanted();
        InputHooks::get().setTopEdge(edge);
    }
    anim |= menus_.tick(dt);
    anim |= cc_.tick(dt);
    anim |= gallery_.tick(dt);
    anim |= ghost_.tick(dt);
    anim |= hud_.tick(dt);
    if (MenuBar* bar = barFor(island_.monitorHandle())) island_.setSuppressed(!bar->barShown()); // строка меню уехала — вырез с ней
    anim |= island_.tick(dt);
    anim |= island_.shelfPadTick(dt);
    anim |= switcher_.tick(dt);
    anim |= spotlight_.tick(dt);
    anim |= stack_.tick(dt);
    anim |= preview_.tick(dt);
    anim |= trayPopup_.tick(dt);
    for (auto& w : infos_) anim |= w->tick(dt);
    for (auto& w : pins_) {
        anim |= w->tick(dt);
        w->releaseIfClosed();
    }
    anim |= viewOptions_.tick(dt);
    anim |= about_.tick(dt);
    anim |= quickLook_.tick(dt);
    quickLook_.releaseIfClosed();
    anim |= transition_.tick();
    anim |= expose_.tick(dt);
    anim |= mission_.tick(dt);
    anim |= captureOverlay_.tick(dt);
    // Режим правки Пункта управления: экран темнеет вместе с появлением пустых ячеек, над затемнением — только
    // Пункт управления, галерея и элемент «в руке»
    dim_.set(cc_.editDim(), [this] {
        gallery_.raise();
        cc_.raise();
        ghost_.raise();
    });

    part("other ticks");
    dock_.render(cfg_.theme().fpsOverlay ? fpsText_ : std::wstring{});
    part("dock render");
    for (auto& d : extraDocks_) d->render({});
    part("other docks render");
    for (auto& b : bars_) b->render();
    part("menu bars render");
    menus_.render();
    cc_.render();
    gallery_.render();
    ghost_.render();
    hud_.render();
    island_.render();
    island_.renderShelfPad();
    switcher_.render();
    spotlight_.render();
    stack_.render();
    preview_.render();
    trayPopup_.render();
    for (auto& w : infos_) w->render();
    for (auto& w : pins_) w->render();
    viewOptions_.render();
    about_.render();
    quickLook_.render();
    transition_.render();
    expose_.render();
    mission_.render();
    captureOverlay_.render();

    part("other renders");
    LARGE_INTEGER end;
    QueryPerformanceCounter(&end);
    lastWork_ = seconds(now, end, freq_) * 1000.0;
    lastSlowPart_ = slowPart_;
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
    bool pending = std::any_of(extraDocks_.begin(), extraDocks_.end(), [](auto& d) { return d->needsRender(); }) || dock_.needsRender() || menus_.needsRender() || cc_.needsRender() || hud_.needsRender() || island_.needsRender() || spotlight_.needsRender() ||
                   switcher_.needsRender() ||
                   stack_.needsRender() || preview_.needsRender() || trayPopup_.needsRender() || gallery_.needsRender() || ghost_.needsRender() ||
                   viewOptions_.needsRender() || quickLook_.needsRender() || about_.needsRender() || expose_.needsRender() || mission_.needsRender() ||
                   captureOverlay_.needsRender();
    for (auto& w : infos_) pending |= w->needsRender();
    for (auto& w : pins_) pending |= w->needsRender();
    for (auto& b : bars_) pending |= b->needsRender();
    // FPS-оверлей держит часы запущенными — иначе в простое кадров нет вовсе
    if (!anim && !pending && !cfg_.theme().fpsOverlay) clock_.setRunning(false);
    if (cfg_.theme().fpsOverlay) dock_.invalidate(); // замер: рисуем каждый кадр композитора
}

void App::appearanceChanged(bool wasDark) {
    const auto& mo=cfg_.motion();
    if (wasDark==cfg_.isDark() || sessionLocked_ || !mo.effects.theme || memory_.constrained() ||
        !windowMotionAllowed(mo.windowTransition.respectWindows)) return;
    const double duration=mo.effects.themeDuration;
    forDocks([duration](Dock& d){d.themeChanged(duration);});
    for (auto& b:bars_) b->themeChanged(duration);
    cc_.themeChanged(duration);
    spotlight_.themeChanged(duration);
    stack_.themeChanged(duration);
    gallery_.themeChanged(duration);
    requestFrame();
}

void App::reloadConfig() {
    const bool wasDark=cfg_.isDark();
    const bool wasVisible = capture::visible();
    const bool allBars = cfg_.theme().menuBar.allMonitors;
    auto oldMotion=cfg_.motion().windowTransition;
    cfg_.load(opts_.configDir);
    appearanceChanged(wasDark);
    const auto& motion=cfg_.motion().windowTransition;
    if (oldMotion.openStyle!=motion.openStyle || oldMotion.resizeStyle!=motion.resizeStyle ||
        oldMotion.closeStyle!=motion.closeStyle || oldMotion.enabled!=motion.enabled ||
        oldMotion.respectWindows!=motion.respectWindows || oldMotion.closeDuration!=motion.closeDuration) {
        transition_.cancel();
        publishMotion(CloseResult::Ready);
    }
    appleicons::load(opts_.configDir); // заново — только если выгрузка или таблица соответствий поменялись
    appcategories::load(opts_.configDir);
    applyAppleIconSettings(cfg_);
    syncAppStoreIcons();
    design().reload();
    island_.configChanged();
    syncIslandServices();
    uisound::setEnabled(cfg_.theme().uiSounds, cfg_.theme().volumeFeedback);
    if (cfg_.theme().captureVisible != wasVisible) {
        transition_.cancel();
        // Видимость на скриншотах сменилась — меняем и окна, и источник фона для стекла
        capture::setVisible(cfg_.theme().captureVisible);
        scheduleMonitorCheck(true);
        captures_.requestPrune();
    }
    if (allBars != cfg_.theme().menuBar.allMonitors || (!cfg_.theme().dock.followCursor && !dockMonitor_.primary))
        scheduleMonitorCheck(true);
    FILETIME t = fileWriteTime(glass_.shaderPath());
    if (CompareFileTime(&t, &shaderTime_) != 0) {
        shaderTime_ = t;
        glass_.reloadShader();
        island_.reloadShader();
    }
    menus_.closeAll(false);
    provider_.load(opts_.configDir, &cfg_, &tracker_);
    dock_.applyConfig();
    syncExtraDocks(); // «Dock на всех мониторах» включили или выключили
    for (auto& d : extraDocks_) d->applyConfig();
    for (auto& b : bars_) b->applyConfig();
    refreshKeyboardLayout(true);
    cc_.layoutChanged(); // набор модулей могли сменить (настройки, user.json)
    spotlight_.syncTools();
    mission_.refreshPreferences();
    syncBoard();
    spotlight_.setQuickKeys(cfg_.theme().spotlight.quickKeys); // быстрые клавиши действий (могли поменять в user.json)
    gallery_.refresh();
    InputHooks::get().setDesktopMenu(cfg_.theme().desktopMenu);
    InputHooks::get().setAppSwitcher(cfg_.theme().appSwitcher.enabled);
    if (!cfg_.theme().appSwitcher.enabled) switcher_.finish(false);
    applyWindowPrefs();
    if (cfg_.theme().spotlightHotkey != spotlightHotkey_) registerSpotlightHotkey(); // сменили в настройках
    menuWindow_ = nullptr;
    updateAppMenus(GetForegroundWindow());
    updateImmersive();
    updateStats(); // «Систему» добавили в строку меню или убрали, сменили частоту опроса
}

std::wstring App::autostartCommand() const {
    wchar_t exe[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
    std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --config \"" + opts_.configDir + L"\"";
    if (!opts_.shaderDir.empty()) cmd += L" --shaders \"" + opts_.shaderDir + L"\"";
    return cmd;
}

void App::setUserFlag(const std::string& path, bool value) {
    cfg_.setUser(path, Json(value));
    reloadConfig();
}

void App::showAppMenu() {
    auto check = [](std::wstring title, bool on, std::function<void()> action) {
        MenuItem m;
        m.title = std::move(title);
        m.checked = on;
        m.action = std::move(action);
        return m;
    };
    auto item = [](std::wstring title, std::function<void()> action) {
        MenuItem m;
        m.title = std::move(title);
        m.action = std::move(action);
        return m;
    };
    const bool autohide = cfg_.motion().dock.autohide;
    const bool magnify = cfg_.theme().dock.magnification;
    std::vector<MenuItem> items;
    items.push_back(item(L"Системные настройки…", [this] { showSettings(L"dock"); }));
    items.push_back(MenuItem::sep());
    items.push_back(check(L"Запускать при входе в систему", autostartEnabled(),
                          [this] { setAutostart(!autostartEnabled(), autostartCommand()); }));
    items.push_back(MenuItem::sep());
    items.push_back(check(L"Автоматически показывать и скрывать Dock", autohide,
                          [this, autohide] { setUserFlag("motion.dock.autohide.enabled", !autohide); }));
    items.push_back(check(lang::trc(L"Dock", L"Увеличение"), magnify, [this, magnify] { setUserFlag("theme.dock.magnification", !magnify); }));
    items.push_back(MenuItem::sep());
    items.push_back(item(L"Открыть папку настроек…", [this] {
        ShellExecuteW(nullptr, L"open", opts_.configDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
    }));
    MenuItem debug;
    debug.title = L"Отладка";
    debug.children.push_back(check(L"Показывать FPS", cfg_.theme().fpsOverlay, [this] { onTrayCommand(Tray::kFps); }));
    debug.children.push_back(item(L"Сохранить снимок", [this] { onTrayCommand(Tray::kSnapshot); }));
    debug.children.push_back(item(L"Перечитать настройки", [this] { reloadConfig(); }));
    debug.children.push_back(MenuItem::sep());
    const wchar_t* modes[] = {L"Стекло: обычное", L"Стекло: маска", L"Стекло: нормали", L"Стекло: смещение", L"Стекло: блик"};
    for (int i = 0; i < 5; ++i)
        debug.children.push_back(check(modes[i], (int)cfg_.theme().glassDebug == i, [this, i] { onTrayCommand(Tray::kGlassOff + i); }));
    items.push_back(std::move(debug));
    items.push_back(MenuItem::sep());
    items.push_back(item(L"Перезапустить TahoeShell", [this] { restart(); }));
    items.push_back(item(L"Выйти из TahoeShell", [this] { PostMessageW(wnd_, WM_CLOSE, 0, 0); }));

    // Под значком в строке меню: левый край меню — у курсора, верх — под строкой
    MenuBar* bar = bars_.front().get();
    POINT cur;
    GetCursorPos(&cur);
    for (auto& b : bars_)
        if (PtInRect(&b->monitor().rect, cur)) bar = b.get();
    POINT anchor{cur.x - (LONG)std::round(12 * bar->scale()), bar->screenBottom() + (LONG)std::round(cfg_.theme().menu.gap * bar->scale())};
    menus_.openAt(std::move(items), anchor, bar->monitor(), bar->backdrop());
}

void App::showSettings(const std::wstring& page) {
    cc_.hide(false);
    menus_.closeAll(false);
    if (!openSettingsApp(page)) TLOG("app: settings app is not configured");
}

// ───────────────────────────── команды «Системных настроек» ─────────────────────────────

bool App::onShellCommand(const std::string& json) {
    const Json j = Json::parse(json);
    const std::string cmd = j["cmd"].str("");
    // Список значков трея нужен настройкам сразу (они читают файл после ответа) — пишется здесь же: только чтение
    if (cmd == "exportTray") return exportTray(widen(j["path"].str("")));
    if (cmd != "reload" && cmd != "editControls" && cmd != "quit" && cmd != "restart" && cmd != "trayPin" && cmd != "desktopIcons" && cmd != "dockLive" &&
        cmd != "prepareMinimize" && cmd != "screenshot" && cmd != "liveKey")
        return false;
    // Остальное — после WM_COPYDATA: он приходит и посреди ожидания COM, когда наш код может быть на полпути
    if (quitting_) return false;
    if (!shellCommands_.empty() && shellCommands_.back().first==cmd && (cmd=="dockLive" || cmd=="reload")) {
        shellCommands_.back().second=json;
        return true;
    }
    if (shellCommands_.size()>=64) return false;
    shellCommands_.emplace_back(cmd,json);
    if (!PostMessageW(wnd_,WM_APP_SHELLCMD,0,0)) { shellCommands_.pop_back(); return false; }
    return true;
}

void App::runShellCommand(const std::string& json) {
    const Json j = Json::parse(json);
    const std::string cmd = j["cmd"].str("");
    if (cmd == "reload") {
        reloadConfig();
    } else if (cmd == "dockLive") {
        // Ползунки «Размер» и «Размер увеличения» тянут: Dock меняется сразу, только в памяти (в файл — при отпускании)
        const auto& d = cfg_.theme().dock;
        cfg_.setDockLive((float)j["iconSize"].num(d.iconSize), j["magnification"].boolean(d.magnification),
                         (float)j["magnifiedSize"].num(d.magnifiedSize));
        forDocks([](Dock& d) { d.liveChanged(); });
    } else if (cmd == "prepareMinimize") {
        // Окно «Системных настроек» сейчас свернут: его картинка — на его месте, потом ответ окну — сворачивайся
        HWND h = (HWND)(uintptr_t)j["hwnd"].num(0);
        if (IsWindow(h)) {
            const bool ok = prepareMinimize(h, 1000);
            PostMessageW(h, WM_APP_GENIE_READY, ok ? 1 : 0, 0);
        }
    } else if (cmd == "editControls") {
        startEditingControls();
    } else if (cmd == "liveKey") {
        // TahoeShell.exe --live-key <клавиша> [ctrl] [shift] | --live-type <текст> — как с клавиатуры у замёрзшего экрана
        // или у поля ответа под уведомлением в острове
        if (island_.replying()) {
            for (char ch : j["text"].str("")) island_.replyChar((wchar_t)(unsigned char)ch);
            if (const UINT vk = (UINT)j["vk"].num(0)) {
                if (vk == VK_BACK) island_.replyChar(L''); // у настоящей клавиатуры Backspace — буква WM_CHAR 8
                else island_.replyKey(vk);
            }
        } else if (captureState_ == CaptureState::Live) {
            const std::string text = j["text"].str("");
            for (char ch : text) captureOverlay_.testChar((wchar_t)(unsigned char)ch);
            if (const UINT vk = (UINT)j["vk"].num(0)) captureOverlay_.testKey(vk, j["ctrl"].boolean(false), j["shift"].boolean(false));
        }
    } else if (cmd == "screenshot") {
        // TahoeShell.exe --screenshot [0|1|2|cancel]
        const int how = (int)j["how"].num(0);
        if (how == 3) cancelCapture();
        else if (captureEnabled()) beginCapture(how);
    } else if (cmd == "quit") {
        PostMessageW(wnd_, WM_CLOSE, 0, 0);
    } else if (cmd == "restart") {
        restart();
    } else if (cmd == "trayPin") {
        const std::wstring key = widen(j["key"].str(""));
        for (const TrayIcon& i : trayHost_.icons())
            if (i.key == key) {
                trayPins_.setPinned(i, j["on"].boolean());
                trayLayoutChanged();
                break;
            }
    } else if (cmd == "desktopIcons") {
        // Значки рабочего стола — флагом представления Проводника; тот же ключ, что пишет его «Показывать значки
        // рабочего стола», — по нему «Системные настройки» показывают флажок
        const bool hidden = j["hidden"].boolean();
        desk::View view;
        if (view.attach()) view.setIconsHidden(hidden);
        HKEY k = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced", 0, KEY_SET_VALUE, &k) == ERROR_SUCCESS) {
            const DWORD v = hidden ? 1 : 0;
            RegSetValueExW(k, L"HideIcons", 0, REG_DWORD, (const BYTE*)&v, sizeof(v));
            RegCloseKey(k);
        }
    }
}

bool App::exportTray(const std::wstring& path) {
    if (path.empty()) return false;
    // Значки — PNG рядом с файлом списка (по номеру), список — JSON: ключ, подпись, закреплён ли
    const std::wstring dir = path.substr(0, path.find_last_of(L"\\/") + 1);
    Json icons = Json::array();
    int n = 0;
    for (const TrayIcon& i : trayHost_.icons()) {
        if (!i.shown()) continue;
        Json o = Json::object();
        o.set("key", Json(narrow(i.key)));
        o.set("name", Json(narrow(i.appName.empty() ? i.tip : i.appName)));
        o.set("pinned", Json(trayPins_.isPinned(i)));
        const std::wstring png = dir + L"settings-tray-" + std::to_wstring(n++) + L".png";
        if (saveIconPng(dev_, i.icon, png)) o.set("png", Json(narrow(png)));
        icons.push(std::move(o));
    }
    Json root = Json::object();
    root.set("icons", std::move(icons));
    return writeFileUtf8(path, root.dump());
}

void App::toggleTrayPopup(MenuBar* bar) {
    if (trayPopup_.isOpen()) {
        if (!trayPopup_.navigateBack()) trayPopup_.hide();
        return;
    }
    menus_.closeAll(false);
    cc_.hide(false);
    trayCheck(); // значки закрывшихся программ — прочь до показа
    RECT icon = bar->statusScreenRect(MenuBar::Status::TrayMore);
    trayPopup_.ignoreClickRect = icon; // клик по шеврону переключает окно
    trayPopup_.open(POINT{(icon.left + icon.right) / 2, bar->screenBottom()}, bar->monitor(), bar->backdrop());
    bar->setStatusActive(MenuBar::Status::TrayMore, true);
}

void App::updateLayers() {
    if (displayUpdating_) return;
    if (updatingLayers_) {
        layersAgain_ = true; // вызов изнутри самого себя (сообщение пришло, пока ждали систему) — повторим после
        return;
    }
    updatingLayers_ = true;
    for (int pass = 0; pass < 4; ++pass) {
        layersAgain_ = false;
        updateLayersOnce();
        if (!layersAgain_) break;
    }
    updatingLayers_ = false;
}

void App::updateLayersOnce() {
    if (sessionLocked_) return;
    std::vector<HWND> keep = expose_.windows();
    for (HWND h : preview_.liveWindows()) keep.push_back(h);
    for (HWND h : previewWarm_) keep.push_back(h);
    for (auto& [mon, b] : wallBackdrops_)
        for (HWND h : b->neededWindows()) keep.push_back(h);
    // Даже без составного фона окна захватывают предпросмотр, Exposé и анимация открытия.
    if (!capture::visible()) {
        captures_.prune(keep);
        return;
    }
    std::vector<BackdropLayer> layers;
    // Копия: список окон может смениться, пока мы его обходим. «Показать все окна» открыто — под стеклом только обои
    const std::vector<TrackedWindow> windows = (expose_.isOpen() || mission_.isOpen()) ? std::vector<TrackedWindow>{} : tracker_.windows();
    for (auto& w : windows) {
        if (!IsWindowVisible(w.hwnd) || IsIconic(w.hwnd) || WindowTracker::isInvisible(w.hwnd)) continue;
        DWORD cloaked = 0;
        if (SUCCEEDED(DwmGetWindowAttribute(w.hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) continue;
        BackdropLayer l{w.hwnd};
        if (!GetWindowRect(w.hwnd, &l.rect)) continue;
        l.frame = l.rect;
        DwmGetWindowAttribute(w.hwnd, DWMWA_EXTENDED_FRAME_BOUNDS, &l.frame, sizeof(l.frame));
        Backdrop::describeShadow(l, cfg_, w.hwnd == tracker_.foreground());
        layers.push_back(l);
    }
    // «Погружение»: развёрнутое окно под строкой меню, которого нет на панели задач (у части программ главное окно
    // принадлежит скрытому владельцу), — тоже слой фона: без его кадра строка меню так и ждала бы его цвет
    if (cfg_.theme().immersive)
        for (auto& b : bars_)
            if (HWND under = maximizedUnderBar(*b);
                under && std::none_of(layers.begin(), layers.end(), [under](const BackdropLayer& l) { return l.hwnd == under; })) {
                BackdropLayer l{under};
                if (!GetWindowRect(under, &l.rect)) continue;
                l.frame = l.rect;
                DwmGetWindowAttribute(under, DWMWA_EXTENDED_FRAME_BOUNDS, &l.frame, sizeof(l.frame));
                layers.insert(layers.begin(), l); // под строкой меню оно верхнее
            }
    // Активное окно захватываем всегда: его кадр нужен для миниатюры, когда его сворачивают
    bool remembered = false;
    if (HWND fg=memory_.constrained()?nullptr:tracker_.foreground())
        for (auto& l : layers)
            if (l.hwnd == fg) {
                if (fullscreenWindow(fg)) break; // игра или видео во весь монитор без рамки
                captures_.want(fg,16);
                if (!sessionLocked_) {
                    transition_.remember(fg,l.rect,l.frame);
                    remembered=true;
                }
                keep.push_back(fg);
                break;
            }
    if (!remembered) transition_.remember(nullptr,{},{});
    for (auto& b : backdrops_) {
        b->setLayers(layers);
        for (HWND h : b->neededWindows()) keep.push_back(h);
    }
    captures_.prune(keep);
    for (auto& b : backdrops_) b->update();
}

// Окно тащат или тянут за край: Windows сообщает только о начале и конце движения, поэтому, пока оно идёт,
// каждый кадр (с частотой композитора) сверяем прямоугольник окна — стекло видит окно там, где оно сейчас
bool App::trackLiveMove() {
    HWND h = tracker_.movingWindow();
    if (!h || !IsWindow(h) || !capture::visible()) {
        liveWindow_ = nullptr;
        return false;
    }
    RECT rc{};
    if (GetWindowRect(h, &rc) && (h != liveWindow_ || !EqualRect(&rc, &liveRect_))) {
        liveWindow_ = h;
        liveRect_ = rc;
        updateImmersive(); // развёрнутое окно потянули за заголовок — оно уже не развёрнуто
        updateLayers();
    }
    return true;
}

void App::trayLayoutChanged() {
    for (auto& b : bars_) b->trayChanged();
    trayPopup_.refresh();
}

void App::trayCheck() {
    // Значки, добавленные, пока первым было окно Explorer, ушли к нему — возвращаем место и просим повторить
    if (trayHost_.ensureFirst()) scheduleTrayResync();
    trayHost_.prune();
}

void App::scheduleTrayResync() {
    // Не сразу (Explorer мог ещё не закончить своё) и не часто: каждое такое сообщение заставляет все программы заново
    // регистрировать значки. [M] Explorer поднимает своё окно трея почти при каждом сворачивании окна (журнал 24.10.2026:
    // 34 сворачивания — 36 раз), и при частых сворачиваниях рассылка шла раз в 10 с. Значок, отданный Explorer'у в эти
    // доли секунды, — редкость: хватит раза в 2 минуты, когда всё успокоилось
    constexpr ULONGLONG kDelayMs = 3000, kMinGapMs = 120000;
    const ULONGLONG now = GetTickCount64(), next = trayResyncAt_ ? trayResyncAt_ + kMinGapMs : 0;
    SetTimer(wnd_, kTimerTrayResync, (UINT)std::max(kDelayMs, next > now ? next - now : 0), nullptr);
}

void App::hookExplorerShow() {
    DWORD pid = 0;
    if (HWND tray = TrayHost::explorerTray()) GetWindowThreadProcessId(tray, &pid);
    if (!pid || pid == explorerPid_) return;
    if (explorerShowHook_) UnhookWinEvent(explorerShowHook_);
    explorerPid_ = pid;
    explorerShowHook_ = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr, explorerShowProc, pid, 0, WINEVENT_OUTOFCONTEXT);
}

void App::updateStats() {
    stats_.setInterval(cfg_.theme().controlCenter.stats.interval);
    const auto& mb = cfg_.theme().menuBar.controls;
    bool want = !bars_.empty() && std::find(mb.begin(), mb.end(), "systemStats") != mb.end();
    want |= cc_.isOpen() && (cc_.contains(ControlId::SystemStats) || cc_.menuId() == ControlId::SystemStats);
    want |= gallery_.isOpen();
    stats_.setActive(want, cfg_.theme().controlCenter.stats.useArgus);
    updateTrackpadBattery();
}

void App::updateTrackpadBattery() {
    // Событий «заряд изменился» у драйвера нет — спрашиваем, только пока плитка видна (как датчики «Системы»)
    const auto& mb = cfg_.theme().menuBar.controls;
    bool want = !bars_.empty() && std::find(mb.begin(), mb.end(), "trackpadBattery") != mb.end();
    want |= cc_.isOpen() && cc_.contains(ControlId::TrackpadBattery);
    want |= gallery_.isOpen();
    if (want == trackpadPolling_) return;
    trackpadPolling_ = want;
    if (want) {
        gate_.requestBattery();
        SetTimer(wnd_, kTimerTrackpadBattery, (UINT)(cfg_.theme().controlCenter.trackpadBattery.interval * 1000), nullptr);
    } else {
        KillTimer(wnd_, kTimerTrackpadBattery);
    }
}

void App::setCcActive(bool active) {
    // Открыто меню элемента строки меню (Звук, Wi-Fi…) — капсула под его значком, а не под Пунктом управления
    const ControlId menu = cc_.menuId();
    for (auto& b : bars_) {
        b->setStatusActive(MenuBar::Status::ControlCenter, active && menu == ControlId::None);
        b->setControlActive(menu);
    }
    updateStats();
}

void App::toggleSpotlight() {
    if(sessionLocked_ || quitting_) return;
    if(mission_.isOpen()) mission_.reset();
    if(!spotlight_.isOpen()) {
        searchTarget_=activeAppWindow();searchPid_=0;
        searchOrder_=tracker_.createdOrder(searchTarget_);
        if(searchTarget_) GetWindowThreadProcessId(searchTarget_,&searchPid_);
    }
    // Spotlight — на мониторе под курсором (как в macOS — на активном экране)
    POINT cur;
    GetCursorPos(&cur);
    HMONITOR hm = MonitorFromPoint(cur, MONITOR_DEFAULTTOPRIMARY);
    MonitorInfo mi = dockMonitor_;
    for (auto& m : enumerateMonitors())
        if (m.handle == hm) mi = m;
    menus_.closeAll(false);
    cc_.hide(false);
    spotlight_.toggle(mi, backdropFor(mi.handle));
}

void App::showSpotlightApps() {
    if (!spotlight_.isOpen()) toggleSpotlight();
    if (!spotlight_.isOpen()) return;
    spotlight_.showMode(Spotlight::Mode::Apps);
    // Из активного угла (без нажатия клавиши или кнопки) Windows может не отдать окну фокус — берём его сами
    activateWindow(spotlight_.inputWindow());
}

void App::runSpotlightAction(const std::string& action) {
    if (action.rfind("control:", 0) == 0) {
        // Элемент Пункта управления как действие Spotlight — то же, что щелчок по нему
        if (const ControlInfo* info = controlInfo(std::string_view(action).substr(8))) {
            controls_.perform(info->id);
            controlsStateChanged();
            SetTimer(wnd_, kTimerControls, 1200, nullptr);
        }
        return;
    }
    if (action == "tahoe-settings") showSettings(L"dock");
    else if (action == "screenshot" && captureEnabled()) beginCapture(0, 300); // сначала уходит Spotlight
    else if (action == "screenshot") sendKeys(parseKeys(L"Win+Shift+S"));
    else runBuiltinAction(action, GetForegroundWindow(), &tracker_);
}

void App::toggleControlCenter(MenuBar* bar) {
    if (cc_.isOpen() && cc_.menuMode()) {
        cc_.hide(false); // открыто меню элемента строки меню — вместо него сам Пункт управления
    } else if (cc_.isOpen()) {
        if (!cc_.navigateBack()) cc_.hide(); // [M] из подробной панели значок возвращает к сетке, из сетки — закрывает
        return;
    }
    menus_.closeAll(false);
    hud_.hide(false);
    RECT icon = bar->statusScreenRect(MenuBar::Status::ControlCenter);
    // Центр панели — под значком (как в Tahoe), у края экрана панель сдвигается внутрь
    POINT anchor{(icon.left + icon.right) / 2, bar->screenBottom() + (LONG)std::round(cfg_.theme().controlCenter.offsetY * bar->scale())};
    cc_.ignoreClickRect = icon; // клик по самому значку переключает, а не «закрывает и сразу открывает»
    cc_.open(anchor, bar->monitor(), bar->backdrop());
    ccBar_ = bar;
    setCcActive(true);
}

// ───────────────────────────── элементы управления ─────────────────────────────

void App::showInfo(const std::wstring& parsing) {
    // Как Finder: окно на каждый объект (уже открытое — вперёд), новые — лесенкой от правого верхнего угла
    for (auto& w : infos_)
        if (w->isOpen() && w->target() == parsing) {
            SetForegroundWindow(w->inputWindow());
            return;
        }
    InfoWindow* win = nullptr;
    int open = 0;
    for (auto& w : infos_) {
        if (w->isOpen()) ++open;
        else if (!win && !w->visible()) win = w.get();
    }
    if (!win) {
        if (infos_.size() >= 12) return;
        infos_.push_back(std::make_unique<InfoWindow>());
        win = infos_.back().get();
        win->init(popupEnv_);
        win->setAppWindow(wnd_);
    }
    POINT c;
    GetCursorPos(&c);
    MenuBar* bar = barAt(c);
    if (!bar) return;
    const RECT& w = bar->monitor().work;
    const float s = cfg_.scaleFor(bar->monitor().scale);
    const LONG width = (LONG)std::ceil(cfg_.theme().desktopWindows.infoWidth * s);
    const LONG step = (LONG)std::round(24 * s);
    win->openFor(parsing, bar->monitor(), POINT{w.right - width - (LONG)std::round(60 * s) - step * open, w.top + (LONG)std::round(40 * s) + step * open});
}

void App::showAbout() {
    POINT c;
    GetCursorPos(&c);
    MenuBar* bar = barAt(c);
    if (!bar) return;
    menus_.closeAll(false);
    about_.openOn(bar->monitor(), deskBackdrop(bar->monitor()));
}

// Фон «только рабочий стол» монитора — по нему цвет фона «Об этом компьютере», как у Mac (окна позади его не окрашивают),
// и обои «Показать все окна»; один на монитор. Составной без окон: сам рабочий стол — захватом (живые обои Wallpaper
// Engine тоже), без захвата — обои
Backdrop* App::deskBackdrop(const MonitorInfo& monitor) {
    for (auto& [mon, b] : wallBackdrops_)
        if (mon == monitor.handle) {
            Backdrop* desk = b.get();
            // Обои — заново, только если сменились (WM_SETTINGCHANGE отметил монитор в wallStale_). Раньше — при каждом
            // обращении: WIC, масштаб и попиксельный цикл на всё разрешение монитора (на 4K — десятки–сотни мс) в потоке
            // окон на каждое открытие «Об этом компьютере» и на каждый запрос обоев «Показать все окна»
            if (auto it = std::find(wallStale_.begin(), wallStale_.end(), mon); it != wallStale_.end()) {
                wallStale_.erase(it);
                desk->reloadWallpaper();
            }
            return desk;
        }
    auto b = std::make_unique<Backdrop>();
    const bool ok = (!Backdrop::wallpaperOverridden() &&
                     b->startComposite(dev_, monitor.handle, monitor.rect, &captures_, cfg_.theme().desktopMaxFps)) ||
                    b->startWallpaper(dev_, monitor.handle, monitor.rect);
    if (!ok) return nullptr;
    Backdrop* desk = b.get();
    wallBackdrops_.emplace_back(monitor.handle, std::move(b));
    return desk;
}

MenuBar* App::barAt(POINT screen) const {
    for (auto& b : bars_)
        if (PtInRect(&b->monitor().rect, screen)) return b.get();
    return bars_.empty() ? nullptr : bars_.front().get();
}

bool App::menuPlaceAt(POINT screen, MonitorInfo& monitor, Backdrop*& backdrop) const {
    // Монитор под точкой (или ближайший), даже без строки меню на нём: фон стекла у каждого монитора свой
    const HMONITOR nearest = MonitorFromPoint(screen, MONITOR_DEFAULTTONEAREST);
    for (size_t i = 0; i < monitors_.size() && i < backdrops_.size(); ++i)
        if (PtInRect(&monitors_[i].rect, screen) || monitors_[i].handle == nearest) {
            monitor = monitors_[i];
            backdrop = backdrops_[i].get();
            return true;
        }
    if (MenuBar* bar = barAt(screen)) {
        monitor = bar->monitor();
        backdrop = bar->backdrop();
        return true;
    }
    return false;
}

void App::startEditingControls() {
    if (editingControls_) {
        if (gallery_.isOpen()) SetForegroundWindow(gallery_.inputWindow());
        return;
    }
    if (bars_.empty()) return;
    menus_.closeAll(false);
    MenuBar* bar = ccBar_;
    if (!bar || !cc_.isOpen()) {
        bar = bars_.front().get();
        for (auto& b : bars_)
            if (b->monitor().primary) bar = b.get();
    }
    if (!cc_.isOpen()) toggleControlCenter(bar);
    if (!cc_.isOpen()) return;
    editingControls_ = true;
    TLOG("controls: editing started");
    controls_.refresh();
    // [M] rec13: Пункт управления остаётся на месте и переходит в режим правки, галерея — окно по центру экрана
    cc_.keepOpenAt = [this](POINT p) { return gallery_.isOpen() && PtInRect(&gallery_.contentRect(), p); };
    cc_.beginEdit();
    gallery_.openOn(bar->monitor(), bar->backdrop());
    updateStats();
    if (HWND h = gallery_.inputWindow()) tracker_.excludeWindow(h);
    cc_.raise();
    softFrames_ = 2;
    requestFrame();
}

void App::finishEditingControls() {
    if (!editingControls_) return;
    editingControls_ = false;
    TLOG("controls: editing finished (gallery %s, Control Center %s)", gallery_.isOpen() ? "open" : "closed", cc_.isOpen() ? "open" : "closed");
    menus_.closeAll(false); // меню «+» не переживает правку
    ghost_.end();
    cc_.cancelGalleryDrag();
    cc_.endEdit();
    cc_.keepOpenAt = nullptr;
    // «Готово»: галерея закрывается, Пункт управления остаётся открытым уже в обычном виде (как в Tahoe)
    if (gallery_.isOpen()) gallery_.hide(true);
    softFrames_ = 2;
    requestFrame();
}

void App::saveModules(std::vector<ModuleSlot> slots) {
    if (!opts_.selfTestDir.empty()) {
        cc_.testSetModules(std::optional<std::vector<ModuleSlot>>(std::move(slots))); // самопроверка: только в памяти
        updateStats(); // «Систему» положили в открытый Пункт управления или убрали
        return;
    }
    Json arr = Json::array();
    for (const ModuleSlot& s : slots) {
        Json o = Json::object();
        o.set("id", Json(s.id));
        if (!s.size.empty()) o.set("size", Json(s.size));
        if (s.col >= 0 && s.row >= 0) {
            o.set("col", Json(s.col));
            o.set("row", Json(s.row));
        }
        arr.push(std::move(o));
    }
    cfg_.setUser("theme.controlCenter.modules", std::move(arr));
    reloadConfig();
    gallery_.refresh();
}

void App::setMenuBarControl(ControlId id, bool present) {
    const ControlInfo* info = controlInfo(id);
    if (!info) return;
    std::vector<std::string> list = cfg_.theme().menuBar.controls;
    const auto it = std::find(list.begin(), list.end(), info->key);
    if (present == (it != list.end())) return;
    if (present) list.push_back(info->key); // новый — левее прежних
    else list.erase(it);
    if (!opts_.selfTestDir.empty()) {
        cfg_.setMenuBarControlsForTest(std::move(list));
        for (auto& b : bars_) b->controlsChanged();
        updateStats();
        return;
    }
    Json arr = Json::array();
    for (const std::string& k : list) arr.push(Json(k));
    cfg_.setUser("theme.menuBar.controls", std::move(arr));
    reloadConfig();
}

void App::showAddControlMenu(ControlId id, ControlSize size, POINT anchor) {
    const ControlInfo* info = controlInfo(id);
    MenuBar* bar = barAt(anchor);
    if (!info || !bar) return;
    // [M] rec14: «+» — меню «Добавить в Пункт управления / Добавить в строку меню»; уже добавленное — неактивно
    const auto& list = cfg_.theme().menuBar.controls;
    MenuItem cc;
    cc.title = L"Добавить в Пункт управления";
    cc.enabled = !cc_.contains(id);
    cc.action = [this, id, size] {
        cc_.addControl(id, size);
        requestFrame();
    };
    MenuItem mb;
    mb.title = L"Добавить в строку меню";
    mb.enabled = std::find(list.begin(), list.end(), info->key) == list.end();
    mb.action = [this, id] { setMenuBarControl(id, true); };
    menus_.openAt({cc, mb}, anchor, bar->monitor(), bar->backdrop());
}

void App::showModuleMenu(ControlId id, ControlSize current, POINT at) {
    const ControlInfo* info = controlInfo(id);
    MenuBar* bar = barAt(at);
    if (!info || !bar) return;
    // [M] rec16: «Размер» — Мелкий / Средний / Крупный с галочкой у нынешнего (у ползунков «Крупный» — во всю ширину),
    // «Скопировать в строку меню», «Удалить». Размеров, которых у элемента нет, в меню нет; один размер — без раздела
    std::vector<MenuItem> items, sizes;
    for (ControlSize s : {ControlSize::Small, ControlSize::Medium, ControlSize::Large, ControlSize::Wide}) {
        if (!sizeAllowed(*info, s)) continue;
        MenuItem it;
        it.title = s == ControlSize::Small ? L"Мелкий" : s == ControlSize::Medium ? L"Средний" : L"Крупный";
        it.checked = s == current;
        it.action = [this, id, s] {
            cc_.setModuleSize(id, s);
            requestFrame();
        };
        sizes.push_back(std::move(it));
    }
    if (sizes.size() > 1) {
        items.push_back(MenuItem::section(L"Размер"));
        for (MenuItem& it : sizes) items.push_back(std::move(it));
        items.push_back(MenuItem::sep());
    }
    const auto& list = cfg_.theme().menuBar.controls;
    MenuItem copy;
    copy.title = L"Скопировать в строку меню";
    copy.enabled = std::find(list.begin(), list.end(), info->key) == list.end();
    copy.action = [this, id] { setMenuBarControl(id, true); };
    items.push_back(std::move(copy));
    items.push_back(MenuItem::sep());
    MenuItem remove;
    remove.title = L"Удалить";
    remove.action = [this, id] {
        cc_.removeControl(id);
        requestFrame();
    };
    items.push_back(std::move(remove));
    // Как контекстное меню macOS: левый верхний угол — у курсора, не влезает вправо — правый верхний
    menus_.openAt(std::move(items), at, bar->monitor(), bar->backdrop(), MenuPlace::Below, at.x);
}

void App::galleryDrag(ControlGallery::Drag drag, ControlId id, ControlSize size, POINT screen) {
    MenuBar* bar = barAt(screen);
    switch (drag) {
    case ControlGallery::Drag::Begin:
        menus_.closeAll(false);
        if (bar) ghost_.begin(id, size, screen, bar->monitor(), bar->backdrop(), true);
        cc_.raise();
        ghost_.raise();
        [[fallthrough]];
    case ControlGallery::Drag::Move:
        ghost_.moveTo(screen);
        cc_.dragFromGallery(id, size, screen, false);
        break;
    case ControlGallery::Drag::Drop: {
        const bool placed = cc_.dragFromGallery(id, size, screen, true);
        // Мимо Пункта управления, но на строку меню — элемент встаёт в строку меню (подсказка галереи об этом и говорит)
        if (!placed && bar && screen.y < bar->screenBottom()) setMenuBarControl(id, true);
        ghost_.end(!placed); // лёг в Пункт управления — модуль сам летит на место из-под «призрака»
        break;
    }
    case ControlGallery::Drag::Cancel:
        cc_.cancelGalleryDrag();
        ghost_.end();
        break;
    }
    requestFrame();
}

void App::menuBarControl(MenuBar* bar, ControlId id, const RECT& icon) {
    const ControlInfo* info = controlInfo(id);
    if (!info) return;
    // «Исполняется» — Пункт управления
    if (info->style == ControlStyle::NowPlaying) {
        if (!cc_.isOpen()) toggleControlCenter(bar);
        cc_.ignoreClickRect = icon;
        return;
    }
    // [M] Элементы с подробной панелью и ползунки (Звук, Wi-Fi, Дисплей…) — как у macOS, своё меню под значком: панель
    // сразу готовая, без Пункта управления и перехода из плитки. Повторный щелчок по значку — закрыть
    if (info->detail || info->style == ControlStyle::Slider) {
        if (cc_.menuId() == id) {
            cc_.hide();
            return;
        }
        if (cc_.isOpen()) cc_.hide(false);
        menus_.closeAll(false);
        hud_.hide(false);
        // Середина меню — под значком (как Пункт управления под своим), у края экрана меню сдвигается внутрь
        const POINT anchor{(icon.left + icon.right) / 2, bar->screenBottom() + (LONG)std::round(cfg_.theme().controlCenter.offsetY * bar->scale())};
        cc_.ignoreClickRect = icon;
        cc_.openMenu(id, anchor, bar->monitor(), bar->backdrop());
        ccBar_ = bar;
        setCcActive(true);
        return;
    }
    menus_.closeAll(false);
    controls_.perform(id);
    controlsStateChanged();
    SetTimer(wnd_, kTimerControls, 1200, nullptr);
}

void App::controlsStateChanged() {
    updateStats();
    for (auto& b : bars_) b->controlsChanged();
    gallery_.refresh();
    cc_.devicesChanged();
}

MenuBar* App::primaryBar() const {
    if (bars_.empty()) return nullptr;
    MenuBar* bar = bars_.front().get();
    for (auto& b : bars_)
        if (b->monitor().primary) bar = b.get();
    return bar;
}

MenuBar* App::barFor(HMONITOR monitor) const {
    for (auto& b : bars_)
        if (b->monitor().handle == monitor) return b.get();
    return primaryBar();
}

void App::syncIsland() {
    MenuBar* bar = primaryBar();
    if (!bar) return;
    island_.setMonitor(bar->monitor());
}

void App::syncBannerOverride() {
    const bool allowed = systemTouchAllowed();
    const auto& t = cfg_.theme().island;
    const bool enabled = sysover::shouldReplace(noticesOn_ && !sessionLocked_ && t.replaceBanners, notices_.delivering(), allowed, quitting_);
    if (enabled && !bannersOn_) sysover::applyBanners();
    if (!enabled && (bannersOn_ || (allowed && sysover::bannersOverridden()))) sysover::restoreBanners();
    bannersOn_ = enabled;
}

void App::sendIslandEvent(EventSource s,DeviceNames now) {
    if(sessionLocked_ || quitting_ || !islandEvents_.wants(s)) return;
    if(auto event=islandEvents_.update(s,std::move(now))) island_.systemEvent(*event);
}

void App::collectAccessories() {
    if(sessionLocked_ || quitting_) return;
    if(islandEvents_.wants(EventSource::Bluetooth)) devices_.request(DeviceLists::Bluetooth);
    if(islandEvents_.wants(EventSource::Usb)) devices_.request(DeviceLists::UsbDevices);
    if(islandEvents_.wants(EventSource::Gamepad)) devices_.request(DeviceLists::Gamepads);
}

void App::syncEventSources() {
    const auto& t=cfg_.theme().island;
    unsigned mask=0;
    if(!sessionLocked_ && !quitting_ && systemTouchAllowed() && t.enabled) {
        if(t.audioEvents) mask|=sourceBit(EventSource::Audio);
        if(t.networkEvents) mask|=sourceBit(EventSource::Network);
        if(t.usbEvents) mask|=sourceBit(EventSource::Usb);
        if(t.bluetoothEvents) mask|=sourceBit(EventSource::Bluetooth);
        if(t.gamepadEvents) mask|=sourceBit(EventSource::Gamepad);
        if(t.charging) mask|=sourceBit(EventSource::Power);
    }
    const bool audio=islandEvents_.wants(EventSource::Audio);
    const bool network=islandEvents_.wants(EventSource::Network);
    const bool power=islandEvents_.wants(EventSource::Power);
    if(!islandEvents_.configure(mask)) return;
    island_.clearSystemEvents(mask);
    if(!mask) {
        KillTimer(wnd_,kTimerAttached);
        KillTimer(wnd_,kTimerAttachedLate);
        return;
    }
    if(!audio && t.audioEvents) {
        const auto name=audio_.deviceName();
        sendIslandEvent(EventSource::Audio,name.empty()?DeviceNames{}:DeviceNames{{name,name}});
    }
    if(!network && t.networkEvents) net_.refresh();
    if(!power && t.charging) island_.powerChanged(true);
    collectAccessories();
}

void App::syncIslandServices() {
    syncEventSources();
    // Источники «Острова» работают, только пока их функции включены
    const auto& t = cfg_.theme().island;
    // Живая проверка (--island-demo): уведомления и загрузки — только пример, настоящие (личные) не читаются
    const bool notices = !sessionLocked_ && t.enabled && t.notifications && !opts_.islandDemo && systemTouchAllowed(), downloads = !sessionLocked_ && t.enabled && t.downloads && !opts_.islandDemo && systemTouchAllowed(),
               privacy = (t.enabled && t.privacy) || cfg_.theme().menuBar.showPrivacy;
    notices_.setPictureMax((UINT)std::clamp(t.noticePictureMax, 16.0f, (float)kNoticeMaxSide));
    if (notices && !noticesOn_) notices_.start(wnd_, cfg_.motion().island.notifyPoll);
    if (!notices && noticesOn_) {
        syncBannerOverride();
        notices_.stop();
        island_.clearNotifications(sessionLocked_);
    }
    // Баннеры Windows выключены — их появление больше не будит сверку списка: сверка чаще (другого события у программы без
    // пакета нет — docs/architecture.md → «Остров»)
    if (notices) notices_.setPoll(notices && t.replaceBanners && systemTouchAllowed() ? cfg_.motion().island.notifyPollFast : cfg_.motion().island.notifyPoll);
    const bool steam=downloads && t.steamDownloads;
    if (steam && !steamOn_) steamTransfers_.start(wnd_);
    if (!steam && steamOn_) steamTransfers_.stop();
    steamOn_=steam;
    if (downloads && !downloadsOn_) downloadWatch_.start(wnd_);
    if (!downloads && downloadsOn_) {downloadWatch_.stop();island_.resetDownloads();}
    if (privacy && !privacyOn_) privacyWatch_.start(wnd_);
    if (!privacy && privacyOn_) {
        privacyWatch_.stop();
        island_.privacyChanged();
        for (auto& b : bars_) b->setPrivacy(false, false);
    }
    noticesOn_ = notices;
    downloadsOn_ = downloads;
    privacyOn_ = privacy;
    InputHooks::get().setShelfShake(t.enabled && t.shelf && t.shelfShake && systemTouchAllowed() && !sessionLocked_ && !quitting_);
    InputHooks::get().setIslandKeys((t.enabled && t.hudKeyboard) || cfg_.theme().menuBar.showKeyboardLayout);
    // Замена системного (platform/SystemOverrides): баннеры Windows — у программ выключены, пока остров показывает уведомления
    // сам; клавиши громкости и музыки — у оболочки (индикатор громкости Windows не появляется). Выключили — как было
    // Во время выхода — нет: баннеры уже возвращены в начале shutdown, а этот вызов из вложенной очереди сообщений
    // (перечитывание настроек) выключил бы их снова — уже без возврата
    syncBannerOverride();
    InputHooks::get().setMediaKeys(t.replaceVolumeOsd && systemTouchAllowed());
    // Снимок экрана в острове: Win+Shift+S и Print Screen — наши, пока функция включена (выключили — снова «Ножницы»)
    InputHooks::get().setCaptureKeys(captureEnabled() && systemTouchAllowed());
    if (!captureEnabled() && captureState_ != CaptureState::Idle) cancelCapture();
    syncCaptureGate(); // над окнами администратора — помощник администратора
    // Сочетание «раскрыть остров»
    UnregisterHotKey(wnd_, kHotkeyIsland);
    if (t.enabled && !t.hotkey.empty()) {
        const KeyCombo k = parseKeys(t.hotkey);
        const UINT mods = (k.ctrl ? MOD_CONTROL : 0) | (k.alt ? MOD_ALT : 0) | (k.shift ? MOD_SHIFT : 0) | (k.win ? MOD_WIN : 0) | MOD_NOREPEAT;
        if (k.valid() && !RegisterHotKey(wnd_, kHotkeyIsland, mods, k.vk)) TLOG("island: hotkey %s is busy", narrow(t.hotkey).c_str());
    }
}

void App::refreshKeyboardLayout(bool force) {
    const bool enabled = cfg_.theme().menuBar.showKeyboardLayout;
    const HKL id = enabled ? inputlang::foreground().layout : nullptr;
    if (enabled && !id && !force) return; // переключение окон, фокус на миг снят
    if (!force && menuLayout_ == id) return;
    menuLayout_ = id;
    const std::wstring label = !enabled ? L"" : inputlang::labelFor(id ? id : GetKeyboardLayout(0));
    for (auto& b : bars_) b->setKeyboardLayout(label);
}

void App::showKeyboardLayouts(MenuBar* bar) {
    const auto target = inputlang::foreground();
    std::vector<MenuItem> items;
    for (const auto& choice : inputlang::installed()) {
        MenuItem item;
        item.title = choice.name.empty() ? choice.label : choice.name;
        item.raw = true;
        item.shortcut = choice.label;
        item.checked = choice.layout == target.layout;
        item.enabled = target.window != nullptr;
        item.action = [this, target, layout = choice.layout] {
            if (systemTouchAllowed() && inputlang::select(target, layout))
                SetTimer(wnd_, kTimerLayoutLabel, 110, nullptr);
        };
        items.push_back(std::move(item));
    }
    if (items.empty()) return;
    const RECT r = bar->statusScreenRect(MenuBar::Status::Keyboard);
    const POINT anchor{r.left, r.bottom + (LONG)std::round(cfg_.theme().menu.gap * bar->scale())};
    menus_.openAt(std::move(items), anchor, bar->monitor(), bar->backdrop());
}

void App::keyboardChanged(WPARAM what) {
    if (what == 1 && !(cfg_.theme().island.enabled && cfg_.theme().island.hudKeyboard)) return;
    if (what == 3) {
        // Началось сочетание: раскладка до него. Проверка после прошлого отпускания ещё ждёт (печатают быстро) — сначала она:
        // иначе новая раскладка запомнилась бы как прежняя и подсказка пропала бы [M: Alt+Shift меняет раскладку через ≈ 10 мс
        // после отпускания Shift]
        if (layoutCheckPending_) {
            KillTimer(wnd_, kTimerKeyboard);
            checkLayout();
        }
        HWND fg = GetForegroundWindow();
        chordTid_ = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
        chordHkl_ = chordTid_ ? GetKeyboardLayout(chordTid_) : nullptr;
        return;
    }
    // Раскладка: [M 03.11] Alt+Shift меняет её через ≈ 10 мс после отпускания — проверка через 40 мс (было 80: имя языка
    // появлялось на глаз позже нажатия); не сменилась — ещё раз через 110 (Win+Пробел и Windows под нагрузкой медленнее)
    if (what == 2) {
        layoutCheckPending_ = true;
        layoutRetry_ = false;
    }
    SetTimer(wnd_, what == 1 ? kTimerCaps : kTimerKeyboard, what == 1 ? 80 : 40, nullptr);
}

void App::checkLayout() {
    layoutCheckPending_ = false;
    refreshKeyboardLayout();
    // Раскладка — у окна, где началось сочетание (у потока оболочки она своя), а не у нынешнего активного: после Win+Пробел
    // на миг активным бывает окно выбора языка Windows, Alt+Tab уводит в другое окно — их раскладки не «сменились»
    DWORD tid = chordTid_;
    if (!tid) {
        HWND fg = GetForegroundWindow();
        tid = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
    }
    if (!tid) return;
    const HKL hkl = GetKeyboardLayout(tid);
    if (tid == chordTid_ && hkl == chordHkl_ && !layoutRetry_) {
        layoutRetry_ = true;
        layoutCheckPending_ = true;
        SetTimer(wnd_, kTimerKeyboard, 110, nullptr);
        return;
    }
    layoutRetry_ = false;
    if (cfg_.theme().island.enabled && cfg_.theme().island.hudKeyboard &&
        tid == chordTid_ && chordHkl_ && hkl && hkl != chordHkl_) {
        wchar_t locale[LOCALE_NAME_MAX_LENGTH]{}, name[128]{};
        if (LCIDToLocaleName(MAKELCID(LOWORD((UINT_PTR)hkl), SORT_DEFAULT), locale, LOCALE_NAME_MAX_LENGTH, 0) &&
            GetLocaleInfoEx(locale, LOCALE_SNATIVELANGUAGENAME, name, 128)) {
            // Имя языка — с заглавной, как у Mac («Русский»). towupper в C-локали знает только латиницу (было
            // «русский»); CharUpperBuffW — по таблицам Windows для любого алфавита
            std::wstring s = name;
            if (!s.empty()) CharUpperBuffW(s.data(), 1);
            island_.showHud(Island::Hud::Layout, 0, false, s);
        }
    }
    // Дальше в том же сочетании (Alt держат, Shift — ещё раз) — от этой
    chordTid_ = tid;
    chordHkl_ = hkl;
}

bool App::systemTouchAllowed() const { return opts_.selfTestDir.empty() && opts_.snapshotPath.empty() && !opts_.islandDemo; }

void App::mediaKey(DWORD vk, bool fine) {
    const auto& t = cfg_.theme().island;
    mediaKeyAt_ = GetTickCount64();
    switch (vk) {
    case VK_VOLUME_UP:
    case VK_VOLUME_DOWN: {
        // [A] Шаги macOS: 1/16 громкости (⌥⇧ — 1/64), по сетке шагов; «громче» снимает «без звука»
        const float step = std::clamp(fine ? t.volumeFineStep : t.volumeStep, 0.005f, 0.5f);
        const float steps = std::round(1.0f / step);
        const float was = audio_.volume();
        const float v = std::clamp(std::round(was * steps) + (vk == VK_VOLUME_UP ? 1.0f : -1.0f), 0.0f, steps) / steps;
        if (vk == VK_VOLUME_UP && audio_.muted()) audio_.setMuted(false);
        if (std::abs(v - was) > 0.0001f) audio_.setVolume(v);
        uisound::volumeFeedback();
        // Свои изменения громкости AudioService подсказкой не отмечает (WM_APP_AUDIO 1 — это ползунок Пункта управления):
        // подсказка — отсюда, и когда громкость упёрлась в 0 или 100 % (у Mac — тоже)
        if (!cc_.isOpen()) showVolumeHud();
        break;
    }
    case VK_VOLUME_MUTE:
        audio_.setMuted(!audio_.muted());
        if (!cc_.isOpen()) showVolumeHud();
        break;
    case VK_MEDIA_PLAY_PAUSE:
    case VK_MEDIA_STOP: media_.playPause(); break;
    case VK_MEDIA_NEXT_TRACK: media_.next(); break;
    case VK_MEDIA_PREV_TRACK: media_.previous(); break;
    default: break;
    }
}

bool App::openMediaApp(const std::wstring& appId) {
    // Windows называет программу по-разному: AppUserModelID («…ZuneMusic»), имя exe («Spotify.exe»), часть имени («Chrome»)
    const std::wstring id = toLower(appId);
    for (const TrackedWindow& w : tracker_.windows()) {
        const std::wstring exe = std::filesystem::path(w.app.exePath).stem().wstring();
        if (toLower(w.app.aumid) == id || (!exe.empty() && id.find(toLower(exe)) != std::wstring::npos)) {
            activateWindow(w.hwnd);
            return true;
        }
    }
    return false;
}

void App::showVolumeHud() {
    MenuBar* bar = primaryBar();
    if (!bar) return;
    // Громкость — в «Острове» (как у острова iPhone), если так выбрано. Остров раскрыт (курсор над карточкой) — индикатором
    // macOS под Пунктом управления: подсказка в раскрытом не видна (карточка главнее), и громкость менялась вслепую [M 03.11]
    const auto& it = cfg_.theme().island;
    if (it.enabled && it.hudVolume && island_.view() != Island::View::Expanded) {
        island_.showHud(Island::Hud::Volume, audio_.volume(), audio_.muted(), audio_.deviceName());
        return;
    }
    RECT icon = bar->statusScreenRect(MenuBar::Status::ControlCenter);
    POINT anchor{(icon.left + icon.right) / 2, bar->screenBottom() + (LONG)std::round(cfg_.theme().controlCenter.offsetY * bar->scale())};
    hud_.showVolume(anchor, bar->monitor(), bar->backdrop(), audio_.volume(), audio_.muted(), audio_.deviceName());
    setCcActive(true);
}

void App::restart() {
    // Самопроверка и снимки запущены без watchdog — там перезапуск запустил бы настоящую оболочку
    if (!opts_.selfTestDir.empty() || !opts_.snapshotPath.empty()) {
        TLOG("app: restart ignored in test mode");
        return;
    }
    TLOG("app: restart requested");
    exitCode_ = (int)kExitRestart;
    PostMessageW(wnd_, WM_CLOSE, 0, 0);
}

void App::onTrayCommand(UINT cmd) {
    switch (cmd) {
    case Tray::kReload: reloadConfig(); break;
    case Tray::kFps:
        cfg_.setFpsOverlay(!cfg_.theme().fpsOverlay);
        requestFrame();
        forDocks([](Dock& d) { d.applyConfig(); });
        break;
    case Tray::kOpenConfig: ShellExecuteW(nullptr, L"open", opts_.configDir.c_str(), nullptr, nullptr, SW_SHOWNORMAL); break;
    case Tray::kQuit: PostMessageW(wnd_, WM_CLOSE, 0, 0); break;
    case Tray::kRestart: restart(); break;
    case Tray::kSnapshot: {
        std::wstring dir = appDataDir() + L"\\snapshots";
        CreateDirectoryW(dir.c_str(), nullptr);
        SYSTEMTIME st;
        GetLocalTime(&st);
        wchar_t name[64];
        swprintf_s(name, L"\\%04d%02d%02d-%02d%02d%02d", st.wYear, st.wMonth, st.wDay, st.wHour, st.wMinute, st.wSecond);
        std::wstring base = dir + name;
        dock_.requestSnapshot(base + L"-dock.png", [dir] { ShellExecuteW(nullptr, L"open", dir.c_str(), nullptr, nullptr, SW_SHOWNORMAL); });
        if (!bars_.empty()) bars_.front()->requestSnapshot(base + L"-menubar.png", nullptr);
        break;
    }
    default:
        if (cmd >= Tray::kGlassOff && cmd <= Tray::kGlassOff + 4) {
            cfg_.setGlassDebug((GlassDebug)(cmd - Tray::kGlassOff));
            forDocks([](Dock& d) { d.applyConfig(); });
        }
    }
}

LRESULT App::onMessage(UINT msg, WPARAM wp, LPARAM lp) {
    if (LRESULT res = 0; tracker_.handleMessage(msg, wp, lp, res)) return res;
    if (const UINT changed = MenuProvider::appMenuChangedMessage(); changed && msg == changed) {
        // Программа, которая отдаёт меню сама (Lumity), сменила набор меню — строку меню её окна собрать заново
        provider_.refreshWindow((HWND)wp);
        return 0;
    }
    if (safeUpdateMsg_ && msg==safeUpdateMsg_) {
        if (wp!=RuntimeMetrics::signature || lp || !ready_ || quitting_ || sessionLocked_ ||
            captureState_!=CaptureState::Idle || recorder_.busy() || freezeJobs_.busy() ||
            shotWrites_.busy() || clipboardWrite_ || island_.busyForUpdate() || editingControls_ ||
            spotlight_.toolsBusy() || searchPower_.due || mission_.isOpen() || expose_.isOpen() ||
            !recentWrites_.waitIdle(std::chrono::milliseconds(0))) return 0;
        for (const auto& pin:pins_) if (pin->isOpen() || pin->visible()) return 0;
        quitting_=true;
        PostQuitMessage(0);
        return 1;
    }
    if (taskbarCreatedMsg_ && msg == taskbarCreatedMsg_) {
        // Explorer перезапустился (или мы сами попросили приложения повторить значки): панель задач снова видна,
        // иконка трея пропала, окно Explorer Shell_TrayWnd — новое и выше нашего
        taskbar_.enforceHidden();
        taskbar_.enforceAutoHide("explorer restarted");
        tray_.readd();
        hookExplorerShow();
        trayCheck();
        // Новый Проводник не знает наш резерв места: развёрнутые окна дошли бы до края экрана, под строку меню и Dock
        AppBar::verifyAll("taskbar created");
        SetTimer(wnd_, kTimerAppBarCheck, kAppBarCheckMs, nullptr);
        island_.keepOnTop("explorer restarted"); // новая панель задач Проводника — «поверх всех» и выше нас
        return 0;
    }
    switch (msg) {
    case WM_APP_TRAY:
        if (LOWORD(lp) == WM_CONTEXTMENU || LOWORD(lp) == NIN_SELECT) {
            if (!bars_.empty()) showAppMenu();
            else onTrayCommand(tray_.showMenu(cfg_.theme().fpsOverlay, (int)cfg_.theme().glassDebug));
        }
        return 0;
    case WM_APP_TRAYCHECK:
        taskbar_.enforceAutoHide("taskbar shown");
        trayCheck();
        return 0;
    case WM_COPYDATA: {
        // Команда «Системных настроек» (src/settings/PrefsApp.cpp, 'TSHS')
        const auto* cd = reinterpret_cast<const COPYDATASTRUCT*>(lp);
        if (!cd || cd->dwData != 0x54534853 || !cd->lpData || !cd->cbData || cd->cbData > 131072) return FALSE;
        return onShellCommand(std::string((const char*)cd->lpData, cd->cbData)) ? TRUE : FALSE;
    }
    case WM_APP_HOT_CORNER:
        InputHooks::get().acknowledge();
        if (captureState_ != CaptureState::Idle) return 0; // снимают экран — углы и края молчат (иначе Dock встал бы над замёрзшим экраном)
        hotCorner((int)wp, lp != 0);
        return 0;
    case WM_APP_TOP_EDGE: {
        InputHooks::get().acknowledge();
        if (captureState_ != CaptureState::Idle) return 0;
        const POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        for (auto& b : bars_) b->edgeHover(wp != 0 && PtInRect(&b->monitor().rect, p));
        return 0;
    }
    case WM_APP_DOCK_EDGE: {
        InputHooks::get().acknowledge();
        if (wp && captureState_ != CaptureState::Idle) return 0; // снимают экран — спрятанный Dock не выезжает
        const size_t zone = wp ? (size_t)wp - 1 : SIZE_MAX;
        Dock* touched = zone < dockEdgeDocks_.size() ? dockEdgeDocks_[zone] : nullptr;
        forDocks([touched](Dock& d) { d.edgeTouch(&d == touched); });
        KillTimer(wnd_, kTimerDockMove);
        dockMoveTo_ = zone < dockEdgeDocks_.size() && !touched && zone < dockEdgeMonitors_.size() ? dockEdgeMonitors_[zone] : nullptr;
        if (dockMoveTo_) SetTimer(wnd_, kTimerDockMove, (UINT)std::lround(cfg_.motion().dock.moveDelay * 1000), nullptr);
        return 0;
    }
    case WM_APP_TITLE_DBLCLK:
        InputHooks::get().acknowledge();
        titleDoubleClick((HWND)lp);
        return 0;
    case WM_APP_MINIMIZE_SOON:
        InputHooks::get().acknowledge();
        minimizeSoon(wp, lp);
        return 0;
    case WM_APP_WALLPAPER_CLICK:
        InputHooks::get().acknowledge();
        wallpaperClick(POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        return 0;
    case WM_APP_SHORTCUT:
        InputHooks::get().acknowledge();
        missionShortcut((int)wp);
        return 0;
    case WM_APP_RUNTIME:
        if (quitting_ || !ready_ || wp!=RuntimeMetrics::signature || lp<0 || lp>=RuntimeMetrics::Count) return 0;
        return runtime_.sample(dev_.dxgi.Get(),version::number(),captures_.count(),captures_.queued(),
                               captures_.estimatedBytes(),!noticesOn_?0u:notices_.delivering()?2u:1u).result(wp,lp);
    case WM_APP_SHELLCMD: {
        if (!shellCommands_.empty()) {
            auto json = std::move(shellCommands_.front().second);
            shellCommands_.pop_front();
            if (!quitting_) runShellCommand(json);
        }
        return 0;
    }
    case WM_APP_APPLEICONS:
        // Новые значки из App Store: указатель заново, Dock запросит значки (поколение выгрузки сменилось)
        appleicons::load(opts_.configDir);
        forDocks([](Dock& d) { d.applyConfig(); });
        return 0;
    case WM_APP_BACKDROP:
        if (!sessionLocked_ && wp<backdrops_.size()) backdrops_[wp]->update();
        maybeLogStats(cfg_.theme().statsLog);
        return 0;
    case WM_APP_WINCAPTURE:
        if (wp == WindowCaptures::kService) {
            captures_.service();
            return 0;
        }
        if (captures_.fetchAll()) {
            // Окно сменило размер (развернули, прилепили к краю) — сменилось и его место: событий на это нет
            if (captures_.takeResized()) updateLayers();
            for (auto& b : backdrops_) b->update();
            for (auto& [mon, b] : wallBackdrops_) b->update();
            if (immersiveWaiting_) updateImmersive(); // кадр развёрнутого окна под строкой уже в фоне
            captures_.clearDirty();
            forDocks([](Dock& d) { d.windowFramesArrived(); });
            expose_.framesArrived();
            preview_.framesArrived();
        }
        maybeLogStats(cfg_.theme().statsLog);
        return 0;
    case WM_APP_AUDIO:
        if (wp == 3) {
            cc_.audioSessionsChanged(); // программа начала / перестала звучать — «Громкость программ»
            return 0;
        }
        if (wp == 2) {
            audio_.attachDefault();
            if(islandEvents_.wants(EventSource::Audio)) {
                auto name=audio_.deviceName();
                sendIslandEvent(EventSource::Audio,name.empty()?DeviceNames{}:DeviceNames{{name,name}});
            }
            spectrum_.deviceChanged();
            // attachDefault забыл громкости программ прежнего устройства: открытая панель «Звук» показывала их строки
            // дальше, а ползунки ничего не меняли — список заново
            cc_.audioSessionsChanged();
        } else if (wp == 0 && !cc_.isOpen()) {
            showVolumeHud(); // громкость меняли клавишами или другой программой
            // Сигнал громкости — только на клавиши (как у Mac), не на изменения из других программ; клавиши, которые взяла
            // оболочка (mediaKey), сигнал уже дали
            if (GetTickCount64() - mediaKeyAt_ > 400 && ((GetAsyncKeyState(VK_VOLUME_UP) | GetAsyncKeyState(VK_VOLUME_DOWN)) & 0x8000))
                uisound::volumeFeedback();
        }
        cc_.invalidate();
        for (auto& b : bars_) b->controlsChanged(); // «Звук» в строке меню — символ по громкости
        gallery_.refresh();
        return 0;
    case WM_APP_SPECTRUM:
        island_.spectrumChanged();
        return 0;
    case WM_APP_NOTIFY:
        if (wp == NotificationService::kAvailabilityChanged) {
            syncBannerOverride();
            if (!notices_.available() && noticesOn_ && !quitting_) island_.clearNotifications(true);
            return 0;
        }
        if (wp == 2) {
            // Уведомление не знает, куда вести (или активатор отказал): программу — вперёд, не запущена — запустить
            const auto aumid = notices_.takeFallback();
            if (!quitting_ && !aumid.empty() && !openMediaApp(aumid))
                ShellExecuteW(nullptr, L"open", (L"shell:AppsFolder\\" + aumid).c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            return 0;
        }
        if (wp == 3) {
            for (const auto& [request,ok]:notices_.takeReplies()) island_.replyResult(request,ok);
            return 0;
        }
        if (noticesOn_ && !quitting_) {
            island_.noticesChanged();
            if (bannersOn_ != (notices_.delivering() && cfg_.theme().island.replaceBanners)) syncBannerOverride();
        }
        return 0;
    case WM_APP_DOWNLOAD:
        if (downloadsOn_ && !sessionLocked_ && !quitting_) {
            if(wp==1 && steamOn_) island_.transferBatch(steamTransfers_.take());
            if(!wp) island_.downloadsChanged();
        }
        return 0;
    case WM_APP_PRIVACY: {
        const auto usage = privacyWatch_.state();
        for (auto& b : bars_) b->setPrivacy(usage.mic, usage.camera);
        island_.privacyChanged();
        return 0;
    }
    case WM_APP_KEYBOARD:
        // Разобрано — иначе страховка хука через 1,5 с сочла бы интерфейс зависшим и отдала бы Windows все клавиши
        // (Win+Shift+S открывал «Ножницы» после каждого отпускания Shift или Win)
        InputHooks::get().acknowledge();
        keyboardChanged(wp);
        return 0;
    case WM_APP_MEDIAKEY:
        InputHooks::get().acknowledge();
        mediaKey((DWORD)wp, lp == 1);
        return 0;
    case WM_APP_CAPTURE_KEY:
        captureKey(wp, lp);
        return 0;
    case WM_APP_CAPTURE: {
        if (auto result=freezeJobs_.take()) captureFrozen(result->tag,result->frames);
        return 0;
    }
    case WM_APP_CAPTURE_SAVED:
        captureSaved(shotWrites_.take());
        return 0;
    case WM_APP_RECORD_DONE:
        recordDone();
        return 0;
    case WM_APP_TEXT_FOUND:
        textFound(wp, lp);
        return 0;
    case WM_APP_TRANSLATED:
        translated(wp, lp);
        return 0;
    case WM_APP_MEDIA:
        if (media_.consumeTimelineOnly()) { island_.mediaChanged(true); return 0; }
        board_.updateMedia();
        island_.mediaChanged(false); // только положение в треке — оно нужно одному «Острову»
        InputHooks::get().setMediaSession(media_.state().has); // клавиши музыки — оболочке, пока есть что переключать
        cc_.mediaChanged();
        gallery_.refresh();
        for (auto& b : bars_) b->controlsChanged(); // «Исполняется», «Звук» «во время использования» — появляются, пока играет
        return 0;
    case WM_APP_RADIO:
        if(islandEvents_.wants(EventSource::Network) || islandEvents_.wants(EventSource::Bluetooth)) {
            auto net=net_.state();
            DeviceNames current;
            if(net.online) {
                if(net.ethernetUp()) current.emplace(L"eth",L"Ethernet");
                else if(!net.ssid.empty()) current.emplace(L"wifi:"+net.ssid,net.ssid);
                else current.emplace(L"online",lang::tr(L"Интернет"));
            }
            sendIslandEvent(EventSource::Network,std::move(current));
            if(islandEvents_.wants(EventSource::Bluetooth)) SetTimer(wnd_,kTimerAttached,650,nullptr);
        }
        controlsStateChanged(); // Wi-Fi/Bluetooth включили — плитки, открытая панель и строка меню обновляются
        return 0;
    case WM_APP_BRIGHTNESS:
        cc_.invalidate();
        gallery_.refresh();
        return 0;
    case WM_POWERBROADCAST:
        if(wp==PBT_APMSUSPEND) {
            if(captureState_==CaptureState::Recording) stopRecording();
            KillTimer(wnd_,kTimerSearchPower);searchPower_.cancel();
        }
        if (wp == PBT_APMPOWERSTATUSCHANGE) {
            controlsStateChanged(); // заряд, питание от сети — «Аккумулятор»
            if(islandEvents_.wants(EventSource::Power)) island_.powerChanged(); // подключили зарядку, заряд кончается — баннер острова
        }
        if (wp == PBT_APMRESUMEAUTOMATIC) {
            InputHooks::get().reinstall(); // Windows могла молча снять хуки клавиатуры и мыши (не уложились во время при пробуждении)
            brightness_.reprobe(); // после сна монитор отвечает на DDC/CI заново
            SetTimer(wnd_, kTimerAppBarCheck, kAppBarCheckMs, nullptr);
            island_.keepOnTop("resume");
            if(islandEvents_.wants(EventSource::Power)) island_.powerChanged(true);
            collectAccessories();
        }
        return TRUE;
    case WM_DEVICECHANGE:
        if((wp==DBT_DEVNODES_CHANGED || wp==DBT_DEVICEARRIVAL || wp==DBT_DEVICEREMOVECOMPLETE) &&
           (islandEvents_.wants(EventSource::Usb) || islandEvents_.wants(EventSource::Gamepad) || islandEvents_.wants(EventSource::Bluetooth))) {
            SetTimer(wnd_,kTimerAttached,550,nullptr);
            SetTimer(wnd_,kTimerAttachedLate,2500,nullptr); // драйвер и XInput могут появиться позже USB
        }
        break;
    case WM_APP_DEVICES:
        if(wp==DeviceLists::UsbDevices) {
            if(lp&2) sendIslandEvent(EventSource::Gamepad,devices_.accessories(DeviceLists::Gamepads));
            if(lp&1) sendIslandEvent(EventSource::Usb,devices_.accessories(DeviceLists::UsbDevices));
            return 0;
        }
        if(wp==DeviceLists::Bluetooth && islandEvents_.wants(EventSource::Bluetooth)) {
            DeviceNames paired;
            for(const auto& d:devices_.bluetooth()) if(d.connected) paired.emplace(d.address,d.name);
            sendIslandEvent(EventSource::Bluetooth,std::move(paired));
        }
        cc_.devicesChanged();
        return 0;
    case WM_APP_NATIVEMENU:
        onNativeMenu(wp, (uint64_t)lp);
        return 0;
    case WM_APP_STATS:
        for (auto& b : bars_) b->statsChanged();
        cc_.statsChanged();
        if (gallery_.isOpen()) gallery_.refresh();
        requestFrame();
        return 0;
    case WM_APP_DESKTOP_RCLICK:
        InputHooks::get().acknowledge();
        if (wp == 2) desktopMenu_.passedToWindows((int)lp); // хук отдал клик Windows сам — только в журнал
        else desktopMenu_.rightClick(POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)}, wp == 1); // 1 — клавиша меню или Shift+F10
        return 0;
    case WM_APP_DESKTOP:
        desktopMenu_.onWorker(lp);
        return 0;
    case WM_APP_SHELF_NEAR: {
        InputHooks::get().acknowledge();
        if (!ready_ || sessionLocked_ || quitting_ || displayUpdating_ || captureSessionOn_ || !(GetAsyncKeyState(VK_LBUTTON)&0x8000)) return 0;
        GUITHREADINFO gui{sizeof(gui)};
        if(GetGUIThreadInfo(0,&gui) && (gui.flags&(GUI_INMOVESIZE|GUI_INMENUMODE|GUI_SYSTEMMENUMODE|GUI_POPUPMENUMODE))) return 0;
        POINT point{};
        if(GetCursorPos(&point)) if(auto bar=barAt(point)) island_.openShelfPad(point,bar->monitor());
        return 0;
    }
    case WM_APP_MENU_POINTER: {
        const auto input=InputHooks::get().takeMenuPointer(wp,lp);
        if(input.message) {
            if(input.popup) GlassPopup::onGlobalMouse(input.message,input.point);
            else menus_.onHookMouse(input.message,input.point,input.opener);
        }
        return 0;
    }
    case WM_APP_HOOK_MOUSE: {
        InputHooks::get().acknowledge();
        if (wp == WM_MOUSEMOVE) InputHooks::get().moveConsumed();
        POINT pt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        // Пока открыто стеклянное меню (например, «Закрепить» из окна трея), клик по меню не должен
        // закрывать окно под ним — меню само закроется по клику мимо
        const bool menuOpen = menus_.tracking();
        menus_.onHookMouse(wp, pt);
        if (!menuOpen) GlassPopup::onGlobalMouse(wp, pt);
        if (wp == WM_MOUSEMOVE) spotlight_.pointerMoved(); // повели мышью — кнопки режимов Spotlight
        return 0;
    }
    case WM_APP_SPOT_QUERY:
        if(!quitting_) spotlight_.toolsReady();
        return 0;
    case WM_APP_SEARCH:
        spotlight_.filesReady((uint64_t)wp);
        return 0;
    case WM_APP_CLIPBOARD:
        spotlight_.clipboardReady();
        return 0;
    case WM_APP_BROWSE:
        spotlight_.readRecentReply();
        return 0;
    case WM_APP_HOOK_KEY:
        InputHooks::get().acknowledge();
        menus_.onHookKey((DWORD)wp);
        return 0;
    case WM_APP_QUICKLOOK:
        if (!quitting_) quickLook_.deliver();
        return 0;
    case WM_APP_ICON_READY:
        icons_.deliver([this](uint64_t id, IconImage img) {
            bool dock = false;
            forDocks([&](Dock& d) { dock = dock || d.onIconReady(id, img); });
            if (!dock && !board_.iconReady(id,img) && !mission_.iconReady(id,img) && !island_.iconReady(id,img) && !stack_.onIconReady(id,img) && !cc_.onIconReady(id,img)) spotlight_.onIconReady(id,img);
        });
        return 0;
    case WM_HOTKEY:
        if (wp == kHotkeyQuit) PostMessageW(wnd_, WM_CLOSE, 0, 0);
        if (wp == kHotkeyRestart) restart();
        if (wp == kHotkeySpotlight || wp == kHotkeySpotlightAlt) toggleSpotlight();
        if (wp == kHotkeyIsland) island_.toggleFromKeyboard();
        return 0;
    case WM_APP_BOARD_CHANGED: {
        PIDLIST_ABSOLUTE* pidls=nullptr;LONG change=0;
        if(auto lock=SHChangeNotification_Lock((HANDLE)wp,DWORD(lp),&pidls,&change)) SHChangeNotification_Unlock(lock);
        board_.refreshFiles();return 0;
    }
    case WM_APP_BOARD_SETTINGS:
        if(!boardPending_.empty() && ready_ && !sessionLocked_ && !quitting_ && systemTouchAllowed()) {
            auto pending=std::move(boardPending_);boardPending_.clear();
            for(auto& [key,value]:pending) cfg_.setUser(key,std::move(value));
            reloadConfig();
        }
        return 0;
    case WM_TIMER:
        if(wp==DesktopBoard::timer) {if(ready_ && !displayUpdating_ && !sessionLocked_ && !quitting_) board_.service();return 0;}
        if(wp==kTimerSearchPower) {searchPowerDue();return 0;}
        if(wp==kTimerAttached || wp==kTimerAttachedLate) {
            KillTimer(wnd_,wp);
            collectAccessories();
            return 0;
        }
        if (captures_.takePruneTimer(wp)) {
            if (!quitting_) updateLayers();
            return 0;
        }
        if (captureTimer(wp)) return 0;
        if (wp == kTimerDisplays) {
            KillTimer(wnd_, wp);
            displayPending_ = true;
        } else if (wp == kTimerUserFile) {
            KillTimer(wnd_,wp);
            if (ready_ && !quitting_ && cfg_.userFileChanged()) reloadConfig();
        } else if (wp == kTimerReload) {
            KillTimer(wnd_, kTimerReload);
            reloadConfig();
        } else if (wp == kTimerLayoutLabel) {
            KillTimer(wnd_, wp);
            refreshKeyboardLayout(true);
        } else if (wp == kTimerKeyboard) {
            KillTimer(wnd_, wp);
            checkLayout();
        } else if (wp == kTimerCaps) {
            KillTimer(wnd_, wp);
            // Состояние клавиатуры — у активного окна (у потока оболочки оно своё): на миг присоединиться к его вводу
            HWND fg = GetForegroundWindow();
            const DWORD tid = fg ? GetWindowThreadProcessId(fg, nullptr) : 0;
            const DWORD self = GetCurrentThreadId();
            const bool attached = tid && tid != self && AttachThreadInput(self, tid, TRUE);
            const bool on = (GetKeyState(VK_CAPITAL) & 1) != 0;
            if (attached) AttachThreadInput(self, tid, FALSE);
            island_.showHud(Island::Hud::CapsLock, on ? 1.0f : 0.0f, false, on ? lang::tr(L"Caps Lock включён") : lang::tr(L"Caps Lock выключен"));
        } else if (wp == kTimerDockMove) {
            KillTimer(wnd_, kTimerDockMove);
            if (HMONITOR to = dockMoveTo_) {
                dockMoveTo_ = nullptr;
                moveDockTo(to);
            }
        } else if (wp == kTimerHotkeyRetry) {
            retrySpotlightHotkey();
        } else if (wp == kTimerTrackpadBattery) {
            gate_.requestBattery();
        } else if (wp == kTimerAppBarCheck) {
            KillTimer(wnd_, kTimerAppBarCheck);
            scheduleMonitorCheck();
            taskbar_.enforceAutoHide("after explorer, display or sleep");
            AppBar::verifyAll("after explorer, display or sleep");
        } else if (wp == kTimerAdopt) {
            KillTimer(wnd_, kTimerAdopt);
            adoptMinimized();
        } else if (wp == kTimerRetop) {
            retop();
        } else if (wp == kTimerGenie) {
            // Окно так и не свернули (отпустили мимо кнопки) — его анимации Windows снова как были
            bool waiting = false;
            forDocks([&waiting](Dock& d) { waiting |= d.expireMinimizePrepare(); });
            if (!waiting) {
                KillTimer(wnd_, kTimerGenie);
                if (buttonPress_.learned && buttonPress_.root && !IsIconic(buttonPress_.root)) minimizeButtonMissed(buttonPress_.root);
                forDocks([](Dock& d) { d.endUnderlay(); });
            }
        } else if (wp == kTimerSnapshot) {
            KillTimer(wnd_, kTimerSnapshot);
            if (opts_.hover >= 0) dock_.simulateHover(opts_.hover);
            if (opts_.openMenu >= 0 && !bars_.empty()) menus_.openFromBar(bars_.front().get(), opts_.openMenu);
            if (!opts_.desktopMenu.empty()) {
                // Меню рабочего стола в точке — по данным, без Проводника (сравнение с кадрами Mac)
                int x = 0, y = 0;
                wchar_t kind[16] = L"";
                swscanf_s(opts_.desktopMenu.c_str(), L"%d,%d,%15s", &x, &y, kind, (unsigned)std::size(kind));
                DesktopMenu::Context c;
                c.ok = true;
                c.point = POINT{x, y};
                c.widgets = true;
                c.desktopPath = desk::desktopPath();
                if (std::wstring(kind) == L"folder") {
                    desk::Item it;
                    it.name = lang::trc(L"имя", L"Новая папка");
                    it.path = it.parsing = c.desktopPath + L"\\" + it.name;
                    it.folder = it.fileSystem = true;
                    c.items = {it};
                }
                if (MenuBar* bar = barAt(c.point)) menus_.openAt(desktopMenu_.build(c), c.point, bar->monitor(), bar->backdrop(), MenuPlace::Below, x);
                if (std::wstring(kind) == L"sort") {
                    for (int i = 0; i < 5; ++i) menus_.testKey(VK_DOWN);
                    menus_.testKey(VK_RIGHT);
                }
            }
            // Переключатель программ (сравнение с Mac на тех же обоях): выбрана вторая программа, как после Alt+Tab
            if (!opts_.openSwitcher.empty()) {
                std::vector<AppSwitcher::App> all = switcherApps(dockMonitor_), apps;
                if (opts_.openSwitcher == L"*") {
                    apps = std::move(all);
                } else {
                    const std::wstring list = toLower(opts_.openSwitcher) + L",";
                    for (size_t at = 0, comma; (comma = list.find(L',', at)) != std::wstring::npos; at = comma + 1) {
                        const std::wstring want = list.substr(at, comma - at);
                        for (auto& a : all)
                            if (!want.empty() && a.tile && toLower(a.name).rfind(want, 0) == 0) {
                                apps.push_back(a);
                                break;
                            }
                    }
                }
                switcherMonitor_ = dockMonitor_;
                switcher_.begin(std::move(apps), dockMonitor_, backdropFor(dockMonitor_.handle), 1);
            }
            // «Остров» с примером: своя «музыка», уведомления, полка — системные не мешают
            if (!opts_.openIsland.empty()) {
                MediaState demo;
                demo.has = demo.playing = demo.canPrevious = demo.canNext = demo.canSeek = true;
                demo.title = lang::tr(L"Тестовая песня с длинным названием");
                demo.artist = lang::tr(L"Исполнитель");
                demo.position = 72;
                demo.duration = 214;
                demo.positionAt = GetTickCount64();
                demo.artworkSerial = 1;
                if (!opts_.islandArt.empty()) island_.testSetArtFile(opts_.islandArt, demo);
                island_.testReset();
                island_.testSetMedia(std::move(demo));
                island_.testReset();
                island_.testSetWave(0.8f);
                const std::wstring& v = opts_.openIsland;
                const std::wstring exe = exeDir() + L"\\TahoeShell.exe";
                if (v == L"shelf" || v == L"drop" || v == L"tabs")
                    island_.testShelfAdd({exe, opts_.configDir, opts_.configDir + L"\\theme.json", opts_.configDir + L"\\lang\\en.json"});
                if (v == L"shelf") {
                    // Длинные имена — как у снимков и документов (перенос в две строки, «…» в середине): пустые файлы во временной папке
                    wchar_t temp[MAX_PATH]{};
                    GetTempPathW(MAX_PATH, temp);
                    std::vector<std::wstring> names;
                    for (const wchar_t* n : {L"Снимок экрана 2026-11-03 в 14.32.05.png", L"Договор аренды квартиры 2026.pdf"}) {
                        const std::wstring p = std::wstring(temp) + lang::tr(n);
                        CloseHandle(CreateFileW(p.c_str(), GENERIC_WRITE, 0, nullptr, OPEN_ALWAYS, FILE_ATTRIBUTE_NORMAL, nullptr));
                        names.push_back(p);
                    }
                    island_.testShelfAdd(names);
                }
                if (v == L"notices-many") {
                    // Уведомлений больше, чем строк на странице: видно ли, что ниже есть ещё
                    const wchar_t* who[5][3] = {{L"Telegram", L"Анна", L"Созвон через 10 минут"}, {L"Discord", L"Сервер · общий", L"Кто сегодня играет?"},
                                                {L"Почта", L"Билеты", L"Ваш заказ подтверждён"}, {L"Telegram", L"Мама", L"Позвони, как будешь свободен"},
                                                {L"Discord", L"Друзья", L"Новое сообщение"}};
                    for (int i = 0; i < 5; ++i) {
                        Notice n;
                        n.id = 20 + i;
                        n.aumid = i % 2 ? L"com.squirrel.Discord.Discord" : L"TelegramDesktop";
                        n.app = lang::tr(who[i][0]);
                        n.title = lang::tr(who[i][1]);
                        n.body = lang::tr(who[i][2]);
                        n.time = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                        island_.testNotice(n);
                    }
                    island_.testReset();
                    for (int i = 0; i < 5; ++i) {
                        Notice n;
                        n.id = 20 + i;
                        n.aumid = i % 2 ? L"com.squirrel.Discord.Discord" : L"TelegramDesktop";
                        n.app = lang::tr(who[i][0]);
                        n.title = lang::tr(who[i][1]);
                        n.body = lang::tr(who[i][2]);
                        n.time = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                        island_.testNotice(n);
                    }
                }
                if (v == L"notices" || v == L"banner" || v == L"tabs") {
                    Notice anna;
                    anna.id = 1;
                    anna.aumid = L"TelegramDesktop";
                    anna.app = L"Telegram";
                    anna.title = lang::tr(L"Анна");
                    anna.body = lang::tr(L"Созвон через 10 минут, ссылку пришлю сюда");
                    anna.time = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
                    // --island-art — и фото Анны: так Telegram кладёт фото отправителя (круг)
                    if (!opts_.islandArt.empty()) noticePhotoFromFile(opts_.islandArt, true, anna);
                    island_.testNotice(anna);
                    if (v == L"notices") {
                        Notice n;
                        n.id = 2;
                        n.aumid = L"com.squirrel.Discord.Discord";
                        n.app = L"Discord";
                        n.title = lang::tr(L"Сервер · общий");
                        n.body = lang::tr(L"Кто сегодня играет?");
                        n.time = anna.time;
                        island_.testNotice(n);
                        island_.testReset();
                        island_.testNotice(n);
                        island_.testNotice(anna);
                    }
                }
                if (v == L"timer" || v == L"split") island_.testTimer(4 * 60 + 59);
                if (v.rfind(L"capture-live", 0) == 0) {
                    // Плашка снимка «вживую» с примером состояния; -style, -shapes … -recents — окошко открыто; film — окошко цвета
                    // по кадрам
                    Island::LiveState st;
                    st.tool = (int)MarkupDoc::Tool::Select;
                    st.canUndo = true;
                    // Недавних в примере — 4; цифра в конце (capture-live-recents2) — столько
                    std::wstring vv = v;
                    int nRecent = 4;
                    if (!vv.empty() && iswdigit(vv.back())) {
                        nRecent = vv.back() - L'0';
                        vv.pop_back();
                    }
                    std::vector<Island::LiveThumb> recents;
                    for (int i = 0; i < nRecent; ++i) recents.push_back(Island::LiveThumb{{}, 0, 0, L"14:0" + std::to_wstring(5 - i)});
                    static const std::pair<const wchar_t*, int> pops[] = {{L"-style", 1}, {L"-shapes", 2}, {L"-blur", 3}, {L"-more", 4},
                                                                          {L"-censor", 5}, {L"-record", 6}, {L"-recents", 7}};
                    int open = 0;
                    for (const auto& [suffix, k] : pops)
                        if (vv == std::wstring(L"capture-live") + suffix) open = k;
                    if (open == 2) st.tool = (int)MarkupDoc::Tool::Rect;
                    if (open == 3) st.tool = (int)MarkupDoc::Tool::Blur;
                    island_.captureLive(st);
                    island_.captureLiveRecents(recents);
                    if (open) island_.testLiveOpen(open);
                }
                if (v == L"recording") island_.recordStarted(); // идёт запись: точка, время, «стоп»
                if (v == L"hud") island_.showHud(Island::Hud::Volume, 0.62f, false, L"");
                if (v == L"layout") island_.showHud(Island::Hud::Layout, 1, false, L"Русский"); // подсказка раскладки (имя языка на нём самом)
                if (v == L"caps") island_.showHud(Island::Hud::CapsLock, 1, false, L"");
                if (v == L"download") {
                    DownloadItem d;
                    d.key = L"demo";
                    d.name = L"Tahoe.zip";
                    d.bytes = 34u << 20;
                    d.changedAt = GetTickCount64();
                    island_.downloadProgress(d);
                }
                if (v == L"download-done") { // загрузка закончилась — баннер с файлом
                    DownloadItem d;
                    d.key = L"demo";
                    d.name = L"Tahoe.zip";
                    d.bytes = 34u << 20;
                    d.done = true;
                    d.path = exe;
                    island_.downloadProgress(d);
                }
                if (v == L"charging") island_.testCharging(0.64f);
                // Готовый снимок: миниатюра — из --island-art (любая картинка), подпись — как у настоящего («Сохранён в …»)
                if (v == L"shot")
                    island_.screenshotSaved(opts_.islandArt.empty() ? exe : opts_.islandArt, true, lang::trf(L"Сохранён в «{0}»", {L"Screenshots"}));
                using V = Island::View;
                using P = Island::Page;
                // Несколько страниц (музыка, полка, уведомления) — шапка с переключателем; пришло ещё одно уведомление, пока
                // раскрыта музыка, — синяя точка у колокольчика
                if (opts_.islandDemo) {
                    // Живая проверка: остров как в жизни — свёрнут, страницы ждут курсора; «peek» — песня сменится сама
                    island_.testSetDemo(true);
                    if (v == L"peek") SetTimer(wnd_, kTimerDemoPeek, 2500, nullptr);
                } else if (v == L"tabs") {
                    island_.testOpen(V::Expanded, P::Media);
                    Notice more;
                    more.id = 3;
                    more.aumid = L"TelegramDesktop";
                    more.app = L"Telegram";
                    more.title = lang::tr(L"Анна");
                    more.body = lang::tr(L"Созвон через 10 минут, ссылку пришлю сюда");
                    island_.testNotice(more);
                } else if (v == L"expanded" || v == L"media") island_.testOpen(V::Expanded, P::Media);
                else if (v == L"shelf") island_.testOpen(V::Expanded, P::Shelf);
                else if (v == L"shelf1") { // полка — единственная страница (музыки нет): в шапке её название и «Очистить»
                    island_.testSetMedia(MediaState{});
                    island_.testShelfAdd({exe, opts_.configDir, opts_.configDir + L"\\theme.json"});
                    island_.testOpen(V::Expanded, P::Shelf);
                }
                else if (v == L"notices" || v == L"notices-many") island_.testOpen(V::Expanded, P::Notices);
                else if (v == L"timer1" || v == L"picker1") { // таймер — единственная страница (музыки нет): без шапки, как у Apple
                    island_.testSetMedia(MediaState{});
                    if (v == L"timer1") island_.testTimer(14 * 60 + 59.5);
                    else island_.openPage(Island::Page::Timer);
                    island_.testOpen(V::Expanded, P::Timer);
                }
                else if (v == L"timer" || v == L"picker") island_.testOpen(V::Expanded, P::Timer);
                else if (v == L"drop") island_.testOpen(V::Drop);
                else if (v == L"peek") {
                    MediaState next;
                    next.has = next.playing = true;
                    next.title = lang::tr(L"Следующая песня");
                    next.artist = lang::tr(L"Исполнитель");
                    next.artworkSerial = 1;
                    if (!opts_.islandArt.empty()) island_.testSetArtFile(opts_.islandArt, next);
                    island_.testSetMedia(std::move(next));
                } else island_.testOpen(V::Compact);
                // Курсор над точкой (кнопка, плитка, «×», вкладка): подсветка под курсором — на снимке. Позже, когда вид
                // проявился: переключатель в шапке ловит мышь, только когда шапка видна
                if (!opts_.islandHover.empty()) SetTimer(wnd_, kTimerSnapshotHover, 350, nullptr);
                if (opts_.islandDemo) return 0;
            }
            // Пункт управления (сравнение с Mac на тех же обоях): сетка — сразу, подробная панель — когда сетка встала
            if (!opts_.openCc.empty() && !bars_.empty()) {
                if (!cc_.isOpen()) toggleControlCenter(bars_.front().get());
                if (opts_.openCc != L"grid") {
                    SetTimer(wnd_, kTimerSnapshotCc, 700, nullptr);
                    return 0;
                }
            }
            SetTimer(wnd_, kTimerSnapshotShoot, 600, nullptr); // даём анимациям доиграть
        } else if (wp == kTimerSnapshotQuit) {
            KillTimer(wnd_, kTimerSnapshotQuit);
            TLOG("snapshot: not every window rendered in 5 s — exiting anyway");
            PostMessageW(wnd_, WM_CLOSE, 0, 0);
        } else if (wp == kTimerDemoPeek) {
            KillTimer(wnd_, kTimerDemoPeek);
            MediaState next;
            next.has = next.playing = next.canPrevious = next.canNext = next.canSeek = true;
            next.title = lang::tr(L"Следующая песня");
            next.artist = lang::tr(L"Исполнитель");
            next.duration = 187;
            next.positionAt = GetTickCount64();
            next.artworkSerial = 2;
            if (!opts_.islandArt.empty()) island_.testSetArtFile(opts_.islandArt, next);
            island_.testSetMedia(std::move(next));
        } else if (wp == kTimerDemoQuit) {
            KillTimer(wnd_, kTimerDemoQuit);
            TLOG("island demo: time is up");
            PostMessageW(wnd_, WM_CLOSE, 0, 0);
        } else if (wp == kTimerSnapshotHover) {
            KillTimer(wnd_, kTimerSnapshotHover);
            for (int i = 0; i < 2; ++i) { // второй раз — уже над тем, что появилось под курсором («×» плитки)
                const POINT h = island_.testPoint(narrow(opts_.islandHover).c_str());
                island_.testMouse(WM_MOUSEMOVE, (float)h.x, (float)h.y);
            }
        } else if (wp == kTimerSnapshotCc) {
            KillTimer(wnd_, kTimerSnapshotCc);
            using Id = ControlCenter::Id;
            const std::wstring& d = opts_.openCc;
            if (d == L"about") { // «Об этом компьютере» (меню-логотип) — на мониторе под курсором
                cc_.hide(false);
                showAbout();
                SetTimer(wnd_, kTimerSnapshotShoot, 1000, nullptr);
                return 0;
            }
            if (d == L"stats" && !bars_.empty()) { // «Система» — своё меню под элементом строки меню
                MenuBar* b = bars_.front().get();
                const LONG x = b->monitor().rect.right - 400;
                menuBarControl(b, ControlId::SystemStats, RECT{x, b->monitor().rect.top, x + 160, b->screenBottom()});
                SetTimer(wnd_, kTimerSnapshotShoot, 1500, nullptr);
                return 0;
            }
            cc_.testOpenDetail(d == L"wifi" ? Id::WiFi : d == L"sound" ? Id::Sound : d == L"display" ? Id::Display
                                                                                     : d == L"bluetooth" ? Id::Bluetooth
                                                                                     : d == L"ethernet" ? Id::Ethernet : Id::None);
            SetTimer(wnd_, kTimerSnapshotShoot, 1500, nullptr);
        } else if (wp == kTimerTrayResync) {
            // [M] Ответы программ на рассылку (каждая заново регистрирует значки) поток окон разбирает ~0.2 с — посреди
            // анимации это заморозка: «Джинн» встал на 220 мс (журнал пользователя, Win+D). Идёт анимация — позже
            if (clock_.running()) {
                SetTimer(wnd_, kTimerTrayResync, 1000, nullptr);
                return 0;
            }
            KillTimer(wnd_, kTimerTrayResync);
            trayResyncAt_ = GetTickCount64();
            trayHost_.resync();
        } else if (wp == kTimerControls) {
            KillTimer(wnd_, kTimerControls);
            controls_.refresh();
            controlsStateChanged();
        } else if (wp == kTimerSelfTest) {
            KillTimer(wnd_, kTimerSelfTest);
            runSelfTestStep();
        } else if (wp == kTimerSnapshotShoot) {
            KillTimer(wnd_, kTimerSnapshotShoot);
            // Снимки: Dock, строка меню, открытое меню (и подменю); выходим, когда готовы все
            const bool sub = menus_.depth() > 1;
            const bool cc = cc_.isOpen();
            const bool sw = switcher_.panelShown();
            const bool about = about_.isOpen();
            const bool island = island_.isOpen();
            auto remaining = std::make_shared<int>((sub ? 4 : 3) + (cc ? 1 : 0) + (sw ? 1 : 0) + (about ? 1 : 0) + (island ? 1 : 0));
            if (opts_.exitAfter) SetTimer(wnd_, kTimerSnapshotQuit, 5000, nullptr);
            auto done = [this, remaining] {
                if (--*remaining == 0 && opts_.exitAfter) PostMessageW(wnd_, WM_CLOSE, 0, 0);
            };
            std::wstring base = opts_.snapshotPath;
            if (base.size() > 4 && toLower(base.substr(base.size() - 4)) == L".png") base.resize(base.size() - 4);
            dock_.requestSnapshot(base + L".png", done);
            if (!bars_.empty()) bars_.front()->requestSnapshot(base + L"-menubar.png", done);
            else done();
            menus_.requestSnapshot(base + L"-menu.png", done);
            if (sub) menus_.requestSnapshot(base + L"-submenu.png", done, 1);
            if (sw) {
                switcher_.requestSnapshot(base + L"-switcher.png", done);
                if (FILE* f = nullptr; _wfopen_s(&f, (base + L"-switcher.txt").c_str(), L"w") == 0 && f) {
                    const RECT& w = switcher_.windowRect();
                    const RECT& c = switcher_.contentRect();
                    fprintf(f, "window %ld %ld %ld %ld\ncontent %ld %ld %ld %ld\n", w.left, w.top, w.right, w.bottom, c.left, c.top,
                            c.right, c.bottom);
                    fclose(f);
                }
            }
            if (about) about_.requestSnapshot(base + L"-about.png", done);
            if (island && opts_.openIsland.rfind(L"capture-live-film", 0) == 0) {
                // Окошко плашки «вживую» по кадрам (60 к/с): закрыто 0.67 с (остров успокаивается после появления),
                // выплёскивается 0.8 с, держится, втягивается 0.6 с → -island-NNN.png. Какое — по концу имени
                // (capture-live-film-more, …-recents2); без него — цвет и толщина
                static const std::pair<const wchar_t*, int> kinds[] = {{L"-style", 1}, {L"-shapes", 2}, {L"-blur", 3}, {L"-more", 4},
                                                                       {L"-censor", 5}, {L"-record", 6}, {L"-recents", 7}};
                std::wstring rest = opts_.openIsland.substr(wcslen(L"capture-live-film"));
                while (!rest.empty() && iswdigit(rest.back())) rest.pop_back();
                int kind = 1;
                for (const auto& [suffix, k] : kinds)
                    if (rest == suffix) kind = k;
                SetTimer(wnd_, kTimerSnapshotQuit, 30000, nullptr);
                auto frame = std::make_shared<std::function<void(int)>>();
                *frame = [this, base, done, frame, kind](int i) {
                    constexpr int kPre = 40, kOpen = 48, kHold = 4, kClose = 36;
                    if (i >= kPre + kOpen + kHold + kClose) {
                        done();
                        return;
                    }
                    if (i < kPre) island_.testLivePop(kind, false, 2.0f);
                    else if (i < kPre + kOpen) island_.testLivePop(kind, true, (i - kPre) / 60.0f);
                    else if (i < kPre + kOpen + kHold) island_.testLivePop(kind, true, 2.0f);
                    else island_.testLivePop(kind, false, (i - kPre - kOpen - kHold) / 60.0f);
                    wchar_t name[32];
                    swprintf_s(name, L"-island-%03d.png", i);
                    island_.requestSnapshot(base + name, [frame, i] { (*frame)(i + 1); });
                };
                (*frame)(0);
            } else if (island) island_.requestSnapshot(base + L"-island.png", done);
            if (cc) {
                cc_.requestSnapshot(base + L"-cc.png", done);
                if (FILE* f = nullptr; _wfopen_s(&f, (base + L"-cc.txt").c_str(), L"w") == 0 && f) {
                    const RECT& w = cc_.windowRect();
                    const RECT& c = cc_.contentRect();
                    fprintf(f, "window %ld %ld %ld %ld\ncontent %ld %ld %ld %ld\n", w.left, w.top, w.right, w.bottom, c.left, c.top,
                            c.right, c.bottom);
                    fclose(f);
                }
            }
            // Где панели на экране (содержимое без поля под тень) — чтобы наложить снимок на кадр Mac
            if (FILE* f = nullptr; _wfopen_s(&f, (base + L"-menu.txt").c_str(), L"w") == 0 && f) {
                for (int l = 0; l < menus_.depth(); ++l)
                    if (MenuPanel* p = menus_.panelAt(l)) {
                        const RECT& r = p->contentRect();
                        fprintf(f, "%d %ld %ld %ld %ld\n", l, r.left, r.top, r.right, r.bottom);
                    }
                fprintf(f, "dock %ld\n", dock_.platterTop()); // верх плашки Dock (−1 — спрятан)
                RECT dw{}; // окно Dock на экране — где лежит снимок <снимок>.png (сравнение с Mac на тех же обоях)
                if (dock_.visualWindow() && GetWindowRect(dock_.visualWindow(), &dw))
                    fprintf(f, "dockwin %ld %ld %ld %ld\n", dw.left, dw.top, dw.right, dw.bottom);
                fclose(f);
            }
        }
        return 0;
    case WM_INPUTLANGCHANGE:
        if (ready_) refreshKeyboardLayout(true);
        return DefWindowProcW(wnd_, msg, wp, lp);
    case WM_SETTINGCHANGE:
        if (!ready_) return 0; // во время запуска (см. ready_)
        island_.settingsChanged(); // «Показывать анимацию» могли переключить
        if (wp==SPI_SETCLIENTAREAANIMATION) {
            if (!windowMotionAllowed(cfg_.motion().windowTransition.respectWindows)) transition_.cancel();
            publishMotion(CloseResult::Ready);
        }
        // Выключение автоскрытия панели задач приходит сюда же («TraySettings», смена рабочей области) — раньше всего
        // остального: резервы строки меню и Dock считаются по рабочей области без места панели
        taskbar_.enforceAutoHide(lp ? narrow(reinterpret_cast<const wchar_t*>(lp)).c_str() : "settings changed");
        if (wp == SPI_SETDESKWALLPAPER) {
            board_.wallpaperChanged();
            for (auto& b : backdrops_) {
                b->reloadWallpaper();
                b->update();
            }
            // Фоны «только рабочий стол» перечитают обои, когда понадобятся (deskBackdrop): здесь — только отметка, без
            // вызовов в Проводник посреди обхода списка
            for (const auto& wall : wallBackdrops_)
                if (std::find(wallStale_.begin(), wallStale_.end(), wall.first) == wallStale_.end()) wallStale_.push_back(wall.first);
        }
        if (lp && wcscmp(reinterpret_cast<const wchar_t*>(lp), L"ImmersiveColorSet") == 0) {
            const bool wasDark=cfg_.isDark();
            cfg_.refreshAppearance();
            appearanceChanged(wasDark);
            forDocks([](Dock& d) { d.applyConfig(); });
            for (auto& b : bars_) b->applyConfig();
            controlsStateChanged(); // «Тёмный режим» в Пункте управления, галерее и строке меню
        }
        if (wp == SPI_SETSTICKYKEYS) controlsStateChanged();
        if (wp == SPI_SETLANGTOGGLE || wp == SPI_SETDEFAULTINPUTLANG) refreshKeyboardLayout(true);
        scheduleMonitorCheck();
        if (wp == SPI_SETWORKAREA && !displayUpdating_) {
            AppBar::verifyAll("work area changed");
            forDocks([](Dock& d) { d.workAreaChanged(); });
        }
        return 0;
    case WM_DPICHANGED:
    case WM_APP_MONITOR_DPI:
    case WM_DISPLAYCHANGE:
        if (ready_) {
            scheduleMonitorCheck();
            SetTimer(wnd_, kTimerAppBarCheck, kAppBarCheckMs, nullptr);
        }
        return 0;
    case WM_WTSSESSION_CHANGE: {
        if (wp==WTS_SESSION_LOCK) lockScreen_=true;
        if (wp==WTS_SESSION_UNLOCK) lockScreen_=false;
        if (wp==WTS_CONSOLE_DISCONNECT || wp==WTS_REMOTE_DISCONNECT) disconnected_=true;
        if (wp==WTS_CONSOLE_CONNECT || wp==WTS_REMOTE_CONNECT || wp==WTS_SESSION_UNLOCK) disconnected_=false;
        setSessionLocked(lockScreen_ || disconnected_);
        if (wp == WTS_SESSION_UNLOCK) {
            InputHooks::get().reinstall();
            refreshKeyboardLayout(true);
            scheduleMonitorCheck();
        }
        return 0;
    }
    case WM_QUERYENDSESSION:
        return TRUE;
    case WM_ENDSESSION:
        if (wp) {
            quitting_ = true;
            taskbar_.restore();
            // И баннеры уведомлений программ (запись в реестре, тот же возврат, что при выходе): после WM_ENDSESSION процесс
            // завершают без shutdown — баннеры Windows оставались выключенными до следующего запуска оболочки
            if (bannersOn_) sysover::restoreBanners();
            bannersOn_ = false;
        }
        return 0;
    case WM_APP_SWITCHER:
        InputHooks::get().acknowledge();
        appSwitcherKey(wp);
        return 0;
    case WM_APP_COMMIT:
        dev_.flushCommit(); // модальный цикл (перетаскивание, системное меню): главного цикла нет
        return 0;
    case WM_APP_DEVICELOST:
        // Видеодрайвер сбросился или обновился: Dock и строка меню на старом устройстве больше не рисуются. Выходим с
        // особым кодом — watchdog сразу запустит заново, с новым устройством (панель задач Windows мелькнёт на миг).
        // Самопроверка и снимки только пишут это в лог
        if (!opts_.selfTestDir.empty() || !opts_.snapshotPath.empty()) return 0;
        exitCode_ = (int)kExitDeviceLost;
        quitting_ = true;
        PostQuitMessage(0);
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
        HANDLE handles[5];
        DWORD n = 0;
        handles[n++] = clock_.tickEvent();
        DWORD cfgIndex = MAXDWORD, shaderIndex = MAXDWORD, userIndex = MAXDWORD;
        if (configWatch_ != INVALID_HANDLE_VALUE) { cfgIndex = n; handles[n++] = configWatch_; }
        if (shaderWatch_ != INVALID_HANDLE_VALUE) { shaderIndex = n; handles[n++] = shaderWatch_; }
        if (userWatch_ != INVALID_HANDLE_VALUE) { userIndex=n; handles[n++]=userWatch_; }
        const DWORD memoryIndex=n;
        if (auto event=memory_.next()) handles[n++]=event;
        DWORD r = MsgWaitForMultipleObjectsEx(n, handles, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (r == WAIT_OBJECT_0) {
            frame();
            dev_.flushCommit(); // все окна кадра — композитору разом
        } else if (r == WAIT_FAILED) {
            TLOG("app: message wait failed %lu", GetLastError());
            shutdown();
            return 2;
        } else if (memoryIndex<n && r==WAIT_OBJECT_0+memoryIndex && memory_.signaled(handles[memoryIndex])) {
            const bool low=memory_.constrained();
            TLOG("app: available physical memory %s",low?"low":"recovered");
            captures_.conserve(low);
            syncBoard();
            if (low) {
                previewWarm_.clear();
                forDocks([](Dock& d) { d.releaseFrameCache(); });
                trimIdle_=true;
            }
            if (!sessionLocked_) {
                armActive(GetForegroundWindow());
                updateLayers();
            }
        } else if (userIndex<n && r==WAIT_OBJECT_0+userIndex) {
            if (!FindNextChangeNotification(userWatch_)) {
                FindCloseChangeNotification(userWatch_);
                userWatch_=INVALID_HANDLE_VALUE;
            }
            if (cfg_.userFileChanged()) SetTimer(wnd_,kTimerUserFile,90,nullptr);
        } else if ((cfgIndex < n && r == WAIT_OBJECT_0 + cfgIndex) || (shaderIndex < n && r == WAIT_OBJECT_0 + shaderIndex)) {
            if (!FindNextChangeNotification(handles[r - WAIT_OBJECT_0])) {
                auto& watch = r == WAIT_OBJECT_0 + cfgIndex ? configWatch_ : shaderWatch_;
                FindCloseChangeNotification(watch);
                watch = INVALID_HANDLE_VALUE;
            }
            // Редакторы сохраняют файл в несколько шагов — ждём, пока запись закончится
            SetTimer(wnd_, kTimerReload, 150, nullptr);
        }
        MSG msg;
        // Поток событий мыши и захватов не должен вытеснить тик композитора на всё время перетаскивания.
        LARGE_INTEGER batch{};
        QueryPerformanceCounter(&batch);
        for (unsigned processed = 0; processed < 96; ++processed) {
            LARGE_INTEGER pa, pb;
            QueryPerformanceCounter(&pa);
            const BOOL got = PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE);
            QueryPerformanceCounter(&pb);
            peekMs_ += seconds(pa, pb, freq_) * 1000.0;
            if (!got) break;
            if (msg.message == WM_QUIT) {
                shutdown();
                return exitCode_;
            }
            TranslateMessage(&msg);
            LARGE_INTEGER a, b;
            QueryPerformanceCounter(&a);
            DispatchMessageW(&msg);
            QueryPerformanceCounter(&b);
            if (const double ms = seconds(a, b, freq_) * 1000.0; ms > slowest_.ms) slowest_ = SlowMessage{ms, msg.message, msg.wParam, msg.hwnd};
            if (seconds(batch, b, freq_) >= 0.002) break;
        }
        if (displayPending_ && !quitting_ && ready_) {
            const bool force = displayForce_;
            displayPending_ = displayForce_ = false;
            checkMonitors(force);
        }
        if (trimIdle_ && !clock_.running() && !framePumping_ && !displayUpdating_) {
            trimIdle_=false;
            if (sessionLocked_) forDocks([](Dock& d) { d.releaseFrameCache(); });
            dev_.trimIdle();
        }
        dev_.flushCommit(); // нарисованное по сообщениям (открыли меню, сменился значок) — до ожидания
    }
}

} // namespace tahoe
