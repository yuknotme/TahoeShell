#include "platform/AppBar.h"
#include "core/Log.h"
#include "platform/TrayHost.h"
#include "platform/WindowFit.h"

namespace tahoe {

namespace {
constexpr wchar_t kClass[] = L"TahoeShell.AppBar";
// Встать заново — не чаще раза в 2 с; после 4 неудач подряд — ждём 30 с (Проводник не берёт резерв — не спорим с ним
// в каждом событии, но и не сдаёмся насовсем)
constexpr ULONGLONG kRepairGapMs = 2000, kRepairQuietMs = 30000;
constexpr int kRepairTries = 4;
constexpr UINT_PTR kTimerRefit = 1;
constexpr UINT_PTR kTimerVerify = 2;
constexpr ULONGLONG kSettleMs = 1500; // резерв только что поставлен — Проводнику время его применить
constexpr UINT kRefitMs = 250; // пока Проводник пересчитает рабочую область
bool g_suppressFullscreen = false;
bool g_verifySuspended = false; // самопроверка: резерв отнят «Проводником» — пока не проверяем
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
        // дальше — только рабочий стол (DesktopMagicOwner — его владелец на время смены языка, App.cpp → isDesktopWindow)
        if (!wcscmp(cls, L"Progman") || !wcscmp(cls, L"WorkerW") || !wcscmp(cls, L"DesktopMagicOwner")) return false;
        RECT r{};
        if (!GetWindowRect(h, &r)) continue;
        if (r.left <= mon.left && r.top <= mon.top && r.right >= mon.right && r.bottom >= mon.bottom) return true;
    }
    return false;
}
}

AppBar::AppBar() { g_bars.push_back(this); }

AppBar::~AppBar() {
    fullscreenCb_ = {};
    g_bars.erase(std::remove(g_bars.begin(), g_bars.end(), this), g_bars.end());
    remove();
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
    if (edge_ == ABE_TOP) windowfit::setSuspended(monitor_, fs); // строка спрятана над полноэкранной программой
    TLOG("appbar: fullscreen %d (windows says %d, active window %d)", fs ? 1 : 0, systemFullscreen_ ? 1 : 0, activeFullscreen_ ? 1 : 0);
    if (auto callback = fullscreenCb_) callback(fs);
}

bool AppBar::reserve(UINT edge, const RECT& monitor, int thickness) {
    wanted_ = true;
    const bool fresh = !registered_ || edge != edge_ || thickness != thickness_ || !EqualRect(&monitor, &monitor_);
    if (edge_ == ABE_TOP && !EqualRect(&monitor, &monitor_) && !IsRectEmpty(&monitor_)) windowfit::setBand(monitor_, 0);
    edge_ = edge;
    monitor_ = monitor;
    thickness_ = thickness;
    // Строка меню: окна программ под неё не заходят, даже если Проводник резерв не применит или программа его не
    // спросит (platform/WindowFit)
    if (edge_ == ABE_TOP) windowfit::setBand(monitor_, thickness_);
    if (!registerBar()) return false;
    // Резерв встаёт впервые или меняется: окна, уже развёрнутые по прежней рабочей области (до запуска оболочки, до её
    // перезапуска после обновления), Windows не двигает — они оставались под строкой меню
    if (fresh) rememberWorkArea();
    applyPos();
    return true;
}

bool AppBar::registerBar() {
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
        setRect_ = RECT{}; // новая панель у Проводника — места у неё ещё нет
        if (!registered_) {
            TLOG("appbar: ABM_NEW failed");
            return false;
        }
    }
    return true;
}

bool AppBar::workAreaRespected() const {
    if (!registered_ || thickness_ <= 0 || IsRectEmpty(&monitor_)) return true;
    HMONITOR mon = MonitorFromRect(&monitor_, MONITOR_DEFAULTTONULL);
    MONITORINFO mi{sizeof(mi)};
    if (!mon || !GetMonitorInfoW(mon, &mi)) return true;
    // Рабочая область монитора не заходит на нашу полосу (другие панели у того же края могут занять и больше)
    const RECT& w = mi.rcWork;
    const RECT& m = mi.rcMonitor;
    switch (edge_) {
    case ABE_TOP: return w.top >= m.top + thickness_;
    case ABE_BOTTOM: return w.bottom <= m.bottom - thickness_;
    case ABE_LEFT: return w.left >= m.left + thickness_;
    case ABE_RIGHT: return w.right <= m.right - thickness_;
    }
    return true;
}

