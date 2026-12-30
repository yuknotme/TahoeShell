// Сборка через tools/quality/BuildLive.ps1. Отдельный процесс, без App, перехватчиков и работы с чужими окнами.
#include "settings/PrefsApp.h"
#include "settings/WinSettings.h"
#include "design/Design.h"
#include "core/Lang.h"
#include "ui/WindowTransition.h"
#include "ui/MenuBar.h"
#include "HookProtocol.h"
#include "core/Paths.h"
#include <chrono>
#include <cstdio>
#include <cstdlib>

namespace tahoe {
namespace {
std::wstring testData;
}
std::wstring appDataDir() { if (testData.empty()) std::abort(); return testData; }
}
using namespace tahoe;
using Clock = std::chrono::steady_clock;
static int countChecks = 0;
static void check(bool ok, const char* what) {
    if (!ok) {
        std::printf("FAIL %s (lastError=%lu)\n", what, GetLastError());
        std::fflush(stdout);
        std::exit(2);
    }
    ++countChecks;
}
static double ms(Clock::time_point t) { return std::chrono::duration<double, std::milli>(Clock::now() - t).count(); }
static void pump() {
    MSG msg{};
    while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
        TranslateMessage(&msg);
        DispatchMessageW(&msg);
    }
}
static HWND specimen(int w, int h) {
    // Окно без владельца нужно DwmRegisterThumbnail. Вне экранов, без активации и без кнопки на панели задач.
    const int x = GetSystemMetrics(SM_XVIRTUALSCREEN) - w - 1500;
    HWND wnd = CreateWindowExW(WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, L"TahoeShell.LocalMotionQA", L"Motion QA",
                                WS_POPUP | WS_CAPTION | WS_BORDER, x, 50, w, h, nullptr, nullptr, GetModuleHandleW(nullptr), nullptr);
    check(wnd != nullptr, "create fixture");
    RECT r{};
    check(GetWindowRect(wnd, &r) && r.right < GetSystemMetrics(SM_XVIRTUALSCREEN) - 300, "offscreen bounds");
    SetWindowPos(wnd, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOACTIVATE | SWP_SHOWWINDOW | SWP_NOMOVE | SWP_NOSIZE);
    UpdateWindow(wnd);
    DwmFlush();
    return wnd;
}
namespace tahoe {
struct MenuBarTestPeer {
    static void run(Device& dev, Config& cfg, const std::wstring& config) {
        design().init(&dev,&cfg);
        auto d=dev.d2d.Get();
        MenuBar bar;
        int redraws=0;
        bar.env_.cfg=&cfg;
        bar.env_.dev=&dev;
        bar.env_.requestFrame=[&]{++redraws;};
        check(SUCCEEDED(d->CreateSolidColorBrush(D2D1::ColorF(1.f,1.f,1.f),&bar.brush_)),"status brush");
        auto pixel=D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED);
        for(float k:{1.f,1.25f,1.5f,2.f}) {
            bar.scale_=k;
            bar.capY_=14*k;
            const auto wh=D2D1::SizeU((UINT)(80*k),(UINT)(28*k));
            ComPtr<ID2D1Bitmap1> target,read;
            check(SUCCEEDED(d->CreateBitmap(wh,nullptr,0,D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,pixel),&target)),"status target");
            check(SUCCEEDED(d->CreateBitmap(wh,nullptr,0,D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_CPU_READ|D2D1_BITMAP_OPTIONS_CANNOT_DRAW,pixel),&read)),"status read");
            MenuBar::StatusSlot slot{MenuBar::Status::ControlCenter};
            slot.x=8*k;slot.w=42*k;
            for(bool enabled:{true,false}) {
                cfg.setUser("theme.menuBar.showPrivacy",Json(enabled));
                check(cfg.load(config),"status config");
                for(int state=0;state<4;++state) {
                    bool mic=(state&1)!=0,camera=(state&2)!=0;
                    bar.setPrivacy(mic,camera);
                    int changes=redraws;
                    bar.setPrivacy(mic,camera);
                    check(redraws==changes,"unchanged privacy report does not redraw");
                    d->SetTarget(target.Get());
                    d->SetTransform(D2D1::Matrix3x2F::Identity());
                    d->BeginDraw();d->Clear(D2D1::ColorF(0.08f,0.09f,0.1f,1.f));
                    bar.drawStatusIcon(d,slot,bar.brush_.Get());
                    check(SUCCEEDED(d->EndDraw()),"status render");
                    d->SetTarget(nullptr);
                    check(SUCCEEDED(read->CopyFromBitmap(nullptr,target.Get(),nullptr)),"status copy");
                    D2D1_MAPPED_RECT mapped{};
                    check(SUCCEEDED(read->Map(D2D1_MAP_OPTIONS_READ,&mapped)),"status readback");
                    const BYTE* center=mapped.bits+((int)(14*k))*mapped.pitch+4*(int)(47*k);
                    const int b=center[0],g=center[1],r=center[2];
                    const bool expected=(!enabled || !state) ? (r<40 && g<40 && b<40) :
                        camera ? (g>185 && r<90 && b<140) : (r>225 && g>130 && g<195 && b<50);
                    read->Unmap();
                    check(expected,"idle, microphone, camera, both priority, disabled");
                    const auto color=bar.brush_->GetColor();
                    check(color.r==1 && color.b==1 && color.g==1 && color.a==1,"brush restored");
                }
            }
        }
        cfg.setUser("theme.menuBar.showPrivacy",Json(true));
        check(cfg.load(config),"restore QA option");
        std::printf("PRIVACY OK 32 D2D renders (4 DPI, both toggle states, 4 camera/mic combinations)\n");
        std::fflush(stdout);
    }
};
}
static void settingsUI(Device& dev, prefs::Registry& registry, const std::wstring& config) {
    // Только наш D3D-буфер. Backdrop и захват окон не создаём. Запись/команды работающей оболочке запрещены.
    win::setSandbox([](const std::wstring&){});
    prefs::registerSidebar(registry);
    GlassRenderer renderer;
    check(renderer.init(dev,L""), "embedded renderer");
    for (int variant = 0; variant < 4; ++variant) {
        const int dpi[] = {100,125,150,200};
        auto app = std::make_unique<prefs::PrefsApp>();
        auto& w = app->win_;
        auto& cfg = app->cfg_;
        app->configDir_ = config;
        lang::force(variant == 1 || variant == 3 ? "en" : "ru");
        cfg.forceAppearance(variant < 2 ? "light" : "dark");
        cfg.forceUiScale(1.f);
        check(cfg.load(config), "UI config");
        cfg.setUser("motion.windowTransition.closeStyle",Json(std::string("lift")));
        check(cfg.load(config), "long picker value");
        design().init(&dev,&cfg);
        prefs::Ctx c{app.get(),&cfg,&w};
        prefs::PrefsWindow::Env env{};
        env.cfg=&cfg;
        env.dev=&dev;
        env.glass=&renderer;
        env.requestFrame=[] {};
        w.sideItems=[&] {
            std::vector<prefs::PrefsWindow::SideItem> items;
            for (auto& p : registry.panes) {
                if (p.id=="account" || p.id=="suggestion") continue;
                prefs::PrefsWindow::SideItem s{};
                s.id=p.id; s.title=p.title; s.icon=p.icon; s.group=p.group;
                items.push_back(std::move(s));
            }
            return items;
        };
        w.sideOf=[](const std::string& id){return id;};
        w.buildPage=[&](const std::string& id) {
            c.pageId=id;
            auto p=registry.pages.at(id)(c);
            p.id=id;
            return p;
        };
        MonitorInfo m;
        m.scale=dpi[variant]/100.f; m.dpi=UINT(96*m.scale);
        int x=GetSystemMetrics(SM_XVIRTUALSCREEN)-7200;
        m.work=m.rect=RECT{x,0,x+4000,2400};
        check(w.create(env,m),"PrefsWindow surfaces");
        w.ignoreRealMouse(true);
        w.setActiveForTest(true);
        for (const auto& target : {std::pair{"dock","window.closeStyle"},std::pair{"menubar","stats.argus"}}) {
            w.navigate(target.first,false);
            w.testReveal(target.second);
            for (int i=0;i<90;++i) w.tick(1.0/60);
            RectF row{},ctrl{};
            check(w.testFind(target.second,row) && w.testFindControl(target.second,ctrl),"row and control rendered");
            check(ctrl.w>0 && ctrl.h>0 && ctrl.x>=row.x-1 && ctrl.x+ctrl.w<=row.x+row.w+1 &&
                  ctrl.cy()>=row.y-1 && ctrl.cy()<=row.y+row.h+1 && ctrl.y>=0 && ctrl.y+ctrl.h<=w.testHeight()+1,"selector inside row");
            const auto path=testData+L"\\"+widen(target.first)+L"-"+std::to_wstring(dpi[variant])+L".png";
            bool done=false;
            w.requestSnapshot(path,[&]{done=true;});
            for (int i=0;!done && i<100;++i) {
                w.tick(1.0/120);
                w.render();
                dev.flushCommit();
                if (!done) Sleep(5);
            }
            check(done && fileExists(path) && !dev.lost,"isolated settings render saved");
            std::printf("prefs %s x%.2f row=%.0f,%.0f %.0fx%.0f control %.0fx%.0f\n",target.first,w.scale(),row.x,row.y,row.w,row.h,ctrl.w,ctrl.h);
            std::fflush(stdout);
        }
        const char* style[]={"depth","lift","dissolve","none"};
        cfg.setUser("motion.windowTransition.closeStyle",Json(std::string(style[variant])));
        check(cfg.load(config),"actual settings window style");
        int closed=0;
        w.onClosed=[&] {++closed;};
        HWND self=w.hwnd();
        SetWindowLongPtrW(self,GWL_EXSTYLE,(GetWindowLongPtrW(self,GWL_EXSTYLE)&~WS_EX_APPWINDOW)|WS_EX_TOOLWINDOW|WS_EX_NOACTIVATE);
        RECT r{};
        check(GetWindowRect(self,&r) && r.right<GetSystemMetrics(SM_XVIRTUALSCREEN)-300,"settings offscreen");
        SetWindowPos(self,HWND_BOTTOM,0,0,0,0,SWP_SHOWWINDOW|SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
        check(IsWindowVisible(self) && GetForegroundWindow()!=self,"offscreen test settings");
        SendMessageW(self,WM_CLOSE,0,0);
        if (variant!=3) {
            check(!closed,"settings close animates");
            SendMessageW(self,WM_CLOSE,0,0);
            w.tick(.072);
            dev.flushCommit();
            check(!closed && IsWindowVisible(self),"double close mid-flight");
            w.tick(.105);
            dev.flushCommit();
        }
        check(closed==1 && !IsWindowVisible(self),"settings close exactly once");
        w.destroy();
    }
    win::setSandbox({});
}
static int run(const std::wstring& config, bool live) {
    auto app = std::make_unique<prefs::PrefsApp>();
    app->configDir_ = config;
    auto& cfg = app->cfg_;
    check(cfg.load(config), "load preview config");
    check(Config::userPath() == testData + L"\\user.json" && !fileExists(Config::userPath()), "isolated new profile");
    check(cfg.motion().windowTransition.closeStyle == "classic", "default classic");
    check(cfg.theme().menuBar.immersiveRows == 5 && cfg.theme().menuBar.immersiveSample == 2, "production band configuration");
    check(!cfg.theme().controlCenter.stats.useArgus,"Argus is opt-in");
    cfg.setUser("theme.controlCenter.stats.useArgus",Json(1));
    check(cfg.load(config) && !cfg.theme().controlCenter.stats.useArgus,"only a boolean can opt in");
    cfg.setUser("theme.controlCenter.stats.useArgus",Json(true));
    check(cfg.load(config) && cfg.theme().controlCenter.stats.useArgus,"Argus opt-in saved in QA config");
    cfg.setUser("theme.controlCenter.stats.useArgus",Json(false));
    cfg.setUser("theme.island.enabled",Json(false));
    check(cfg.load(config) && !cfg.theme().menuBar.showPrivacy && !cfg.theme().controlCenter.stats.useArgus,"old disabled island and Argus off");
    cfg.setUser("theme.menuBar.showPrivacy",Json(true));
    check(cfg.load(config) && cfg.theme().menuBar.showPrivacy && !cfg.theme().island.enabled,"indicator independent of island");
    cfg.setUser("theme.dock.showDots", Json(false));
    check(cfg.load(config), "prepare adjacent value");
    const auto genie = cfg.motion().dock.genie.enabled;
    prefs::Registry reg;
    prefs::registerShellPanes(reg);
    prefs::Ctx context{app.get(), &cfg, &app->win_, "dock"};
    auto getPicker = [&] {
        prefs::Row result;
        int n = 0;
        auto page = reg.pages.at("dock")(context);
        for (auto& group : page.groups) for (auto& r : group.rows) {
            if (r.id == "window.closeStyle") { result = r; ++n; }
        }
        check(n == 1 && result.enabled && result.options.size() == 5 && result.choose && result.choice, "one usable picker");
        return result;
    };
    auto pick = [&](const std::string& key) {
        auto r = getPicker();
        check(std::count_if(r.options.begin(), r.options.end(), [&](auto& op){ return op.key == key && !op.title.empty(); }) == 1, "picker item");
        r.choose(key);
        check(r.choice() == key && getPicker().choice() == key, "immediate picker refresh");
        auto next = std::make_unique<Config>();
        check(next->load(config) && next->motion().windowTransition.closeStyle == key, "reload in another instance");
        check(!next->theme().dock.showDots && next->motion().dock.genie.enabled == genie, "adjacent settings intact");
    };
    for (auto k : {"dissolve", "depth", "lift", "none", "classic"}) pick(k);
    cfg.setUser("motion.windowTransition.closeStyle", Json(std::string("future-style")));
    check(cfg.load(config) && getPicker().choice() == "classic", "unknown -> classic");
    cfg.setUser("motion.windowTransition.closeStyle", Json(true));
    check(cfg.load(config) && getPicker().choice() == "classic", "bad type -> classic");
    std::printf("PICKER OK 5 choices, two fallback cases, isolated user.json, unchanged minimize and dock\n");
    std::fflush(stdout);
    if (!live) return 0;
    check(windowMotionAllowed(), "system animation setting is on (not changed)");
    BOOL dwm = FALSE;
    check(SUCCEEDED(DwmIsCompositionEnabled(&dwm)) && dwm, "DWM enabled");
    WNDCLASSW wc{};
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.hbrBackground = (HBRUSH)(COLOR_WINDOW+1);
    wc.lpszClassName = L"TahoeShell.LocalMotionQA";
    wc.lpfnWndProc = DefWindowProcW;
    check(RegisterClassW(&wc) != 0, "fixture class");
    Device dev;
    check(dev.create(), "graphics device");
    int requests = 0;
    WindowTransition transition;
    transition.init(dev, cfg, [&]{ ++requests; });
    auto tick = [&] {
        pump();
        transition.tick();
        transition.render();
        dev.flushCommit();
        DwmFlush();
    };
    int slow = 0;
    for (int round = 0; round < 3; ++round) {
        HWND wnd = specimen(round == 0 ? 610 : round == 1 ? 950 : 350, round == 0 ? 380 : round == 1 ? 703 : 220);
        for (const char* style : {"classic", "dissolve", "depth", "lift", "none"}) {
            pick(style);
            const int played = transition.played(), frames0 = requests;
            auto start = Clock::now();
            auto reply = transition.closing(wnd);
            double ack = ms(start);
            if (std::string(style) == "none") {
                check(reply == tahoehook::kTransitionNone && !transition.active() && !transition.overlayOf(wnd) && frames0 == requests, "none is immediate");
                std::printf("round %d %s: no overlay; reply=%lld\n", round, style, (long long)reply);
                continue;
            }
            HWND over = transition.overlayOf(wnd);
            check(reply > 1 && reply <= tahoehook::kTransitionMaxMs && requests > frames0, "valid duration");
            check(transition.active() && over && IsWindowVisible(over), "overlay shown");
            check(GetForegroundWindow() != wnd && GetForegroundWindow() != over, "no focus change");
            auto motionStart = Clock::now();
            int frames = 0;
            while (transition.active() && ms(motionStart) < 1100) {
                tick();
                ++frames;
                Sleep(2);
            }
            double elapsed = ms(motionStart);
            check(frames >= 2 && !transition.active() && !transition.overlayOf(wnd) && !IsWindowVisible(over), "overlay retired");
            check(transition.played() == played+1 && !dev.lost, "single completion");
            if (ack >= tahoehook::kTransitionTimeoutMs) ++slow;
            std::printf("round %d %s: reply=%lld ack=%.2f ms loop=%.2f ms steps=%d\n", round, style, (long long)reply, ack, elapsed, frames);
        }
        DestroyWindow(wnd);
    }
    pick("depth");
    HWND tiny = specimen(88, 88);
    check(transition.closing(tiny) == tahoehook::kTransitionLeave && !transition.active(), "tiny window excluded");
    DestroyWindow(tiny);
    HWND a = specimen(480, 332);
    check(transition.closing(a) > 1, "interrupt start");
    HWND over = transition.overlayOf(a);
    DestroyWindow(a);
    tick();
    check(!transition.active() && !IsWindowVisible(over), "destroy mid-flight clears overlay");
    HWND b = specimen(520, 430);
    HWND c = specimen(540, 435);
    check(transition.closing(b) > 1 && transition.closing(c) == tahoehook::kTransitionNone, "one process exits en bloc");
    DestroyWindow(b);
    DestroyWindow(c);
    tick();
    check(!transition.active(), "quit cleanup");
    transition.destroy();
    check(!IsWindow(over) && !dev.lost, "no overlay remains");
    std::printf("DWM OK 12 effects + 3 off; tiny, destroyed, multiwindow. Replies >= %u ms: %d\n", tahoehook::kTransitionTimeoutMs, slow);
    std::fflush(stdout);
    MenuBarTestPeer::run(dev,cfg,config);
    settingsUI(dev,reg,config);
    return 0;
}
int wmain(int argc, wchar_t** argv) {
    if (argc < 2 || argc > 3) return 4;
    testData = exeDir() + L"\\qa-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    check(CreateDirectoryW(testData.c_str(), nullptr) != FALSE, "create isolated folder");
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)), "COM");
    int result = run(argv[1], argc == 3 && std::wstring(argv[2]) == L"--dwm");
    CoUninitialize();
    std::printf("PASS %d checks\n", countChecks);
    return result;
}
