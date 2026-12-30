#include "settings/PrefsApp.h"
#include "core/Lang.h"
#include "settings/WinSettings.h"
#include "render/SettingsIcon.h"
#include "platform/AppleIcons.h"
#include "render/AppleIconDraw.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "design/Design.h"
#include "platform/InputHooks.h"
#include "platform/Monitors.h"
#include "platform/WindowTracker.h"
#include "render/Backdrop.h"

#include <shobjidl.h>

namespace tahoe::prefs {

namespace {

constexpr wchar_t kAppClass[] = L"TahoeShell.SettingsApp";
constexpr ULONG_PTR kOpenPane = 0x50414E45;   // 'PANE' — второй запуск передаёт страницу первому
constexpr ULONG_PTR kShellCmd = 0x54534853;   // 'TSHS' — команда основной оболочке
constexpr WPARAM kClosedByWindow = 1;         // WM_CLOSE приложению: окно закрылось само (PrefsWindow::onClosed)
// Повторный запуск, пока первый ещё выходит (окна уже нет, службы останавливаются), ждёт его столько, потом открывается
// сам. [≈] выход — доли секунды, запас — на медленную остановку служб (звук, сети, захваты)
constexpr DWORD kWaitFirstExitMs = 5000;
constexpr UINT_PTR kTimerSelfTest = 1, kTimerSnapshot = 2, kTimerQuit = 3, kTimerUser = 4, kTimerConfig = 5, kTimerTool = 6,
                   kTimerUserApply = 7, // 8 — обход всех кнопок (ClickAll::kTimer)
                   kTimerLayers = 9, kTimerDisplays = 10;
PrefsApp* g_app = nullptr;

std::wstring lowerW(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}

std::wstring statePath() { return appDataDir() + L"\\settings-state.json"; }

} // namespace

// ───────────────────────────── ms-settings → наши страницы ─────────────────────────────

std::string pageForUri(const std::wstring& uri0) {
    std::wstring uri = lowerW(uri0);
    if (uri.rfind(L"ms-settings:", 0) != 0) return narrow(uri0); // своя страница — как есть (у параметров важен регистр)
    uri = uri.substr(12);
    if (const size_t q = uri.find(L'?'); q != std::wstring::npos) uri = uri.substr(0, q);
    static const std::pair<const wchar_t*, const char*> map[] = {
        {L"", "general"}, {L"network-wifi", "wifi"}, {L"network-wifisettings", "wifi"}, {L"network", "network"},
        {L"network-status", "network"}, {L"network-ethernet", "network"}, {L"network-vpn", "network"}, {L"network-proxy", "network"},
        {L"bluetooth", "bluetooth"}, {L"connecteddevices", "bluetooth"}, {L"devices", "bluetooth"}, {L"display", "displays"},
        {L"nightlight", "displays"}, {L"sound", "sound"}, {L"sound-devices", "sound"}, {L"apps-volume", "sound"},
        {L"personalization-background", "wallpaper"}, {L"personalization", "wallpaper"}, {L"colors", "appearance"},
        {L"themes", "appearance"}, {L"personalization-colors", "appearance"}, {L"lockscreen", "lockscreen"},
        {L"notifications", "notifications"}, {L"quiethours", "focus"}, {L"quietmomentshome", "focus"}, {L"powersleep", "energy"},
        {L"batterysaver", "energy"}, {L"batterysaver-settings", "energy"}, {L"about", "general/about"},
        {L"windowsupdate", "general/update"}, {L"windowsupdate-action", "general/update"}, {L"storagesense", "general/storage"},
        {L"dateandtime", "general/datetime"}, {L"regionformatting", "general/language"}, {L"regionlanguage", "general/language"},
        {L"startupapps", "general/login"}, {L"appsfeatures", "general/apps"}, {L"defaultapps", "general/apps"},
        {L"easeofaccess", "accessibility"}, {L"easeofaccess-display", "accessibility"}, {L"easeofaccess-colorfilter", "accessibility"},
        {L"privacy", "privacy"}, {L"privacy-webcam", "privacy/camera"}, {L"privacy-microphone", "privacy/microphone"},
        {L"privacy-location", "privacy/location"}, {L"windowsdefender", "privacy"}, {L"signinoptions", "password"},
        {L"yourinfo", "account"}, {L"otherusers", "users"}, {L"family-group", "users"}, {L"emailandaccounts", "internet"},
        {L"keyboard", "keyboard"}, {L"typing", "keyboard"}, {L"mousetouchpad", "mouse"}, {L"devices-touchpad", "trackpad"},
        {L"printers", "printers"}, {L"autoplay", "autoplay"}, {L"gaming", "games"}, {L"gaming-gamebar", "games"},
        {L"gaming-gamemode", "games"}, {L"multitasking", "dock"}, {L"taskbar", "dock"}, {L"clipboard", "spotlight"},
        {L"backup", "general/backup"}, {L"savedpasskeys", "general/autofill"}, {L"recovery", "general/reset"},
    };
    for (const auto& [k, v] : map)
        if (uri == k) return v;
    for (const auto& [k, v] : map)
        if (*k && uri.rfind(k, 0) == 0) return v;
    return {};
}

// ───────────────────────────── Ctx ─────────────────────────────

void Ctx::setUser(const std::string& path, Json value) const {
    if (win::sandboxBlocks(L"user.json: " + widen(path))) return;
    cfg->setUser(path, std::move(value));
    app->userChanged(path);
}

void Ctx::setUsers(std::vector<std::pair<std::string, Json>> values) const {
    if (values.empty() || win::sandboxBlocks(L"user.json: " + widen(values.front().first) + L" …")) return;
    for (auto& [path, v] : values) cfg->setUser(path, std::move(v));
    app->userChanged(values.front().first);
}

bool Ctx::shellRunning() const { return FindWindowW(L"TahoeShell.App", nullptr) != nullptr; }

bool Ctx::shell(const std::string& json) const {
    if (win::sandboxBlocks(L"команда оболочке: " + widen(json))) return true;
    HWND h = FindWindowW(L"TahoeShell.App", nullptr);
    if (!h) return false;
    COPYDATASTRUCT cd{kShellCmd, (DWORD)json.size(), (PVOID)json.data()};
    DWORD_PTR res = 0;
    return SendMessageTimeoutW(h, WM_COPYDATA, (WPARAM)app->win_.hwnd(), (LPARAM)&cd, SMTO_ABORTIFHUNG, 3000, &res) != 0 && res != 0;
}

void Ctx::refresh() const { win->refresh(); }
void Ctx::navigate(const std::string& page) const { win->navigate(page); }
void Ctx::sheet(Sheet s) const { win->showSheet(std::move(s)); }

void Ctx::alert(std::wstring title, std::wstring message, std::vector<Sheet::Button> buttons, Icon icon) const {
    Sheet s;
    s.alert = true;
    s.title = std::move(title);
    s.message = std::move(message);
    s.buttons = std::move(buttons);
    // Значок предупреждения — значок приложения «Системные настройки» (шестерёнка), как у Mac
    s.icon = icon;
    if (icon.empty()) {
        s.icon = Icon::img(settingsAppIconPath(*win->device()));
        s.icon.apple = L"app:System Settings"; // из выгрузки значков Apple, если она есть
    }
    win->showSheet(std::move(s));
}

void Ctx::openWindows(const std::wstring& uri) const {
    // Прямо в «Параметры» Windows, минуя перехват ms-settings (здесь — именно Windows)
    if (win::sandboxBlocks(L"Параметры Windows: " + uri)) return;
    ShellExecuteW(nullptr, L"open", uri.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
}

void Ctx::open(const std::wstring& target, const std::wstring& args) const {
    if (win::sandboxBlocks(L"запуск: " + target + (args.empty() ? L"" : L" " + args))) return;
    ShellExecuteW(nullptr, L"open", target.c_str(), args.empty() ? nullptr : args.c_str(), nullptr, SW_SHOWNORMAL);
}

AudioService& Ctx::audio() const { return app->audio(); }
ConnectivityService& Ctx::net() const { return app->net(); }
DeviceLists& Ctx::devices() const { return app->devices(); }
BrightnessService& Ctx::brightness() const { return app->brightness(); }

std::wstring Ctx::exePath() const {
    wchar_t exe[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
    return exe;
}

// ───────────────────────────── запуск ─────────────────────────────

namespace {
std::wstring g_relaunchPane; // устройство D3D пропало — с какой страницы запуститься заново
}

int runSettingsApp(const LaunchOptions& opts) {
    const bool tool = !opts.snapshot.empty() || !opts.selfTest.empty() || !opts.dumpPages.empty() || !opts.verifyWrites.empty() ||
                      !opts.clickAll.empty() || !opts.bench.empty();
    HANDLE mutex = nullptr;
    if (!tool) {
        mutex = CreateMutexW(nullptr, TRUE, L"Local\\TahoeShell.Settings");
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            // Одно окно на всех: повторный запуск поднимает его и открывает нужную страницу
            bool handed = false;
            if (HWND other = FindWindowW(kAppClass, nullptr)) {
                AllowSetForegroundWindow(ASFW_ANY);
                const std::wstring msg = opts.pane + L"\n" + opts.row;
                COPYDATASTRUCT cd{kOpenPane, (DWORD)(msg.size() * sizeof(wchar_t)), (PVOID)msg.data()};
                DWORD_PTR res = 0;
                handed = SendMessageTimeoutW(other, WM_COPYDATA, 0, (LPARAM)&cd, SMTO_ABORTIFHUNG, 3000, &res) != 0 && res != FALSE;
            }
            // Первый не взял страницу — он уже выходит (окна нет или ответил FALSE, а «одно окно на всех» ещё занято, пока
            // останавливаются службы). Раньше повторный запуск тут молча выходил — щелчок по значку в Dock пропадал. Ждём,
            // пока первый отпустит, и открываемся сами
            if (handed) {
                CloseHandle(mutex);
                return 0;
            }
            const DWORD w = WaitForSingleObject(mutex, kWaitFirstExitMs);
            if (w != WAIT_OBJECT_0 && w != WAIT_ABANDONED) {
                CloseHandle(mutex);
                return 0;
            }
        }
    }
    SetCurrentProcessExplicitAppUserModelID(L"TahoeShell.Settings");
    if (FAILED(OleInitialize(nullptr))) return 3;
    int code = 0;
    {
        PrefsApp app;
        code = app.run(opts);
    }
    OleUninitialize();
    if (mutex) CloseHandle(mutex);
    if ((DWORD)code == kExitDeviceLost) {
        // Новый процесс — после того, как этот отпустил «одно окно на всех» (иначе он отдал бы страницу нам и вышел)
        wchar_t exe[MAX_PATH * 2];
        GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
        std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --app settings --config \"" + opts.configDir + L"\"";
        if (!opts.shaderDir.empty()) cmd += L" --shaders \"" + opts.shaderDir + L"\"";
        if (!g_relaunchPane.empty()) cmd += L" --pane \"" + g_relaunchPane + L"\"";
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(exe, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        }
        return 0;
    }
    return code;
}

AudioService& PrefsApp::audio() {
    if (!audioOn_) {
        audio_.start(wnd_);
        audioOn_ = true;
    }
    return audio_;
}

ConnectivityService& PrefsApp::net() {
    if (!netOn_) {
        net_.start(wnd_);
        netOn_ = true;
    }
    return net_;
}

DeviceLists& PrefsApp::devices() {
    if (!devicesOn_) {
        devices_.start(wnd_);
        devicesOn_ = true;
    }
    return devices_;
}

BrightnessService& PrefsApp::brightness() {
    if (!brightnessOn_) {
        brightness_.start(wnd_);
        brightnessOn_ = true;
    }
    return brightness_;
}

void PrefsApp::requestFrame() {
    if (!clock_.running()) QueryPerformanceCounter(&lastTick_);
    clock_.setRunning(true);
}

void PrefsApp::applyTextRendering() {
    // Текст этого окна — плотнее общего (theme.json → prefs.textContrast): так у Mac при 1 px = 1 pt
    design().setRendering(cfg_.theme().prefs.textGamma, cfg_.theme().prefs.textContrast);
}

void PrefsApp::userChanged(const std::string& path) {
    const bool wasDark=cfg_.isDark();
    cfg_.load(configDir_);
    win_.appearanceChanged(wasDark);
    applyAppleIconSettings(cfg_);
    userTime_ = fileWriteTime(Config::userPath());
    // Шрифты и цвета перечитываем, только если поменяли оформление: Dock, строка меню, движение их не трогают
    static const char* kNoDesign[] = {"theme.dock.", "motion.", "theme.menuBar.", "theme.spotlight", "theme.controlCenter.", "theme.trayPopup.",
                                      "theme.menu.", "theme.desktopMenu", "theme.titleDoubleClick", "theme.revealDesktopOnClick",
                                      "theme.hotCorners", "theme.volumeFeedback"};
    bool design = true;
    for (const char* p : kNoDesign)
        if (path.rfind(p, 0) == 0) design = false;
    designPending_ |= design;
    if (!userPending_) {
        userPending_ = true;
        SetTimer(wnd_, kTimerUserApply, 0, nullptr);
    }
}

void PrefsApp::applyLanguage() {
    if (langGen_ == lang::generation()) return;
    langGen_ = lang::generation();
    if (win_.hwnd()) SetWindowTextW(win_.hwnd(), lang::tr(L"Системные настройки").c_str());
}

void PrefsApp::applyUserChange() {
    userPending_ = false;
    if (designPending_) {
        designPending_ = false;
        design().reload();
        applyTextRendering();
    }
    applyLanguage();
    // Оболочка перечитывает настройки сразу (а не по наблюдению за файлом)
    ctx_.shell("{\"cmd\":\"reload\"}");
    win_.refresh();
    win_.invalidate();
}

LRESULT CALLBACK PrefsApp::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_app && g_app->wnd_ == hwnd) return g_app->onMessage(msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void CALLBACK PrefsApp::winEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD) {
    if (!g_app || idObject != OBJID_WINDOW || idChild != CHILDID_SELF || !hwnd) return;
    if (event == EVENT_OBJECT_LOCATIONCHANGE && GetAncestor(hwnd, GA_ROOT) != hwnd) return;
    // Окна под окном настроек сдвинулись, появились или пропали — слои фона пересобираем (одним сообщением на пачку)
    if (!g_app->layersPending_) {
        g_app->layersPending_ = true;
        PostMessageW(g_app->wnd_, WM_APP_WINEVENT, 0, 0);
    }
}

bool PrefsApp::init() {
    QueryPerformanceFrequency(&freq_);
    QueryPerformanceCounter(&lastTick_);
    configDir_ = opts_.configDir;
    shaderDir_ = opts_.shaderDir;
    if (!opts_.appearance.empty()) cfg_.forceAppearance(opts_.appearance == L"light" ? "light" : "dark");
    // Язык: --lang; у снимков и проверок без него — русский (их сверяют с записями русского Mac и русскими строками)
    if (!opts_.lang.empty()) lang::force(narrow(opts_.lang));
    else if (!opts_.snapshot.empty() || !opts_.selfTest.empty() || !opts_.dumpPages.empty() || !opts_.verifyWrites.empty() ||
             !opts_.clickAll.empty() || !opts_.bench.empty())
        lang::force("ru");
    if (!opts_.accent.empty()) cfg_.forceAccent(narrow(opts_.accent));
    if (!opts_.iconStyle.empty()) cfg_.forceIconAppearance(narrow(opts_.iconStyle));
    if (opts_.uiScale > 0) cfg_.forceUiScale(opts_.uiScale);
    if (!opts_.backdrop.empty()) Backdrop::setWallpaperOverride(opts_.backdrop);
    if (!cfg_.load(configDir_)) TLOG("settings: config incomplete");
    appleicons::load(configDir_); // значки Apple из выгрузки с Mac (если она есть)
    applyAppleIconSettings(cfg_);
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.lpszClassName = kAppClass;
    RegisterClassExW(&wc);
    g_app = this;
    // Скрытое окно верхнего уровня (не message-only): ему приходят WM_SETTINGCHANGE и WM_DISPLAYCHANGE
    wnd_ = CreateWindowExW(WS_EX_TOOLWINDOW, kAppClass, L"Системные настройки", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    if (!wnd_) return false;
    InputHooks::get().start(wnd_);
    if (!dev_.create()) return false;
    dev_.lostNotify = wnd_;
    dev_.commitNotify = wnd_; // окна — одним Commit в конце кадра (render/Surface)
    design().init(&dev_, &cfg_);
    applyTextRendering();
    if (!glass_.init(dev_, shaderDir_)) TLOG("settings: glass shader failed");
    clock_.start();
    menus_.init(MenuPanel::Env{&dev_, &cfg_, &glass_, [this] { requestFrame(); }});
    captures_.init(dev_, wnd_, kTimerLayers);
    captures_.onStarted = [this] {
        for (auto& b : backdrops_) b->update();
    };
    auto displays = enumerateMonitors();
    if (!validDisplays(displays)) return false;
    createBackdrops(std::move(displays));

    registerSidebar(reg_);
    registerShellPanes(reg_);
    registerMediaPanes(reg_);
    registerNetworkPanes(reg_);
    registerSystemPanes(reg_);
    registerPeoplePanes(reg_);
    registerDevicePanes(reg_);
    registerGallery(reg_);
    ctx_.app = this;
    ctx_.cfg = &cfg_;
    ctx_.win = &win_;

    win_.sideItems = [this] { return sideItems(); };
    win_.buildPage = [this](const std::string& id) { return build(id); };
    win_.sideOf = [this](const std::string& id) {
        std::string p = id;
        for (int i = 0; i < 4; ++i) {
            auto it = reg_.parent.find(p);
            if (it == reg_.parent.end()) break;
            p = it->second;
        }
        return p;
    };
    win_.search = [this](const std::wstring& q) { return search(q); };
    win_.onClosed = [this] {
        if (opts_.selfTest.empty() && opts_.snapshot.empty()) PostMessageW(wnd_, WM_CLOSE, kClosedByWindow, 0);
    };
    // «Джинн» — у оболочки: по команде она показывает картинку окна на его месте, выключает ему анимацию Windows и
    // отвечает окну WM_APP_GENIE_READY — тогда окно и сворачивается. false — оболочки нет: сворачивает Windows
    win_.onBeforeMinimize = [this] {
        Json j = Json::object();
        j.set("cmd", Json("prepareMinimize"));
        j.set("hwnd", Json((double)(uintptr_t)win_.hwnd()));
        return ctx_.shell(j.dump());
    };
    win_.onPageShown = [this](const std::string& id) {
        // Последняя открытая страница — откроется в следующий раз (как у Mac)
        if (!opts_.selfTest.empty() || !opts_.snapshot.empty()) return;
        Json st = Json::object();
        st.set("page", Json(win_.sideOf(id)));
        writeFileUtf8(statePath(), st.dump(2));
    };
    PrefsWindow::Env env;
    env.dev = &dev_;
    env.cfg = &cfg_;
    env.glass = &glass_;
    env.menus = &menus_;
    env.requestFrame = [this] { requestFrame(); };
    env.backdropFor = [this](HMONITOR m) { return backdropFor(m); };
    env.dpiChanged = [this] { PostMessageW(wnd_, WM_APP_MONITOR_DPI, 0, 0); };
    env.menuSoon = [this] { captures_.want(win_.hwnd(), 0); };
    // Окно — на мониторе под курсором (как у Mac — на активном экране)
    POINT cur;
    GetCursorPos(&cur);
    HMONITOR hm = MonitorFromPoint(cur, MONITOR_DEFAULTTOPRIMARY);
    MonitorInfo mon = primaryDisplay(monitors_);
    for (const MonitorInfo& m : monitors_)
        if (m.handle == hm) mon = m;
    if (!opts_.snapshot.empty() || !opts_.selfTest.empty()) mon = primaryDisplay(monitors_);
    if (!win_.create(env, mon)) return false;
    // Своё окно — слой фона меню: перед открытием меню — на его нынешнем месте (о своих перемещениях события не приходят).
    // Меню закрылись — его снимок больше не нужен: захват остановится, когда пройдёт запас (WindowCaptures::kGraceMs)
    menus_.beforeOpen = [this] { updateLayers(); };
    menus_.afterClose = [this] { captures_.requestPrune(); };
    menus_.workArea = [](const MonitorInfo& m) {
        MONITORINFO mi{sizeof(mi)};
        RECT w = m.work;
        if (m.handle && GetMonitorInfoW(m.handle, &mi)) w = mi.rcWork;
        return w;
    };
    // Слежение за окнами под нашим (стекло боковой панели видит их)
    auto hook = [&](DWORD from, DWORD to) {
        if (HWINEVENTHOOK h = SetWinEventHook(from, to, nullptr, winEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS))
            hooks_.push_back(h);
    };
    hook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND);
    hook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND);
    hook(EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE);
    hook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED);
    hook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE);

    // Первая страница: из командной строки, иначе последняя открытая, иначе «Основные»
    std::wstring pane = opts_.pane;
    if (pane.empty()) {
        bool ok = false;
        Json st = Json::parse(readFileUtf8(statePath(), &ok));
        if (ok) pane = widen(st["page"].str(""));
    }
    std::string page = pane.empty() ? "general" : pageForUri(pane);
    if (page.empty() || !reg_.pages.count(page.substr(0, page.find(':')))) page = "general";
    win_.navigate(page, false, narrow(opts_.row));
    if (!opts_.at.empty()) {
        int x = 0, y = 0, h = 0;
        const int n = swscanf_s(opts_.at.c_str(), L"%d,%d,%d", &x, &y, &h);
        if (n >= 2) win_.moveTo(x, y);
        if (n == 3) win_.setHeight(h); // --at x,y,высота
    }
    if (opts_.scroll > 0) win_.testScrollTo(opts_.scroll);
    if (opts_.sideScroll > 0) win_.testSideScrollTo(opts_.sideScroll);
    // Самопроверка — тоже: всё нажимает она сама, а неподвижный курсор пользователя над окном (над полосой прокрутки) менял
    // результат — полоса «при прокручивании» не гасла под наведением (24.10.2026, английский прогон)
    if (!opts_.click.empty() || !opts_.hold.empty() || !opts_.selfTest.empty()) win_.ignoreRealMouse(true);
    if (opts_.inactive) win_.forceInactive(true);
    else if (!opts_.snapshot.empty()) win_.forceActive(true);
    if (!opts_.click.empty()) {
        // --click row:<строка> — по элементу строки (меню выбора, кнопка); иначе точка x,y окна в pt
        float cx = 0, cy = 0;
        RectF ctl;
        if (opts_.click.rfind(L"row:", 0) == 0) {
            if (win_.testFindControl(narrow(opts_.click.substr(4)), ctl)) win_.testClick(ctl.cx(), ctl.cy());
            else TLOG("settings: --click: no row %s", narrow(opts_.click.substr(4)).c_str());
        } else if (swscanf_s(opts_.click.c_str(), L"%f,%f", &cx, &cy) == 2) {
            win_.testClick(cx, cy);
        }
    }
    if (!opts_.hold.empty()) {
        float hx = 0, hy = 0;
        if (swscanf_s(opts_.hold.c_str(), L"%f,%f", &hx, &hy) == 2) {
            win_.testMouse(WM_MOUSEMOVE, hx, hy);
            win_.testMouse(WM_LBUTTONDOWN, hx, hy);
        }
    }
    win_.animateShowClose = opts_.snapshot.empty() && opts_.selfTest.empty() && opts_.bench.empty() && opts_.dumpPages.empty() && opts_.verifyWrites.empty() &&
                            opts_.clickAll.empty();
    win_.showWindow();
    updateLayers();
    // Чужие изменения user.json (меню Dock, галерея Пункта управления) — страница обновляется. Загруженный при запуске
    // user.json — уже применён
    userSeen_ = userTime_ = fileWriteTime(Config::userPath());
    userWatch_ = FindFirstChangeNotificationW(appDataDir().c_str(), FALSE, FILE_NOTIFY_CHANGE_LAST_WRITE);
    // theme.json / motion.json перечитываются на лету при сохранении — так подбираются числа (как в оболочке)
    configWatch_ = FindFirstChangeNotificationW(configDir_.c_str(), TRUE, FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_FILE_NAME);
    if (!opts_.snapshot.empty()) SetTimer(wnd_, kTimerSnapshot, (UINT)std::max(100, opts_.snapshotDelay), nullptr);
    if (!opts_.selfTest.empty()) startSelfTest();
    if (!opts_.dumpPages.empty() || !opts_.verifyWrites.empty() || !opts_.bench.empty()) SetTimer(wnd_, kTimerTool, 1500, nullptr);
    if (!opts_.clickAll.empty()) startClickAll();
    TLOG("settings: started (%s), page %s", narrow(mon.device).c_str(), page.c_str());
    return true;
}