void AppBar::verify(const char* why) {
    if (!wanted_) return;
    // Проводник перезапустился — нашего резерва в нём больше нет: ABM_NEW снова проходит (уже известной панели он
    // отвечает FALSE). Проводника нет или не ответил — registered_ остаётся false, попробуем при следующем событии
    if (registered_ && hwnd_) {
        APPBARDATA abd{sizeof(abd)};
        abd.hWnd = hwnd_;
        abd.uCallbackMessage = WM_APP_APPBAR;
        if (SHAppBarMessage(ABM_NEW, &abd)) {
            TLOG("appbar: explorer had forgotten the reservation (%s) — registered again", why);
            setRect_ = RECT{};
            rememberWorkArea();
            applyPos();
            repairs_ = 0;
            return;
        }
    }
    if (registered_ && workAreaRespected()) {
        repairs_ = 0;
        reapplied_ = false;
        return;
    }
    const ULONGLONG now = GetTickCount64();
    // [M] Резерв только что поставлен: сразу после скрытия панели задач или смены мониторов Проводник применяет его не
    // мгновенно (журнал запуска 29.10.2026: «not yet» и через ~0.3 с — на месте) — проверим, когда он закончит
    if (registered_ && now - lastApply_ < kSettleMs) {
        if (hwnd_) SetTimer(hwnd_, kTimerVerify, (UINT)kSettleMs, nullptr);
        return;
    }
    // Сначала — тот же резерв ещё раз (Проводник пересчитал рабочую область без нас); не помогло — встаём заново
    if (registered_ && !reapplied_) {
        TLOG("appbar: work area ignores the reservation (%s) — setting it again", why);
        reapplied_ = true;
        rememberWorkArea();
        setRect_ = RECT{};
        applyPos();
        if (hwnd_) SetTimer(hwnd_, kTimerVerify, (UINT)kSettleMs, nullptr);
        return;
    }
    reapplied_ = false;
    if (repairs_ >= kRepairTries && now - lastRepair_ < kRepairQuietMs) return; // Проводник упорно не берёт — не спорим
    if (now - lastRepair_ < kRepairGapMs) return;
    lastRepair_ = now;
    ++repairs_;
    {
        MONITORINFO mi{sizeof(mi)};
        GetMonitorInfoW(MonitorFromRect(&monitor_, MONITOR_DEFAULTTONEAREST), &mi);
        TLOG("appbar: work area ignores the reservation (%s) — registering again (try %d): edge %u, %d px, monitor %ld,%ld %ldx%ld, "
             "work %ld,%ld..%ld,%ld, registered %d",
             why, repairs_, edge_, thickness_, monitor_.left, monitor_.top, monitor_.right - monitor_.left, monitor_.bottom - monitor_.top,
             mi.rcWork.left, mi.rcWork.top, mi.rcWork.right, mi.rcWork.bottom, registered_ ? 1 : 0);
    }
    rememberWorkArea();
    if (registered_) {
        registered_ = false;
        APPBARDATA abd{sizeof(abd)};
        abd.hWnd = hwnd_;
        TrayHost::ExplorerFirst explorerFirst;
        SHAppBarMessage(ABM_REMOVE, &abd);
    }
    if (registerBar()) applyPos();
}

void AppBar::rememberWorkArea() {
    // Окна, развёрнутые без резерва, Windows сама не подвинет — подгоняем их, когда Проводник пересчитает рабочую область
    refitMonitor_ = MonitorFromRect(&monitor_, MONITOR_DEFAULTTONULL);
    MONITORINFO mi{sizeof(mi)};
    if (!refitMonitor_ || !GetMonitorInfoW(refitMonitor_, &mi)) return;
    refitWas_ = mi.rcWork;
    if (hwnd_) SetTimer(hwnd_, kTimerRefit, kRefitMs, nullptr);
}

