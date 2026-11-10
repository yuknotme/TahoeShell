#include "setup/SetupApp.h"
#include "core/Config.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "design/Design.h"
#include "platform/AppleIcons.h"
#include "platform/Autostart.h"
#include "platform/Monitors.h"
#include "platform/NotifyIconSettings.h"
#include "render/Backdrop.h"
#include "render/Device.h"
#include "render/FrameClock.h"
#include "render/GlassRenderer.h"
#include "settings/WinSettings.h"
#include "setup/SetupInstall.h"
#include "setup/SetupWindow.h"

#include <cstdio>
#include <fstream>
#include <iterator>

namespace tahoe::setup {

namespace {
constexpr wchar_t kClass[] = L"TahoeShell.Setup";
constexpr UINT_PTR kTimerTest = 1;
const wchar_t* kPageNames[SetupWindow::PageCount] = {L"hello", L"language", L"appearance", L"dock", L"extras", L"install", L"done"};

std::wstring quote(const std::wstring& s) { return L"\"" + s + L"\""; }

// Значок «Ассистента настройки» Mac из выгрузки — окну в панели задач Windows (нет выгрузки — значок программы)
HICON setupIcon(int px) {
    const std::wstring path = appleicons::app(L"Setup Assistant", appleicons::Style::Default, px);
    if (path.empty()) return nullptr;
    std::ifstream f(path, std::ios::binary);
    const std::vector<uint8_t> png((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
    return iconFromPng(png);
}
} // namespace

class SetupApp {
public:
    int run(const Options& opts);

private:
    bool init();
    void shutdown();
    void frame();
    void requestFrame();
    void startInstall(const Choices& ch);
    bool tool() const { return !opts_.snapshot.empty() || !opts_.selfTest.empty(); }
    LRESULT onMessage(UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp);
    // Самопроверка: шаги по будильнику, каждый говорит, через сколько мс следующий (< 0 — конец)
    void buildSelfTest();
    void testStep();
    void check(bool ok, const std::string& what);
    void note(const std::string& line);
    void shot(const std::wstring& name);

    Options opts_;
    HWND wnd_ = nullptr;
    Device dev_;
    Config cfg_;
    GlassRenderer glass_;
    FrameClock clock_;
    MonitorInfo monitor_;
    std::unique_ptr<Backdrop> backdrop_; // снимки: обои под окном (на картинке окно — поверх них, как на экране)
    SetupWindow win_;
    Installer installer_;
    InstallTargets targets_;
    LARGE_INTEGER freq_{}, lastTick_{};
    int exitCode_ = 1;
    bool finished_ = false; // «Начать»: окно растворяется, потом выход
    std::vector<std::function<int()>> steps_;
    size_t step_ = 0;
    int fails_ = 0, passes_ = 0;
    FILE* log_ = nullptr;
    FILETIME userTime_{}; // самопроверка: личные настройки пользователя не меняются
    HICON iconBig_ = nullptr, iconSmall_ = nullptr;
};

namespace {
SetupApp* g_app = nullptr;
}

LRESULT CALLBACK SetupApp::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_app && g_app->wnd_ == hwnd) return g_app->onMessage(msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void SetupApp::requestFrame() {
    if (!clock_.running()) QueryPerformanceCounter(&lastTick_);
    clock_.setRunning(true);
}

bool SetupApp::init() {
    QueryPerformanceFrequency(&freq_);
    QueryPerformanceCounter(&lastTick_);
    if (!opts_.appearance.empty()) cfg_.forceAppearance(opts_.appearance == L"dark" ? "dark" : "light");
    if (!opts_.accent.empty()) cfg_.forceAccent(narrow(opts_.accent));
    if (tool()) cfg_.ignoreUserForTest(true); // снимки и проверки — как на новом ПК, без личных настроек
    if (!opts_.backdrop.empty()) Backdrop::setWallpaperOverride(opts_.backdrop);
    if (!cfg_.load(opts_.configDir)) TLOG("setup: config incomplete");
    // Язык: --lang; снимки и проверки без него — по-русски (как у остальных окон)
    if (!opts_.lang.empty()) lang::force(narrow(opts_.lang));
    else if (tool()) lang::force("ru");
    appleicons::load(opts_.configDir); // картинки «Оформления» — из значков Apple в пакете
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.lpszClassName = kClass;
    RegisterClassExW(&wc);
    g_app = this;
    wnd_ = CreateWindowExW(WS_EX_TOOLWINDOW, kClass, L"TahoeShell Setup", WS_POPUP, 0, 0, 0, 0, nullptr, nullptr, inst, nullptr);
    if (!wnd_) return false;
    if (!dev_.create()) return false;
    dev_.lostNotify = wnd_;
    dev_.commitNotify = wnd_; // окна — одним Commit в конце кадра (render/Surface)
    design().init(&dev_, &cfg_);
    if (!glass_.init(dev_, opts_.shaderDir)) TLOG("setup: glass shader failed");
    clock_.start();
    monitor_ = primaryMonitor();
    if (tool()) {
        backdrop_ = std::make_unique<Backdrop>();
        backdrop_->startWallpaper(dev_, monitor_.handle, monitor_.rect);
    }

    win_.init(GlassPopup::Env{&dev_, &cfg_, &glass_, [this] { requestFrame(); }});
    win_.windowTitle = L"Настройка TahoeShell";
    win_.onInstall = [this](const Choices& ch) { startInstall(ch); };
    win_.onFinish = [this] {
        exitCode_ = 0;
        finished_ = true;
        win_.hide(true);
    };
    win_.onCancel = [this] {
        if (!finished_) PostMessageW(wnd_, WM_CLOSE, 0, 0);
    };
    // Выбор по умолчанию — как у оболочки (config/theme.json и уже имеющиеся личные настройки); язык — как у Windows
    const Theme& th = cfg_.theme();
    Choices ch;
    ch.lang = lang::current() == lang::Lang::En ? "en" : "ru";
    ch.appearance = th.appearance == "light" || th.appearance == "dark" ? th.appearance : "auto";
    if (!opts_.appearance.empty()) ch.appearance = opts_.appearance == L"dark" ? "dark" : "light"; // --appearance: снимки
    ch.accent = th.accent;
    ch.dockEdge = th.dock.position == DockEdge::Left ? "left" : th.dock.position == DockEdge::Right ? "right" : "bottom";
    ch.iconStyle = th.dock.iconStyle == IconStyle::Plate ? "plate" : th.dock.iconStyle == IconStyle::Original ? "original" : "auto";
    ch.dockSize = th.dock.iconSize;
    ch.magnify = th.dock.magnification;
    ch.appStore = true; // значки из App Store — с согласия; на этом шаге его и спрашивают
    ch.sounds = th.uiSounds;
    // Повторная настройка (--setup при готовых настройках): автозапуск, журнал буфера обмена и значки App Store — как
    // сейчас. Раньше они всегда начинались включёнными, и выключенный автозапуск после --setup возвращался сам.
    // Первый запуск (личных настроек нет) и снимки/самопроверка — как раньше, всё включено
    if (!tool() && fileExists(Config::userPath())) {
        ch.autostart = autostartEnabled();
        ch.clipboard = win::regDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Clipboard", L"EnableClipboardHistory", 0) != 0;
        ch.appStore = th.appStoreIcons;
    }
    InstallState found;
    found.fontsFound = fontsAvailable(dev_.dwrite.Get());
    found.iconsFound = iconsAvailable();
    win_.setInstall(found);
    // Куда ставить: личные настройки и отметка — в папку данных; запуск при входе — той же командой, что у Настроек
    wchar_t exe[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
    targets_.userJson = Config::userPath();
    targets_.doneMarker = doneMarkerPath();
    targets_.autostartCmd = quote(exe) + L" --config " + quote(opts_.configDir);
    if (!opts_.shaderDir.empty()) targets_.autostartCmd += L" --shaders " + quote(opts_.shaderDir);
    if (tool()) {
        // Самопроверка и снимки систему и личные настройки не трогают — всё в свою папку
        const std::wstring dir = opts_.selfTest.empty() ? appDataDir() + L"\\setup-test" : opts_.selfTest;
        CreateDirectoryW(dir.c_str(), nullptr);
        targets_ = InstallTargets{dir + L"\\user.json", dir + L"\\setup-done", L"", false};
        DeleteFileW(targets_.userJson.c_str());
        DeleteFileW(targets_.doneMarker.c_str());
        userTime_ = fileWriteTime(Config::userPath());
        win_.setTestMode();
    }
    const bool windowsDark = opts_.appearance.empty() ? win::windowsDark() : opts_.appearance == L"dark";
    win_.open(monitor_, ch, windowsDark, backdrop_.get());
    iconBig_ = setupIcon(256);
    iconSmall_ = setupIcon(32);
    if (iconBig_) SendMessageW(win_.inputWindow(), WM_SETICON, ICON_BIG, (LPARAM)iconBig_);
    if (iconSmall_) SendMessageW(win_.inputWindow(), WM_SETICON, ICON_SMALL, (LPARAM)iconSmall_);

    if (!opts_.snapshot.empty()) {
        int page = SetupWindow::Hello;
        for (int i = 0; i < SetupWindow::PageCount; ++i)
            if (opts_.page == kPageNames[i]) page = i;
        win_.testGo(page);
        if (page == SetupWindow::Install) {
            InstallState s = found;
            s.done = 2; // посреди установки
            win_.setInstall(s);
        }
        win_.testSettle();
        steps_ = {[this] { return 500; }, // картинки и шрифты — загрузились
                  [this] {
                      win_.requestSnapshot(opts_.snapshot, [this] {
                          exitCode_ = 0;
                          if (opts_.exitAfter) PostMessageW(wnd_, WM_CLOSE, 0, 0);
                      });
                      return -1;
                  }};
        SetTimer(wnd_, kTimerTest, 10, nullptr);
    }
    if (!opts_.selfTest.empty()) {
        _wfopen_s(&log_, (opts_.selfTest + L"\\selftest.log").c_str(), L"w");
        buildSelfTest();
        SetTimer(wnd_, kTimerTest, 300, nullptr);
    }
    TLOG("setup: started (%s), SF Pro %s, Apple icons %s", narrow(monitor_.device).c_str(), found.fontsFound ? "yes" : "no",
         found.iconsFound ? "yes" : "no");
    return true;
}

void SetupApp::shutdown() {
    win_.destroy();
    backdrop_.reset();
    if (iconBig_) DestroyIcon(iconBig_);
    if (iconSmall_) DestroyIcon(iconSmall_);
    iconBig_ = iconSmall_ = nullptr;
    clock_.stop();
    if (log_) fclose(log_);
    log_ = nullptr;
    if (wnd_) DestroyWindow(wnd_);
    wnd_ = nullptr;
    g_app = nullptr;
}

void SetupApp::startInstall(const Choices& ch) {
    InstallState found = installer_.state();
    found.fontsFound = fontsAvailable(dev_.dwrite.Get());
    found.iconsFound = iconsAvailable();
    TLOG("setup: install (lang %s, appearance %s, accent %s, dock %s %.0f, magnify %d, autostart %d, clipboard %d, App Store %d, sounds %d)",
         ch.lang.c_str(), ch.appearance.c_str(), ch.accent.c_str(), ch.dockEdge.c_str(), ch.dockSize, ch.magnify, ch.autostart, ch.clipboard,
         ch.appStore, ch.sounds);
    installer_.start(ch, cfg_, targets_, found, wnd_);
}

void SetupApp::frame() {
    LARGE_INTEGER now;
    QueryPerformanceCounter(&now);
    const double dt = std::clamp(double(now.QuadPart - lastTick_.QuadPart) / double(freq_.QuadPart), 0.0, 0.05);
    lastTick_ = now;
    const bool anim = win_.tick(dt);
    win_.render();
    if (!anim && !win_.needsRender()) clock_.setRunning(false);
    // «Начать»: окно растворилось — выход (сторож запустит оболочку)
    if (finished_ && !win_.visible() && opts_.selfTest.empty()) PostMessageW(wnd_, WM_CLOSE, 0, 0);
}

LRESULT SetupApp::onMessage(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_APP_SETUP:
        win_.setInstall(installer_.state());
        return 0;
    case WM_TIMER:
        if (wp == kTimerTest) {
            KillTimer(wnd_, kTimerTest);
            testStep();
        }
        return 0;
    case WM_APP_COMMIT:
        dev_.flushCommit();
        return 0;
    case WM_APP_DEVICELOST:
        // Видеодрайвер сбросился: окно больше не рисуется — выход; следующий запуск откроет ассистент снова
        TLOG("setup: GPU device lost");
        PostQuitMessage(0);
        return 0;
    case WM_CLOSE:
        PostQuitMessage(0);
        return 0;
    }
    return DefWindowProcW(wnd_, msg, wp, lp);
}

// ───────────────────────────── самопроверка ─────────────────────────────

void SetupApp::note(const std::string& line) {
    TLOG("setup test: %s", line.c_str());
    if (log_) {
        fprintf(log_, "%s\n", line.c_str());
        fflush(log_);
    }
}

void SetupApp::check(bool ok, const std::string& what) {
    ++(ok ? passes_ : fails_);
    note(std::string(ok ? "PASS " : "FAIL ") + what);
}

void SetupApp::shot(const std::wstring& name) { win_.requestSnapshot(opts_.selfTest + L"\\setup-" + name + L".png", nullptr); }

void SetupApp::testStep() {
    while (step_ < steps_.size()) {
        const int wait = steps_[step_++]();
        if (wait < 0) break;
        SetTimer(wnd_, kTimerTest, (UINT)std::max(1, wait), nullptr);
        return;
    }
    if (opts_.selfTest.empty()) return;
    note("total: " + std::to_string(passes_) + " passed, " + std::to_string(fails_) + " failed");
    // Английский прогон: строки без перевода — в файл (как у самопроверки оболочки)
    if (lang::en()) {
        std::string missing;
        for (const std::wstring& s : lang::missing()) missing += narrow(s) + "\n";
        writeFileUtf8(opts_.selfTest + L"\\lang-missing.txt", missing);
    }
    PostMessageW(wnd_, WM_CLOSE, 0, 0);
}

void SetupApp::buildSelfTest() {
    auto& s = steps_;
    auto settle = [this](int page) {
        win_.testGo(page);
        win_.testSettle();
    };
    // «Привет»: приветствия сменяют друг друга; внизу справа — «Продолжить»
    s.push_back([this] { return 1200; });
    s.push_back([this] {
        check(win_.page() == SetupWindow::Hello, "opens on «Hello»");
        check(win_.hasHit("nav.next") && !win_.hasHit("nav.back"), "«Hello»: only «Continue» at the bottom right");
        shot(L"hello");
        return 300;
    });
    s.push_back([this] {
        win_.testActivate("nav.next");
        return 1000;
    });
    s.push_back([this] {
        check(win_.page() == SetupWindow::Language && win_.settled(), "«Hello» → «Language»: the step slides in and settles");
        const std::string was = win_.choices().lang;
        win_.testActivate(was == "en" ? "lang.ru" : "lang.en");
        check(lang::current() == (was == "en" ? lang::Lang::Ru : lang::Lang::En), "language switches at once");
        win_.testActivate("lang." + was);
        check(win_.choices().lang == was, "language: back to " + was);
        return 500;
    });
    s.push_back([this] {
        shot(L"language");
        return 300;
    });
    s.push_back([this] {
        win_.testActivate("nav.next");
        return 1000;
    });
    s.push_back([this] {
        check(win_.page() == SetupWindow::Appearance, "«Continue» → «Appearance»");
        win_.testActivate("look.light");
        return 1500;
    });
    s.push_back([this] {
        check(win_.darkness() < 0.02f, "light appearance: the theme flows to light");
        shot(L"appearance-light");
        return 300;
    });
    s.push_back([this] {
        win_.testActivate("look.dark");
        return 200;
    });
    s.push_back([this] {
        const float d = win_.darkness();
        check(d > 0.02f && d < 0.98f, "the theme changes smoothly (in 0.2 s: " + std::to_string(d) + ")");
        return 1300;
    });
    s.push_back([this] {
        check(win_.darkness() > 0.98f, "dark appearance: the theme flows to dark");
        win_.testActivate("accent.purple");
        check(win_.choices().accent == "purple", "accent: purple");
        return 900;
    });
    s.push_back([this] {
        shot(L"appearance-dark");
        return 300;
    });
    s.push_back([this] {
        win_.testActivate("accent.multicolor");
        win_.testActivate("nav.next");
        return 1000;
    });
    s.push_back([this] {
        check(win_.page() == SetupWindow::Dock, "«Continue» → «Dock»");
        win_.testActivate("dock.edge.left");
        check(win_.choices().dockEdge == "left", "Dock position: left");
        const bool mag = win_.choices().magnify;
        win_.testActivate("dock.magnify");
        check(win_.choices().magnify != mag, "magnification switch flips");
        win_.testActivate("dock.magnify");
        // Ползунок размера: нажали у левого края — наименьший, протянули к правому — наибольший
        RectF r;
        if (win_.hitRect("dock.size", r)) {
            const float k = win_.scale();
            const auto& d = cfg_.theme().dock;
            win_.testMouse(WM_LBUTTONDOWN, (r.x + 2) / k, r.cy() / k);
            check(std::fabs(win_.choices().dockSize - d.minIconSize) < 1.5f, "size slider: pressed at the left end — smallest");
            win_.testMouse(WM_MOUSEMOVE, (r.right() - 2) / k, r.cy() / k);
            check(std::fabs(win_.choices().dockSize - d.maxIconSize) < 1.5f, "size slider: dragged to the right end — largest");
            win_.testMouse(WM_MOUSEMOVE, r.cx() / k, r.cy() / k);
            win_.testMouse(WM_LBUTTONUP, r.cx() / k, r.cy() / k);
        } else {
            check(false, "size slider is on the page");
        }
        return 900;
    });
    s.push_back([this] {
        // Кольцо выбора переехало само, без движения мыши (цель пружины ставится при рисовании — кадры не должны встать)
        check(win_.testAnim("dock.edge.left#s") > 0.98f && win_.testAnim("dock.edge.bottom#s") < 0.02f,
              "the selection ring moves to the chosen card by itself");
        shot(L"dock-dark");
        return 300;
    });
    s.push_back([this] {
        win_.testActivate("nav.back");
        return 900;
    });
    s.push_back([this] {
        check(win_.page() == SetupWindow::Appearance, "«Back» returns to «Appearance»");
        win_.testActivate("nav.next");
        return 700;
    });
    s.push_back([this] {
        win_.testActivate("nav.next");
        return 1000;
    });
    // Переключатель — мышью: зажатая «таблетка» — стекло, отпустили — перебегает стеклом и снова становится белой
    s.push_back([this] {
        check(win_.page() == SetupWindow::Extras, "«Continue» → «A few more things»");
        RectF r;
        if (!win_.hitRect("sw.sounds", r)) {
            check(false, "sounds switch is on the page");
            return 0;
        }
        const float k = win_.scale();
        win_.testMouse(WM_LBUTTONDOWN, r.cx() / k, r.cy() / k);
        return 150;
    });
    s.push_back([this] {
        check(win_.testAnim("sw.sounds#g") > 0.6f, "a held switch knob turns into glass");
        shot(L"switch-held");
        return 200;
    });
    s.push_back([this] {
        RectF r;
        win_.hitRect("sw.sounds", r);
        const float k = win_.scale();
        const bool snd = win_.choices().sounds;
        win_.testMouse(WM_LBUTTONUP, r.cx() / k, r.cy() / k);
        check(win_.choices().sounds != snd, "sounds switch flips");
        return 70;
    });
    s.push_back([this] {
        const float t = win_.testAnim("sw.sounds#k");
        check(t > 0.05f && t < 0.95f && win_.testAnim("sw.sounds#g") > 0.5f, "the knob runs across as glass");
        shot(L"switch-travel");
        return 900;
    });
    s.push_back([this] {
        const float t = win_.testAnim("sw.sounds#k"), target = win_.choices().sounds ? 1.0f : 0.0f;
        check(std::fabs(t - target) < 0.01f && win_.testAnim("sw.sounds#g") < 0.02f, "the knob lands and turns white again");
        return 100;
    });
    s.push_back([this] {
        shot(L"extras-dark");
        return 300;
    });
    s.push_back([this] {
        win_.testActivate("nav.next");
        return 400;
    });
    s.push_back([this] {
        check(win_.page() == SetupWindow::Install, "«Continue» → installation starts");
        shot(L"install-dark");
        return 300;
    });
    // Установка: шаги по одному, потом сам переходит на «Готово»
    for (int i = 0; i < 12; ++i)
        s.push_back([this] { return win_.page() == SetupWindow::Done ? 0 : 500; });
    s.push_back([this] {
        check(win_.page() == SetupWindow::Done, "installation finishes and moves on to «All set»");
        bool ok = false;
        const Json u = Json::parse(readFileUtf8(targets_.userJson, &ok));
        check(ok && u.at("theme.dock.position").str("") == "left", "user.json: Dock position written");
        check(ok && u.at("theme.appearance").str("") == "dark", "user.json: appearance written");
        check(ok && u.at("theme.language").str("") == win_.choices().lang, "user.json: language written");
        check(fileExists(targets_.doneMarker), "«setup done» mark written");
        const FILETIME now = fileWriteTime(Config::userPath());
        check(CompareFileTime(&now, &userTime_) == 0, "the user's own user.json is untouched");
        return 900;
    });
    s.push_back([this] {
        shot(L"done-dark");
        return 300;
    });
    // Светлое оформление тех же шагов — снимками (без анимации)
    for (int p : {(int)SetupWindow::Dock, (int)SetupWindow::Extras, (int)SetupWindow::Install, (int)SetupWindow::Done})
        s.push_back([this, p, settle] {
            win_.testDark(false);
            settle(p);
            shot(std::wstring(kPageNames[p]) + L"-light");
            return 400;
        });
    s.push_back([this, settle] {
        const auto& st = win_.renderStats();
        const double avg = st.frames ? st.sumMs / st.frames : 0;
        char buf[160];
        snprintf(buf, sizeof(buf), "frames %d, average %.2f ms, longest %.2f ms (glass %.2f, content %.2f)", st.frames, avg, st.maxMs,
                 st.frames ? st.glassMs / st.frames : 0, st.frames ? st.contentMs / st.frames : 0);
        note(buf);
        check(avg < 6.0, "a frame is drawn in under 6 ms on average");
        win_.testDark(true);
        settle(SetupWindow::Done);
        win_.testActivate("nav.next");
        return 1500;
    });
    s.push_back([this] {
        check(!win_.visible(), "«Get Started»: the assistant fades out");
        return -1;
    });
}

int SetupApp::run(const Options& opts) {
    opts_ = opts;
    logInit(appDataDir() + (tool() ? L"\\setup-test-log.txt" : L"\\setup-log.txt"));
    if (!init()) {
        shutdown();
        return 1;
    }
    for (;;) {
        HANDLE h = clock_.tickEvent();
        const DWORD r = MsgWaitForMultipleObjectsEx(1, &h, INFINITE, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        if (r == WAIT_OBJECT_0) {
            frame();
            dev_.flushCommit();
        }
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) {
                shutdown();
                if (!opts_.selfTest.empty()) return fails_ ? 1 : 0;
                return exitCode_;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        dev_.flushCommit();
    }
}

int run(const Options& opts) {
    HANDLE mutex = nullptr;
    if (opts.snapshot.empty() && opts.selfTest.empty()) {
        mutex = CreateMutexW(nullptr, TRUE, L"Local\\TahoeShell.Setup");
        if (GetLastError() == ERROR_ALREADY_EXISTS) {
            CloseHandle(mutex);
            return 2; // уже открыт (двойной щелчок по exe дважды)
        }
    }
    SetCurrentProcessExplicitAppUserModelID(L"TahoeShell.Setup");
    if (FAILED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED))) return 1;
    int code = 1;
    {
        SetupApp app;
        code = app.run(opts);
    }
    CoUninitialize();
    if (mutex) CloseHandle(mutex);
    return code;
}

bool runAndWait(const std::wstring& configDir, const std::wstring& shaderDir) {
    wchar_t exe[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
    std::wstring cmd = quote(exe) + L" --app setup --config " + quote(configDir);
    if (!shaderDir.empty()) cmd += L" --shaders " + quote(shaderDir);
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    AllowSetForegroundWindow(ASFW_ANY); // окно ассистента — на передний план
    if (!CreateProcessW(exe, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
        TLOG("setup: cannot start the assistant (%lu) - starting the shell with defaults", GetLastError());
        return true;
    }
    CloseHandle(pi.hThread);
    WaitForSingleObject(pi.hProcess, INFINITE);
    DWORD code = 1;
    GetExitCodeProcess(pi.hProcess, &code);
    CloseHandle(pi.hProcess);
    // Ассистент упал — оболочка всё равно запускается (с настройками по умолчанию): без неё на экране ничего бы не было
    if (code >= 0xC0000000u) {
        TLOG("setup: the assistant crashed (0x%08lx) - starting the shell with defaults", code);
        return true;
    }
    return code == 0;
}

} // namespace tahoe::setup