void PrefsApp::shutdown() {
    for (HWINEVENTHOOK h : hooks_) UnhookWinEvent(h);
    hooks_.clear();
    menus_.destroy();
    win_.destroy();
    InputHooks::get().stop();
    if (audioOn_) audio_.stop();
    if (netOn_) net_.stop();
    if (devicesOn_) devices_.stop();
    if (brightnessOn_) brightness_.stop();
    captures_.stopAll();
    backdrops_.clear();
    clock_.stop();
    if (userWatch_ != INVALID_HANDLE_VALUE) FindCloseChangeNotification(userWatch_);
    userWatch_ = INVALID_HANDLE_VALUE;
    if (configWatch_ != INVALID_HANDLE_VALUE) FindCloseChangeNotification(configWatch_);
    configWatch_ = INVALID_HANDLE_VALUE;
    if (wnd_) DestroyWindow(wnd_);
    wnd_ = nullptr;
    g_app = nullptr;
}

void PrefsApp::checkDisplays() {
    auto now = enumerateMonitors();
    if (!validDisplays(now)) {
        if (++displayRetries_ <= 5) SetTimer(wnd_, kTimerDisplays, 160, nullptr);
        return;
    }
    displayRetries_ = 0;
    if (sameDisplays(now, monitors_)) {
        bool workChanged = false;
        for (auto& old : monitors_)
            for (const auto& m : now)
                if (old.handle == m.handle && !EqualRect(&old.work, &m.work)) {
                    old.work = m.work;
                    workChanged = true;
                }
        if (workChanged) win_.displaysChanged();
        return;
    }
    menus_.closeAll(false);
    menus_.forgetBackdrops();
    win_.forgetBackdrops();
    createBackdrops(std::move(now));
    win_.displaysChanged();
    updateLayers();
    win_.refresh();
}