int AppBar::refitMaximized(HMONITOR mon, const RECT& was) {
    // Развёрнутые окна — по новой рабочей области, с теми же невидимыми полями за её краем (видимая часть развёрнутого
    // окна — ровно рабочая область). Не только окна по прежней области was: развёрнутые до запуска оболочки — по области с
    // панелью задач Windows. Окно уже по новой (подвинула Windows) не трогаем; развёрнутое меньше экрана (программа сама
    // ограничила размер) — тоже
    MONITORINFO mi{sizeof(mi)};
    if (!mon || !GetMonitorInfoW(mon, &mi) || EqualRect(&mi.rcWork, &was)) return 0;
    const RECT& now = mi.rcWork;
    int moved = 0;
    for (HWND h = GetTopWindow(nullptr); h; h = GetWindow(h, GW_HWNDNEXT)) {
        if (!IsWindowVisible(h) || !IsZoomed(h) || IsIconic(h) || MonitorFromWindow(h, MONITOR_DEFAULTTONULL) != mon) continue;
        if (GetWindowThreadProcessId(h, nullptr) == GetCurrentThreadId()) continue;
        RECT r{}, vis{};
        if (!GetWindowRect(h, &r)) continue;
        if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &vis, sizeof(vis)))) vis = r;
        if (EqualRect(&vis, &now)) continue;
        const LONG monW = mi.rcMonitor.right - mi.rcMonitor.left, monH = mi.rcMonitor.bottom - mi.rcMonitor.top;
        if (vis.right - vis.left < monW - 16 || vis.bottom - vis.top < monH * 3 / 4) continue;
        const RECT to{now.left - (vis.left - r.left), now.top - (vis.top - r.top), now.right + (r.right - vis.right),
                      now.bottom + (r.bottom - vis.bottom)};
        SetWindowPos(h, nullptr, to.left, to.top, to.right - to.left, to.bottom - to.top,
                     SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS);
        ++moved;
    }
    return moved;
}

void AppBar::verifyAll(const char* why) {
    if (g_verifySuspended) return;
    for (AppBar* b : g_bars) b->verify(why);
}

void AppBar::suspendVerifyForTest(bool on) { g_verifySuspended = on; }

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
    // Тот же прямоугольник уже стоит, и рабочая область его соблюдает (ABN_POSCHANGED от чужих панелей, перечитанные
    // настройки) — Проводник не трогаем: каждый ABM_SETPOS — это пропуск его окна трея вперёд
    if (EqualRect(&abd.rc, &setRect_) && workAreaRespected()) return;
    {
        TrayHost::ExplorerFirst explorerFirst; // иначе Проводник «принимает» резерв, но рабочую область не меняет
        SHAppBarMessage(ABM_SETPOS, &abd);
    }
    setRect_ = abd.rc;
    lastApply_ = GetTickCount64();
    // Окно невидимо; двигаем его в зарезервированный прямоугольник, как требует документация.
    SetWindowPos(hwnd_, nullptr, abd.rc.left, abd.rc.top, abd.rc.right - abd.rc.left, abd.rc.bottom - abd.rc.top,
                 SWP_NOZORDER | SWP_NOACTIVATE);
}

void AppBar::remove() {
    if (wanted_ && edge_ == ABE_TOP) windowfit::setBand(monitor_, 0);
    wanted_ = false;
    repairs_ = 0;
    setRect_ = RECT{};
    // SHAppBarMessage может разбирать сообщения до возврата. Снятая панель уже не принимает ABN_*,
    // повторный remove не уничтожает её окно повторно, новый reserve получает своё окно.
    HWND old = hwnd_;
    hwnd_ = nullptr;
    if (old) {
        SetWindowLongPtrW(old, GWLP_USERDATA, 0);
        KillTimer(old, kTimerVerify);
        KillTimer(old, kTimerRefit);
    }
    if (registered_) {
        registered_ = false;
        APPBARDATA abd{sizeof(abd)};
        abd.hWnd = old;
        // [M] При нашем окне трея первым Проводник и снятие резерва применяет не сразу: Dock, переехавший к боковому краю,
        // считал середину по старой рабочей области (самопроверка dock-edges). Его окно — вперёд и здесь
        TrayHost::ExplorerFirst explorerFirst;
        SHAppBarMessage(ABM_REMOVE, &abd);
    }
    if (old) DestroyWindow(old);
    if (wanted_) return;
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
    if (self && msg == WM_TIMER && wp == kTimerVerify) {
        KillTimer(hwnd, kTimerVerify);
        if (!g_verifySuspended) self->verify("settled");
        return 0;
    }
    if (self && msg == WM_TIMER && wp == kTimerRefit) {
        KillTimer(hwnd, kTimerRefit);
        if (int moved = refitMaximized(self->refitMonitor_, self->refitWas_))
            TLOG("appbar: %d maximized windows follow the restored work area", moved);
        return 0;
    }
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