void PrefsApp::createBackdrops(std::vector<MonitorInfo> displays) {
    backdrops_.clear();
    monitors_ = std::move(displays);
    for (size_t i = 0; i < monitors_.size(); ++i) {
        const MonitorInfo& m = monitors_[i];
        auto b = std::make_unique<Backdrop>();
        // Фон стекла — обои и окна под окном настроек (само окно видно на скриншотах, поэтому не живой захват экрана)
        if (Backdrop::wallpaperOverridden() ||
            !b->startComposite(dev_, m.handle, m.rect, &captures_, cfg_.theme().desktopMaxFps, wnd_, (WPARAM)i))
            b->startWallpaper(dev_, m.handle, m.rect);
        backdrops_.push_back(std::move(b));
    }
}

Backdrop* PrefsApp::backdropFor(HMONITOR monitor) {
    for (size_t i = 0; i < monitors_.size() && i < backdrops_.size(); ++i)
        if (monitors_[i].handle == monitor) return backdrops_[i].get();
    return backdrops_.empty() ? nullptr : backdrops_.front().get();
}

void PrefsApp::updateLayers() {
    if (updatingLayers_) return;
    updatingLayers_ = true;
    // Окна под нашим окном (в z-порядке, верхнее первым) — их видит стекло боковой панели. Само окно — верхний слой:
    // его видят меню и всплывающие окна над ним (как у Mac), а стекло самого окна его пропускает (setRegionOwner)
    std::vector<BackdropLayer> layers;
    bool below = false;
    const DWORD self = GetCurrentProcessId();
    for (HWND h = GetTopWindow(nullptr); h; h = GetWindow(h, GW_HWNDNEXT)) {
        if (h == win_.hwnd()) {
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
        // [M] Спрятанное окно (DWMWA_CLOAKED) на экране не видно — в фон его не брать. isTaskbarWindow оставляет окна,
        // спрятанные оболочкой (окна других рабочих столов — для Dock), а среди них и закрытые «Параметры» Windows: их
        // окно ApplicationFrameWindow живёт спрятанным, и стекло настроек видело на его месте серый прямоугольник —
        // фон окна и боковая панель выходили почти серыми над тёплыми обоями (пользователь: «у Mac окрашивается сильнее»)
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
    for (auto& b : backdrops_) b->update();
    updatingLayers_ = false;
}

// ───────────────────────────── содержимое ─────────────────────────────

std::vector<PrefsWindow::SideItem> PrefsApp::sideItems() {
    std::vector<PrefsWindow::SideItem> out;
    for (const PaneDef& p : reg_.panes) {
        if (p.visible && !p.visible()) continue;
        PrefsWindow::SideItem it;
        it.id = p.id;
        it.title = p.title;
        it.icon = p.icon;
        it.group = p.group;
        if (p.id == "account") {
            it.style = PrefsWindow::SideItem::Style::Account;
            // Карточка: имя из шапки страницы «account», подпись — тип учётной записи (заголовок страницы, как «Аккаунт Apple»)
            Page acc = build("account");
            it.subtitle = acc.title;
            if (!acc.groups.empty() && !acc.groups.front().rows.empty()) {
                it.title = acc.groups.front().rows.front().title;
                it.icon = acc.groups.front().rows.front().icon;
            }
        } else if (p.id == "suggestion") {
            it.style = PrefsWindow::SideItem::Style::Suggestion;
            it.badge = L"1";
            it.id = "general/update";
        }
        out.push_back(std::move(it));
    }
    return out;
}

Page PrefsApp::build(const std::string& id) {
    ctx_.pageId = id;
    auto it = reg_.pages.find(id);
    // Страница с параметром («notifications/app:<приложение>») — по части до «:»
    if (it == reg_.pages.end() && id.find(':') != std::string::npos) it = reg_.pages.find(id.substr(0, id.find(':')));
    if (it == reg_.pages.end()) {
        Page p;
        p.id = id;
        p.title = L"Нет такой страницы";
        return p;
    }
    Page p = it->second(ctx_);
    p.id = id;
    return p;
}

void PrefsApp::buildSearchIndex() {
    index_.clear();
    indexLang_ = lang::generation();
    // Ищем и по русской строке, и по её переводу (английский интерфейс — английские слова)
    auto both = [](const std::wstring& s) {
        const std::wstring t = lang::tr(s);
        return t == s ? s : s + L" " + t;
    };
    std::map<std::string, std::wstring> titles;
    for (const PaneDef& p : reg_.panes) titles[p.id] = p.title;
    for (const auto& [id, fn] : reg_.pages) {
        if (id == "account") continue;
        Page p = fn(ctx_);
        std::string side = win_.sideOf ? win_.sideOf(id) : id;
        std::wstring where = titles.count(side) ? titles[side] : p.title;
        // Сама страница
        IndexEntry pe;
        pe.page = id;
        pe.title = p.title;
        pe.where = where;
        pe.text = lowerW(both(p.title));
        index_.push_back(pe);
        for (const Group& g : p.groups)
            for (const Row& r : g.rows) {
                if (r.title.empty() && r.desc.empty()) continue;
                IndexEntry e;
                e.page = id;
                e.row = r.id;
                e.title = r.title.empty() ? r.desc.substr(0, 60) : r.title;
                e.where = where;
                std::wstring text = both(r.title) + L" " + both(r.desc) + L" " + both(g.title);
                for (const Option& o : r.options) text += L" " + both(o.title);
                for (const std::string& k : r.keywords) text += L" " + widen(k); // синонимы — свои у каждого языка
                e.text = lowerW(text);
                index_.push_back(std::move(e));
            }
    }
    indexed_ = true;
}

std::vector<PrefsWindow::SearchHit> PrefsApp::search(const std::wstring& q0) {
    if (!indexed_ || indexLang_ != lang::generation()) buildSearchIndex();
    const std::wstring q = lowerW(q0);
    std::vector<PrefsWindow::SearchHit> out;
    std::set<std::string> seen;
    for (const PaneDef& p : reg_.panes)
        for (const std::wstring& k : p.keywords)
            if ((lowerW(k).find(q) != std::wstring::npos || lowerW(lang::tr(k)).find(q) != std::wstring::npos) && seen.insert(p.id + "#").second)
                out.push_back({p.id, {}, p.title, p.title});
    for (const IndexEntry& e : index_)
        if (e.text.find(q) != std::wstring::npos && seen.insert(e.page + "#" + e.row).second) out.push_back({e.page, e.row, e.title, e.where});
    return out;
}

void PrefsApp::openPage(const std::wstring& pane, const std::wstring& row) {
    std::string page = pane.empty() ? win_.page() : pageForUri(pane);
    if (page.empty() || !reg_.pages.count(page.substr(0, page.find(':')))) page = win_.page().empty() ? "general" : win_.page();
    win_.showWindow();
    if (page != win_.page() || !row.empty()) win_.navigate(page, true, narrow(row));
}

// ───────────────────────────── цикл ─────────────────────────────

void PrefsApp::frame() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const double dt = std::clamp(double(now.QuadPart - lastTick_.QuadPart) / double(freq_.QuadPart), 0.0, 0.05);
    lastTick_ = now;
    bool anim = win_.tick(dt);
    anim |= menus_.tick(dt);
    win_.render();
    menus_.render();
    if (!anim && !win_.needsRender() && !menus_.needsRender()) clock_.setRunning(false);
}

LRESULT PrefsApp::onMessage(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_COPYDATA: {
        const auto* cd = reinterpret_cast<const COPYDATASTRUCT*>(lp);
        if (cd && cd->dwData == kOpenPane) {
            // Приложение уже выходит — FALSE: повторный запуск дождётся нашего выхода и откроется сам (runSettingsApp)
            if (quitting_) return FALSE;
            std::wstring s((const wchar_t*)cd->lpData, cd->cbData / sizeof(wchar_t));
            const size_t nl = s.find(L'\n');
            openPage(s.substr(0, nl), nl == std::wstring::npos ? L"" : s.substr(nl + 1));
            return TRUE;
        }
        return FALSE;
    }
    case WM_APP_WINCAPTURE:
        if (wp == WindowCaptures::kService) {
            captures_.service();
            return 0;
        }
        if (captures_.fetchAll()) {
            if (captures_.takeResized()) updateLayers();
            for (auto& b : backdrops_) b->update();
            captures_.clearDirty();
        }
        return 0;
    case WM_APP_BACKDROP:
        if (wp < backdrops_.size()) backdrops_[wp]->update();
        return 0;
    case WM_APP_WINEVENT:
        layersPending_ = false;
        updateLayers();
        return 0;
    case WM_APP_HOOK_MOUSE: {
        InputHooks::get().acknowledge();
        if (wp == WM_MOUSEMOVE) InputHooks::get().moveConsumed();
        menus_.onHookMouse(wp, POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)});
        return 0;
    }
    case WM_APP_HOOK_KEY:
        InputHooks::get().acknowledge();
        menus_.onHookKey((DWORD)wp);
        return 0;
    case WM_APP_AUDIO:
        // 1 — громкость сменили мы сами (ползунок уже там, где надо), 3 — громкость программ (её в настройках нет)
        if (wp == 1 || wp == 3) {
            win_.invalidate();
            return 0;
        }
        if (wp == 2) audio_.attachDefault();
        win_.refreshSoon();
        return 0;
    case WM_APP_RADIO:
    case WM_APP_DEVICES:
    case WM_APP_BRIGHTNESS:
    case WM_APP_MEDIA:
        win_.refreshSoon();
        return 0;
    case WM_POWERBROADCAST:
        win_.refresh();
        return TRUE;
    case WM_SETTINGCHANGE:
        if (wp == SPI_SETWORKAREA) SetTimer(wnd_, kTimerDisplays, 160, nullptr);
        if (wp == SPI_SETDESKWALLPAPER)
            for (auto& b : backdrops_) {
                b->reloadWallpaper();
                b->update();
            }
        if (lp && wcscmp(reinterpret_cast<const wchar_t*>(lp),L"ImmersiveColorSet")==0) {
            const bool wasDark=cfg_.isDark();
            cfg_.refreshAppearance();
            win_.appearanceChanged(wasDark);
        }
        win_.refresh();
        win_.invalidate();
        return 0;
    case WM_DPICHANGED:
    case WM_APP_MONITOR_DPI:
    case WM_DISPLAYCHANGE:
        if (!SetTimer(wnd_, kTimerDisplays, 160, nullptr)) displaysPending_ = true;
        return 0;
    case WM_TIMER:
        if (wp == kTimerDisplays) {
            KillTimer(wnd_, kTimerDisplays);
            displaysPending_ = true;
        } else if (wp == kTimerSelfTest) {
            KillTimer(wnd_, kTimerSelfTest);
            runSelfTestStep();
        } else if (wp == kTimerSnapshot) {
            // Снимок — когда картинки (фото учётной записи, значки программ) загрузились, но не дольше ~4 с
            if (win_.imagesPending() && ++snapshotWaits_ < 25) {
                SetTimer(wnd_, kTimerSnapshot, 150, nullptr);
                return 0;
            }
            KillTimer(wnd_, kTimerSnapshot);
            win_.requestSnapshot(opts_.snapshot, [this] {
                // Где окно на экране — чтобы наложить снимок на кадр Mac
                std::wstring txt = opts_.snapshot;
                if (txt.size() > 4) txt.resize(txt.size() - 4);
                if (FILE* f = nullptr; _wfopen_s(&f, (txt + L".txt").c_str(), L"w") == 0 && f) {
                    const RECT r = win_.screenRect();
                    fprintf(f, "window %ld %ld %ld %ld\nscale %.3f\nmargin %.0f\n", r.left, r.top, r.right, r.bottom, win_.scale(),
                            win_.shadowMargin());
                    fclose(f);
                }
                if (opts_.exitAfter) PostMessageW(wnd_, WM_CLOSE, 0, 0);
            });
            SetTimer(wnd_, kTimerQuit, 6000, nullptr);
        } else if (wp == kTimerQuit) {
            KillTimer(wnd_, kTimerQuit);
            if (opts_.exitAfter) PostMessageW(wnd_, WM_CLOSE, 0, 0);
        } else if (wp == kTimerTool) {
            KillTimer(wnd_, kTimerTool);
            if (!opts_.dumpPages.empty()) dumpPages(opts_.dumpPages);
            if (!opts_.verifyWrites.empty()) verifyWrites(opts_.verifyWrites);
            if (!opts_.bench.empty()) {
                const std::string report = win_.bench();
                FILE* f = nullptr;
                if (_wfopen_s(&f, opts_.bench.c_str(), L"wb") == 0 && f) {
                    fwrite(report.data(), 1, report.size(), f);
                    fclose(f);
                }
            }
            PostMessageW(wnd_, WM_CLOSE, 0, 0);
        } else if (wp == kTimerConfig) {
            KillTimer(wnd_, kTimerConfig);
            cfg_.load(configDir_);
            applyAppleIconSettings(cfg_);
            appleicons::load(configDir_);
            design().reload();
            applyTextRendering();
            applyLanguage();
            win_.refresh();
            win_.invalidate();
            TLOG("settings: config reloaded");
        } else if (captures_.takePruneTimer(wp)) {
            if (!quitting_ && !menus_.tracking()) updateLayers();
        } else if (wp == kTimerUserApply) {
            KillTimer(wnd_, kTimerUserApply);
            applyUserChange();
        } else if (wp == ClickAll::kTimer) {
            KillTimer(wnd_, ClickAll::kTimer);
            clickAllStep();
        } else if (wp == kTimerUser) {
            KillTimer(wnd_, kTimerUser);
            const FILETIME t = fileWriteTime(Config::userPath());
            // Наблюдатель видит любую запись в папке (журнал, последняя открытая страница) — перечитываем, только если
            // сменился сам user.json. Свою запись мы уже применили — чужая (меню Dock, галерея Пункта управления)
            // перечитывается. (Раньше первая же запись в папку после запуска перечитывала всё: настройки, шрифты, страницу)
            if (CompareFileTime(&t, &userSeen_) != 0 && CompareFileTime(&t, &userTime_) != 0) {
                userSeen_ = t;
                const bool wasDark=cfg_.isDark();
                cfg_.load(configDir_);
                win_.appearanceChanged(wasDark);
                applyAppleIconSettings(cfg_);
                design().reload();
                applyTextRendering();
                applyLanguage();
                win_.refresh();
            }
        }
        return 0;
    case WM_APP_COMMIT:
        dev_.flushCommit(); // модальный цикл (перетаскивание окна, диалог): главного цикла нет
        return 0;
    case WM_APP_DEVICELOST: {
        // Видеодрайвер сбросился или обновился: окно на старом устройстве больше не рисуется — перезапуститься на той
        // же странице (runSettingsApp). Инструменты (снимки, самопроверка) только пишут это в лог
        const bool tool = !opts_.snapshot.empty() || !opts_.selfTest.empty() || !opts_.dumpPages.empty() || !opts_.verifyWrites.empty() ||
                          !opts_.clickAll.empty() || !opts_.bench.empty();
        if (tool) return 0;
        g_relaunchPane = widen(win_.page());
        exitCode_ = (int)kExitDeviceLost;
        quitting_ = true;
        PostQuitMessage(0);
        return 0;
    }
    case WM_CLOSE:
        // Окно закрылось, но, пока это сообщение шло, повторный запуск открыл его снова (openPage) — приложение остаётся
        if (wp == kClosedByWindow && win_.hwnd() && IsWindowVisible(win_.hwnd())) return 0;
        quitting_ = true;
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(wnd_, msg, wp, lp);
}

int PrefsApp::run(const LaunchOptions& opts) {
    opts_ = opts;
    logInit(appDataDir() + (opts_.selfTest.empty() && opts_.snapshot.empty() ? L"\\settings-log.txt" : L"\\settings-test-log.txt"));
    if (!init()) {
        shutdown();
        return 2;
    }
    for (;;) {
        HANDLE handles[3];
        DWORD n = 0;
        handles[n++] = clock_.tickEvent();
        DWORD userIndex = MAXDWORD, configIndex = MAXDWORD;
        if (userWatch_ != INVALID_HANDLE_VALUE) {
            userIndex = n;
            handles[n++] = userWatch_;
        }
        if (configWatch_ != INVALID_HANDLE_VALUE) {
            configIndex = n;
            handles[n++] = configWatch_;
        }
        const DWORD r = MsgWaitForMultipleObjectsEx(n, handles, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (r == WAIT_OBJECT_0) {
            frame();
            dev_.flushCommit();
        } else if (r == WAIT_FAILED) {
            TLOG("settings: message wait failed %lu", GetLastError());
            shutdown();
            return 2;
        } else if (userIndex < n && r == WAIT_OBJECT_0 + userIndex) {
            if (!FindNextChangeNotification(userWatch_)) {
                FindCloseChangeNotification(userWatch_);
                userWatch_ = INVALID_HANDLE_VALUE;
            }
            SetTimer(wnd_, kTimerUser, 200, nullptr);
        } else if (configIndex < n && r == WAIT_OBJECT_0 + configIndex) {
            if (!FindNextChangeNotification(configWatch_)) {
                FindCloseChangeNotification(configWatch_);
                configWatch_ = INVALID_HANDLE_VALUE;
            }
            SetTimer(wnd_, kTimerConfig, 200, nullptr); // редактор пишет файл в несколько приёмов — ждём, пока затихнет
        }
        MSG msg;
        for (int i = 0; i < 96 && PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE); ++i) {
            if (msg.message == WM_QUIT) {
                shutdown();
                return exitCode_ ? exitCode_ : testFail_ > 0 ? 1 : 0;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        // Удаление фонов — только во внешнем цикле, после выхода из оконных и COM-вызовов.
        if (displaysPending_) {
            displaysPending_ = false;
            checkDisplays();
        }
        dev_.flushCommit();
    }
}

} // namespace tahoe::prefs
