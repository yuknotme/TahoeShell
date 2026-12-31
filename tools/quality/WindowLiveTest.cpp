// Сборка через tools/quality/BuildLive.ps1. Отдельный процесс, без App, перехватчиков и работы с чужими окнами.
#include "settings/PrefsApp.h"
#include "settings/WinSettings.h"
#include "design/Design.h"
#include "core/Lang.h"
#include "ui/WindowTransition.h"
#include "ui/MenuBar.h"
#include "ui/Island.h"
#include "ui/Spotlight.h"
#include "ui/ViewOptionsWindow.h"
#include "platform/ExplorerSelection.h"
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
static void privacyPixels(ID2D1Bitmap1* read, ID2D1Bitmap1* target, bool mic, bool camera, bool vertical) {
    check(SUCCEEDED(read->CopyFromBitmap(nullptr,target,nullptr)),"status copy");
    D2D1_MAPPED_RECT mapped{};
    check(SUCCEEDED(read->Map(D2D1_MAP_OPTIONS_READ,&mapped)),"status readback");
    const auto sz=read->GetPixelSize();
    struct Range { int lo=100000,hi=-1,n=0; void add(int p){lo=std::min(p,lo);hi=std::max(p,hi);++n;} } orange,green;
    for(UINT y=0;y<sz.height;++y) for(UINT x=0;x<sz.width;++x) {
        const auto* p=mapped.bits+y*mapped.pitch+x*4;
        const int b=p[0],g=p[1],r=p[2],axis=(int)(vertical?y:x);
        if(r>213 && g>116 && g<198 && b<57) orange.add(axis);
        if(g>174 && r<100 && b<139) green.add(axis);
    }
    read->Unmap();
    check(mic ? orange.n>=5 : orange.n==0,"mic pixels");
    check(camera ? green.n>=5 : green.n==0,"camera pixels");
    if(mic && camera) check(vertical ? green.hi+1<orange.lo : orange.hi+1<green.lo,"distinct indicators with visible gap");
}
struct IslandTestPeer {
    static void notifications(Device& dev,Config& cfg) {
        auto& t=cfg.islandForTest();
        const auto old=t;
        Island island;
        island.env_.cfg=&cfg;
        island.env_.dev=&dev;
        island.testMode_=true;
        t.enabled=t.notifications=true;
        t.focusUntil=0;t.notifyBlocked.clear();t.notifyPreview=true;
        auto notice=[](uint32_t id){
            Notice n;n.id=id;n.app=L"Chat";n.aumid=L"Test.Only";n.title=L"Test";n.time=id;
            n.body=L"body";n.canReply=true;n.inputId=L"msg";n.replyAction=std::to_wstring(id);
            return n;
        };
        NoticeInbox inbox;
        inbox.publish({notice(1)},true);
        auto sync=[&] {auto batch=inbox.take();check(batch.has_value(),"delivered batch");island.updateNotices(std::move(*batch));};
        sync();
        check(island.history_.size()==1 && island.banners_.empty(),"history without replay");
        inbox.publish({notice(2),notice(1)},false);
        sync();
        check(island.banners_.size()==1 && island.banners_.front().notice.id==2,"new banner");
        island.setNoticeStage(2);
        island.reply_.reset(L"draft");
        inbox.publish({notice(3),notice(2),notice(1)},false);sync();
        check(island.banners_.size()==2 && island.reply_.text()==L"draft" && island.banners_.front().notice.id==2,"same-app message cannot retarget reply");
        island.replyPending_=24;
        island.replyResult(23,true);
        check(island.replyPending_==24 && island.replying(),"late callback ignored");
        island.replyResult(24,false);
        check(!island.replyPending_ && island.replying() && island.testReplyText()==L"draft","failed reply preserves draft");
        island.replyPending_=25;
        island.replyResult(25,true);
        check(!island.replying() && island.testReplyText().empty() && island.banners_.front().notice.id==3,"send removes only the correct banner");
        island.setNoticeStage(2);
        island.reply_.reset(L"unsent");
        inbox.publish({notice(2),notice(1)},false);sync();
        check(island.replyInvalid_ && island.replying() && island.reply_.text()==L"unsent","recalled message cannot receive reply");
        island.sendReply();
        check(island.replying(),"no redirect after recall");
        island.replyKey(VK_ESCAPE);
        check(island.banners_.empty() && !island.replying() && island.testReplyText().empty(),"escape cannot reopen a recalled reply");
        t.focusUntil=-1;
        island.configChanged();
        inbox.publish({notice(4),notice(2),notice(1)},false);sync();
        check(island.banners_.empty() && island.history_.size()==3,"focus preserves history");
        t.focusUntil=0;
        island.configChanged();
        check(island.banners_.empty(),"no replay at end of focus");
        inbox.publish({notice(5),notice(4)},false);sync();
        check(island.history_.size()==2 && island.banners_.size()==1,"resumed notifications");
        island.setNoticeStage(2);
        island.reply_.reset(L"offline draft");
        island.replyPending_=101;
        island.clearNotifications(true);
        check(island.busyForUpdate() && island.testReplyText()==L"offline draft" && island.replyInvalid_ &&
              island.history_.empty() && island.banners_.size()==1 && !island.banners_.front().notice.id &&
              island.banners_.front().notice.body.empty() && !island.replyPending_,"lock retains only the draft");
        island.replyResult(101,true);
        check(island.testReplyText()==L"offline draft","completion before lock cannot target resumed session");
        inbox.publish({notice(6)},true);sync();
        check(island.testReplyText()==L"offline draft" && island.replyInvalid_,"baseline after resume doesn't retarget draft");
        island.replyKey(VK_ESCAPE);
        check(!island.busyForUpdate() && island.banners_.empty(),"no blocker after dismiss");
        {
            const auto view=island.view_;const auto page=island.page_;
            island.view_=Island::View::Expanded;island.page_=Island::Page::Notices;
            island.reducedCache_=0;
            island.history_.clear();
            island.history_.push_back(Island::NoticeRow{notice(22)});
            island.noticeLayout();
            const auto& card=island.history_.front();
            const RectF box{0,0,480,280};
            check(!card.slot.resting() && card.appear.value()==0 && card.slot.value()<0 &&
                std::abs(island.rowRect(box,0).y-island.rowAt(box,-.27f).y)<.005,"notification first card position");
            island.reducedCache_=1;
            island.noticeLayout();
            check(!island.moveNotices() && card.slot.resting() && card.appear.value()==1 &&
                island.rowRect(box,0).y==island.rowAt(box,0).y,"reduced motion snaps active notice");
            island.view_=view;island.page_=page;
            island.settingsChanged();
        }
        t.notifyPreview=false;
        island.configChanged();
        check(island.noticeFullBody(notice(5))!=L"body","hidden content in expanded notice");
        t.notifications=false;
        island.configChanged();
        check(island.banners_.empty() && island.history_.empty() && island.missed_.empty() && island.photoCache_.empty(),"disabled notifications clear display");
        t=old;
        std::printf("NOTICES OK baseline, replacement, drafts, recall, focus, privacy and cleanup\n");
    }
    static void privacy(Device& dev,Config& cfg) {
        auto& t=cfg.islandForTest();
        const auto old=t;
        Island island;
        island.env_.cfg=&cfg;island.env_.dev=&dev;island.testMode_=true;
        auto d=dev.d2d.Get();
        check(SUCCEEDED(d->CreateSolidColorBrush(D2D1::ColorF(1.f,1.f,1.f),&island.brush_)),"island brush");
        auto pixel=D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED);
        for(float k:{1.f,1.25f,1.5f,1.75f,2.f,2.5f}) {
            MonitorInfo m{};m.scale=k;island.prepareFor(m);
            const auto wh=D2D1::SizeU((UINT)(80*k),(UINT)(28*k));
            ComPtr<ID2D1Bitmap1> target,read;
            check(SUCCEEDED(d->CreateBitmap(wh,nullptr,0,D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,pixel),&target)),"island target");
            check(SUCCEEDED(d->CreateBitmap(wh,nullptr,0,D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_CPU_READ|D2D1_BITMAP_OPTIONS_CANNOT_DRAW,pixel),&read)),"island read");
            for(auto size:{"small","normal","large"}) for(bool enabled:{true,false}) for(int state:{0,1,3,2,3,1,0}) {
                t.size=size;t.privacy=enabled;
                bool mic=(state&1)!=0,camera=(state&2)!=0;
                island.privacy_.mic=mic;island.privacy_.camera=camera;
                d->SetTarget(target.Get()); d->SetTransform(D2D1::Matrix3x2F::Identity());
                d->BeginDraw();d->Clear(D2D1::ColorF(0.08f,0.09f,0.1f,1.f));
                island.drawPrivacy(d,60*k,14*k,1.f);
                check(SUCCEEDED(d->EndDraw()),"island privacy render");
                d->SetTarget(nullptr);
                privacyPixels(read.Get(),target.Get(),enabled&&mic,enabled&&camera,false);
                const auto geom=island.heroGeom(Island::View::Compact,0,RectF{0,0,172*k,30*k});
                const float space=enabled&&state ? island.px(state==3 ? 23.f : 14.f) : 0;
                check(std::abs(geom.waveRight-(172*k-island.px(t.waveCompactX)-space))<0.1f,"wave avoids both indicators");
            }
        }
        t=old;
        std::printf("ISLAND PRIVACY OK 252 D2D renders, 6 DPI, 3 sizes, toggles and simultaneous activity\n");
    }
};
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
            bar.capY_=14*k;bar.height_=28*k;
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
                    privacyPixels(read.Get(),target.Get(),enabled&&mic,enabled&&camera,true);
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
#include "TransferFixture.h"
#include "IslandFixture.h"
#include "ShelfFixture.h"
#include "PointerFixture.h"
#include "CommandFixture.h"
#include "MissionFixture.h"
#include "DesktopFixture.h"
#include "FinderFixture.h"
#include "CaptureFixture.h"
#include "CapturePressure.h"
namespace tahoe::prefs { Page runtimePage(const Ctx&,const RuntimeMetrics&); }
#include "ShellFlowFixture.h"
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
            if (id=="general/runtime") {
                using M=RuntimeMetrics;
                M m;
                m.data={282,142394,212846,653,115,75,278009,15423,17,4300,4,1,98304,2};
                auto page=prefs::runtimePage(c,m);
                page.id=id;
                return page;
            }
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
        for (const auto& target : {std::pair{"dock","window.closeStyle"},std::pair{"dock","dock.finder"},std::pair{"island","island.steam"},std::pair{"menubar","stats.argus"},std::pair{"general/runtime","runtime.refresh"},std::pair{"dock/board","board.widgets"}}) {
            w.navigate(target.first,false);
            w.testReveal(target.second);
            for (int i=0;i<90;++i) w.tick(1.0/60);
            RectF row{},ctrl{};
            check(w.testFind(target.second,row) && w.testFindControl(target.second,ctrl),"row and control rendered");
            check(ctrl.w>0 && ctrl.h>0 && ctrl.x>=row.x-1 && ctrl.x+ctrl.w<=row.x+row.w+1 &&
                  ctrl.cy()>=row.y-1 && ctrl.cy()<=row.y+row.h+1 && ctrl.y>=0 && ctrl.y+ctrl.h<=w.testHeight()+1,"selector inside row");
            const auto path=testData+L"\\"+(std::string(target.second)=="dock.finder"?std::wstring(L"finder-settings"):std::string(target.first)=="general/runtime"?std::wstring(L"runtime"):std::string(target.first)=="dock/board"?std::wstring(L"board"):widen(target.first))+L"-"+std::to_wstring(dpi[variant])+L".png";
            bool done=false;
            w.requestSnapshot(path,[&]{done=true;});
            for (int i=0;!done && i<100;++i) {
                w.tick(1.0/120);
                w.render();
                dev.flushCommit();
                if (!done) Sleep(5);
            }
            check(done && fileExists(path) && !dev.lost,"isolated settings render saved");
            if (std::string(target.first)=="general/runtime") {
                RectF value;
                check(w.testFind("runtime.priv",value) && value.h>18,"runtime metrics visible");
            }
            if (std::string(target.second)=="window.closeStyle") {
                RectF card;
                check(w.testFind("window.closePreview",card) && card.h>80 && card.y>=row.bottom()-1 &&
                      card.bottom()<=w.testHeight()+1,"preview laid out below the picker");
                cfg.setUser("motion.windowTransition.closeStyle",Json(std::string("tube")));
                check(cfg.load(config),"prepare CRT preview");
                w.testClick(card.x+220,card.y+80);
                check(w.sampleAge("close")>=0,"interactive play button");
                for(int i=0;i<39;++i) w.tick(1./120.);
                bool shot=false;
                auto file=testData+L"\\tube-"+std::to_wstring(dpi[variant])+L".png";
                w.requestSnapshot(file,[&]{shot=true;});
                for(int i=0;!shot && i<100;++i) {
                    w.render();dev.flushCommit();
                    if (!shot) Sleep(4);
                }
                check(shot && fileExists(file) && !dev.lost,"CRT stripe captured");
                for (int i=0;i<120;++i) w.tick(1./120.);
                check(w.sampleAge("close")<0,"preview stops requesting frames");
            }
            std::printf("prefs %s x%.2f row=%.0f,%.0f %.0fx%.0f control %.0fx%.0f\n",target.first,w.scale(),row.x,row.y,row.w,row.h,ctrl.w,ctrl.h);
            std::fflush(stdout);
        }
        cfg.setUser("motion.windowTransition.openStyle",Json(std::string("rise")));
        cfg.setUser("motion.windowTransition.resizeStyle",Json(std::string("smooth")));
        check(cfg.load(config),"motion page choices");
        w.navigate("dock/motion",false);
        for (std::string name:{"open","resize","menu","theme","notices"}) {
            const auto rowId="window."+name+"Preview";
            w.testReveal(rowId);
            for(int i=0;i<90;++i) w.tick(1./60);
            RectF box;
            check(w.testFind(rowId,box) && box.h>=90 && box.y>=0 && box.bottom()<=w.testHeight()+1,"effect preview visible");
            w.testClick(box.x+214,box.y+80);
            check(w.sampleAge(name)>=0,"effect sample button");
            for(int i=0;i<(name=="theme"?41:26);++i) w.tick(1./120);
            bool shot=false;
            auto file=testData+L"\\motion-"+widen(name)+L"-"+std::to_wstring(dpi[variant])+L".png";
            w.requestSnapshot(file,[&]{shot=true;});
            for(int i=0;!shot && i<80;++i) {w.render();dev.flushCommit();if(!shot) Sleep(3);}
            check(shot && fileExists(file) && !dev.lost,"motion page snapshot");
            for(int i=0;i<150;++i) w.tick(1./120);
            check(w.sampleAge(name)<0,"sample idle");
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
            const auto& spec=cfg.motion().windowTransition;
            const auto duration=CloseMotion::make(closeStyle(spec.closeStyle),spec.closeDuration,spec.scale,700,480,1).duration;
            w.tick(duration-.073);
            check(!closed,"active until final millisecond");
            w.tick(.002);
            dev.flushCommit();
        }
        check(closed==1 && !IsWindowVisible(self),"settings close exactly once");
        w.destroy();
    }
    win::setSandbox({});
}
static void fallback(Device& dev,WindowTransition& tr,const std::function<void(const std::string&)>& pick,
                     const std::function<void()>& tick) {
    unsigned frames=0;
    tr.setStillFrame([&](HWND,const RECT&,const RECT& vis){
        D3D11_TEXTURE2D_DESC desc{};
        desc.Width=vis.right-vis.left;desc.Height=vis.bottom-vis.top;
        desc.Format=DXGI_FORMAT_B8G8R8A8_UNORM;desc.SampleDesc.Count=1;desc.MipLevels=1;desc.ArraySize=1;
        desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        std::vector<uint32_t> data((size_t)desc.Width*desc.Height,0xff1067d0);
        D3D11_SUBRESOURCE_DATA initial{data.data(),desc.Width*4u,0};
        ComPtr<ID3D11Texture2D> tex;
        check(SUCCEEDED(dev.d3d->CreateTexture2D(&desc,&initial,&tex)),"test pattern");
        ++frames;
        return tex;
    });
    for (auto style:{"tube","lift","dissolve","depth","classic","none"}) for (bool hidden:{true,false}) {
        pick(style);
        const bool off=std::string(style)=="none";
        HWND wnd=specimen(810,512);
        RECT r{},v{};
        check(GetWindowRect(wnd,&r) && SUCCEEDED(DwmGetWindowAttribute(wnd,DWMWA_EXTENDED_FRAME_BOUNDS,&v,sizeof(v))),"fixture geometry");
        tr.remember(wnd,r,v);
        check(!tr.hidden(wnd),"never animate a visible window as missing");
        const auto before=frames;
        auto begin=Clock::now();
        if (hidden) {
            check(SetWindowPos(wnd,nullptr,0,0,0,0,SWP_HIDEWINDOW|SWP_NOACTIVATE|SWP_NOZORDER|SWP_NOSIZE|SWP_NOMOVE|SWP_NOSENDCHANGING),"hide without notice");
            check(tr.hidden(wnd)==!off,"already hidden uses stored frame");
        } else check(tr.closing(wnd)==tahoehook::kTransitionNone,"ready texture permits immediate return");
        const auto ack=ms(begin);
        check(tr.usesStill(wnd)==!off && !tr.hidden(wnd),"one frozen effect per window");
        auto overlay=tr.overlayOf(wnd);
        DestroyWindow(wnd);
        check(!tr.hidden(wnd),"no duplicate destroy");
        tick();
        if(!off) check(tr.active() && overlay && IsWindowVisible(overlay),"effect survives source destruction");
        int n=0;
        while(tr.active() && ms(begin)<700) {tick();++n;Sleep(2);}
        check(!tr.active() && !dev.lost && !IsWindowVisible(overlay),"frozen cleanup");
        check(frames==before+(off?0:1) && (off || n>=2),"only one texture requested");
        std::printf("STILL %s hidden=%d ack=%.2fms frames=%d\n",style,hidden,ack,n);
    }
    pick("tube");
    HWND again=specimen(600,360);
    RECT r{},v{};
    GetWindowRect(again,&r);
    DwmGetWindowAttribute(again,DWMWA_EXTENDED_FRAME_BOUNDS,&v,sizeof(v));
    tr.remember(again,r,v);
    ShowWindow(again,SW_HIDE);
    check(tr.hidden(again) && tr.usesStill(again),"hidden window starts recovery");
    ShowWindow(again,SW_SHOWNOACTIVATE);
    tick();
    check(!tr.active() && IsWindowVisible(again),"tray reopen cancels frozen overlay");
    tr.remember(again,r,v);
    tr.remember(nullptr,{},{});
    Sleep(330);
    ShowWindow(again,SW_HIDE);
    check(!tr.hidden(again),"old foreground frame expires");
    DestroyWindow(again);
    tr.setStillFrame({});
    tr.clearHistory();
}
#include "CloseFixture.h"
#include "GeometryFixture.h"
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
    {
        auto option=[&](std::string key){
            auto page=reg.pages.at("dock")(context);
            for(auto& group:page.groups) for(auto& row:group.rows) if(row.id==key) return row;
            check(false,"finder preference missing");return prefs::Row{};
        };
        auto finderPage=reg.pages.at("dock")(context);
        for(auto& group:finderPage.groups) for(auto& row:group.rows) if(row.id=="dock.finder")
            check(group.rows.size()==2 && group.rows[1].id=="dock.finderOpen","Finder group has only its two controls");
        check(!cfg.theme().finderEnabled && option("dock.finderOpen").action && !option("dock.finder").get(),
              "finder opt-in and separate launch action");
        cfg.setUser("theme.finder.enabled",Json(1));
        check(cfg.load(config) && !cfg.theme().finderEnabled,"mis-typed switch stays off");
        for(bool enabled:{true,false}) {
            option("dock.finder").set(enabled);
            check(cfg.load(config) && cfg.theme().finderEnabled==enabled && option("dock.finder").get()==enabled &&
                  !cfg.theme().island.enabled && !cfg.theme().dock.showDots,"finder toggles without collateral settings");
        }
    }
    {
        auto control=[&](std::string key){
            auto page=reg.pages.at("spotlight")(context);
            for(auto& group:page.groups) for(auto& row:group.rows) if(row.id=="spotlight."+key) return row;
            check(false,"Spotlight control not found");
            return prefs::Row{};
        };
        for(auto id:{"commands","activityHistory","resultTools","smartFiles"}) {
            auto row=control(id);
            check(row.enabled && row.get && row.get() && row.set,"Spotlight switch defaults");
            for(auto on:{false,true}) {
                control(id).set(on);
                check(cfg.load(config) && control(id).get()==on && !cfg.theme().island.enabled &&
                      !cfg.theme().dock.showDots,"Spotlight preferences saved without changing other options");
            }
        }
    }
    {
        auto islandControl=[&](const char* id){
            auto page=reg.pages.at("island")(context);
            for(auto& group:page.groups) for(auto& row:group.rows) if(row.id==id) return row;
            check(false,"island control not found");
            return prefs::Row{};
        };
        check(!cfg.theme().island.steamDownloads && !cfg.theme().island.usbEvents &&
              !cfg.theme().island.bluetoothEvents && !cfg.theme().island.gamepadEvents,"extra observers opt in");
        for(auto key:{"steamDownloads","gamepadEvents","usbEvents","bluetoothEvents"})
            cfg.setUser(std::string("theme.island.")+key,Json(1));
        cfg.setUser("theme.island.priority",Json(std::string("other")));
        check(cfg.load(config) && !cfg.theme().island.steamDownloads && !cfg.theme().island.gamepadEvents &&
              !cfg.theme().island.usbEvents && !cfg.theme().island.bluetoothEvents &&
              cfg.theme().island.priority=="auto","unknown priority and numeric opt-ins rejected");
        for(auto id:{"island.third","island.speed","island.recent","island.steam","island.audioEvents","island.networkEvents",
                     "island.usbEvents","island.bluetoothEvents","island.gamepadEvents"}) {
            auto r=islandControl(id);
            check(r.enabled && r.get && r.set,"live island toggle");
            const bool initial=r.get();
            r.set(!initial);
            check(r.get()!=initial && cfg.load(config) && islandControl(id).get()!=initial,"toggle survives reload");
            r.set(initial);
            check(cfg.load(config) && islandControl(id).get()==initial,"restore toggle");
        }
        for(auto key:{"media","timer","download","auto"}) {
            auto priority=islandControl("island.priority");
            check(priority.choose && priority.choice && priority.options.size()==4,"priority control");
            priority.choose(key);
            check(cfg.load(config) && islandControl("island.priority").choice()==key,"priority stored");
        }
        std::printf("ISLAND SETTINGS OK nine toggles, four priorities, robust fallback\n");
    }
    {
        auto control=[&](std::string key) {
            auto page=reg.pages.at("dock")(context);
            for(auto& group:page.groups) for(auto& row:group.rows) if(row.id=="mc."+key) return row;
            check(false,"MC control missing");return prefs::Row{};
        };
        for(auto id:{"enabled","previews","minimized","allScreens","group","close"}) {
            auto row=control(id);
            bool initial=std::string(id)!="group";
            check(row.enabled && row.get && row.get()==initial && row.set,"MC enabled switch and defaults");
            for(auto on:{!initial,initial}) {
                control(id).set(on);
                check(cfg.load(config) && control(id).get()==on && !cfg.theme().dock.showDots &&
                      !cfg.theme().island.enabled,"MC setting survives reload independently");
            }
        }
        check(cfg.theme().mission==Theme::Mission{},"MC preferences round-trip");
    }
    {
        auto item=[&](std::string key) {
            auto page=reg.pages.at("dock/board")(context);
            for(auto& group:page.groups) for(auto& row:group.rows) if(row.id=="board."+key) return row;
            check(false,"board control missing");return prefs::Row{};
        };
        auto initial=cfg.theme().board;
        check(!initial.anyWidgets() && !initial.stacks && !initial.useWeather() &&
              !item("forecast").enabled && !item("group").enabled && !item("wall").enabled,"board defaults and gated choices");
        for(auto name:{"widgets","stacks","clock","calendar","battery","weather","media","system","locked"}) {
            auto row=item(name);
            check(row.enabled && row.get && row.set,"board switches usable");
            const bool prior=row.get();
            for(bool on:{!prior,prior}) {
                item(name).set(on);
                check(cfg.load(config) && item(name).get()==on && !cfg.theme().dock.showDots && !cfg.theme().island.enabled,"board toggle persistent and isolated");
            }
        }
        item("stacks").set(true);
        check(cfg.load(config) && item("group").enabled && item("wall").enabled,"board stacks unlock wall and groups");
        for(auto [id,v]:{std::pair{"group","date"},{"wall","sky"},{"look","color"},{"anchor","right"},{"size","large"}}) {
            auto r=item(id);check(r.choose && r.choice,"board picker callbacks");
            r.choose(v);check(cfg.load(config) && item(id).choice()==v,"board persisted picker");
        }
        cfg.setUser("theme.board.city",Json("Paris"));
        check(cfg.load(config) && item("forecast").enabled && !cfg.theme().board.useWeather(),"board city alone makes no requests");
        item("forecast").set(true);item("widgets").set(true);item("weather").set(true);
        check(cfg.load(config) && cfg.theme().board.useWeather(),"board explicit opt-in");
        cfg.setUser("theme.board",Json::object());
        check(cfg.load(config) && cfg.theme().board==initial,"board defaults recovered");
    }
    auto getPicker = [&] {
        prefs::Row result;
        int n = 0;
        auto page = reg.pages.at("dock")(context);
        for (auto& group : page.groups) for (auto& r : group.rows) {
            if (r.id == "window.closeStyle") { result = r; ++n; }
        }
        check(n == 1 && result.enabled && result.options.size() == 6 && result.choose && result.choice, "one usable picker");
        return result;
    };
    auto pick = [&](const std::string& key) {
        auto r = getPicker();
        check(std::count_if(r.options.begin(), r.options.end(), [&](auto& op){ return op.key == key && !op.title.empty(); }) == 1, "picker item");
        r.choose(key);
        check(r.choice() == key && getPicker().choice() == key, "immediate picker refresh");
        check(app->win_.sampleAge("close")==0,"animation choice starts sample");
        auto next = std::make_unique<Config>();
        check(next->load(config) && next->motion().windowTransition.closeStyle == key, "reload in another instance");
        check(!next->theme().dock.showDots && next->motion().dock.genie.enabled == genie, "adjacent settings intact");
        check(!next->userFileChanged(),"unchanged profile stamp");
        next->setUser("motion.sampleQA",Json(key+"-external"));
        check(cfg.userFileChanged() && cfg.load(config) && !cfg.userFileChanged(),"external atomic settings change observed");
    };
    for (auto k : {"dissolve", "depth", "lift", "tube", "none", "classic"}) pick(k);
    cfg.setUser("motion.windowTransition.closeStyle", Json(std::string("future-style")));
    check(cfg.load(config) && getPicker().choice() == "classic", "unknown -> classic");
    cfg.setUser("motion.windowTransition.closeStyle", Json(true));
    check(cfg.load(config) && getPicker().choice() == "classic", "bad type -> classic");
    std::printf("PICKER OK 6 choices, two fallback cases, isolated user.json, unchanged minimize and dock\n");
    std::fflush(stdout);
    auto more=[&](std::string id) {
        prefs::Row result;
        auto page=reg.pages.at("dock/motion")(context);
        for(auto& group:page.groups) for(auto& row:group.rows) if(row.id==id) result=row;
        check(result.id==id && result.enabled,"registered motion row");
        return result;
    };
    for(auto test:{std::pair{"window.openStyle","open"},std::pair{"window.resizeStyle","resize"},std::pair{"window.menuStyle","menu"}}) {
        const auto row=more(test.first);
        check(row.options.size()==(std::string_view(test.second)=="open"?4:3) && row.choose && row.choice,"style choices");
        const auto initial=row.choice();
        for(const auto& option:row.options) {
            row.choose(option.key);
            check(cfg.load(config) && more(test.first).choice()==option.key && app->win_.sampleAge(test.second)==0,"effect persisted and preview started");
        }
        row.choose(initial);
    }
    for(auto name:{"theme","notices"}) {
        auto row=more(std::string("motion.")+name);
        check(row.get && row.set && row.get(),"theme and notice switches");
        for(bool on:{false,true}) {
            row.set(on);
            check(cfg.load(config) && more(row.id).get()==on && app->win_.sampleAge(name)==0,"switch persists and starts sample");
        }
    }
    check(cfg.motion().windowTransition.openStyle=="classic" && cfg.motion().windowTransition.resizeStyle=="system" &&
        cfg.motion().menu.style=="reveal" && cfg.motion().effects.theme && cfg.motion().effects.notices,"motion defaults");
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
    if(GetEnvironmentVariableW(L"TAHOE_TEST_STANDBY_ONLY",nullptr,0)) {SurfaceTestPeer::standby(dev,cfg);return 0;}
    if(GetEnvironmentVariableW(L"TAHOE_TEST_CAPTURE_PRESSURE",nullptr,0)) {capturepressure::run(dev);return 0;}
    if(GetEnvironmentVariableW(L"TAHOE_TEST_FINDER_ONLY",nullptr,0)) {finder::FinderTestPeer::run(dev,cfg,config);return 0;}
    if(GetEnvironmentVariableW(L"TAHOE_TEST_DESKTOP_ONLY",nullptr,0)) {DesktopTestPeer::run(dev,cfg);return 0;}
    if(GetEnvironmentVariableW(L"TAHOE_TEST_MISSION_ONLY",nullptr,0)) {MissionTestPeer::run(dev,cfg);return 0;}
    if(GetEnvironmentVariableW(L"TAHOE_TEST_COMMAND_ONLY",nullptr,0)) {CommandTestPeer::run(dev,cfg);return 0;}
    if(GetEnvironmentVariableW(L"TAHOE_TEST_SHELF_ONLY",nullptr,0)) {ShelfTestPeer::run(dev,cfg);return 0;}
    if(GetEnvironmentVariableW(L"TAHOE_TEST_POINTER_ONLY",nullptr,0)) {PointerTestPeer::run(dev,cfg);return 0;}
    if(GetEnvironmentVariableW(L"TAHOE_TEST_ISLAND_ONLY",nullptr,0)) {
        IslandActivityPeer::run(dev,cfg);
        return 0;
    }
    if(GetEnvironmentVariableW(L"TAHOE_TEST_TRANSFER_ONLY",nullptr,0)) {
        transferfixture::run();return 0;
    }
    if (GetEnvironmentVariableW(L"TAHOE_TEST_CAPTURE_ONLY",nullptr,0)) {
        CaptureTestPeer::run(dev,cfg,config);
        return 0;
    }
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
    closelab::run(transition,pick,tick,true);
    GeometryTestPeer::run(transition,cfg,config,tick);
    fallback(dev,transition,pick,tick);
    int slow = 0;
    for (int round = 0; round < 3; ++round) {
        HWND wnd = specimen(round == 0 ? 610 : round == 1 ? 950 : 350, round == 0 ? 380 : round == 1 ? 703 : 220);
        for (const char* style : {"classic", "dissolve", "depth", "lift", "tube", "none"}) {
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
    std::printf("DWM OK 15 effects + 3 off; tiny, destroyed, multiwindow. Replies >= %u ms: %d\n", tahoehook::kTransitionTimeoutMs, slow);
    std::fflush(stdout);
    ShelfTestPeer::run(dev,cfg);
    PointerTestPeer::run(dev,cfg);
    CommandTestPeer::run(dev,cfg);
    MissionTestPeer::run(dev,cfg);
    DesktopTestPeer::run(dev,cfg);
    finder::FinderTestPeer::run(dev,cfg,config);
    MenuBarTestPeer::run(dev,cfg,config);
    transferfixture::run();
    IslandActivityPeer::run(dev,cfg);
    IslandTestPeer::privacy(dev,cfg);
    IslandTestPeer::notifications(dev,cfg);
    settingsUI(dev,reg,config);
    SurfaceTestPeer::menu(dev,cfg,config);
    runShellFlows(dev,cfg);
    SurfaceTestPeer::standby(dev,cfg);
    CaptureTestPeer::run(dev,cfg,config);
    return 0;
}
int wmain(int argc, wchar_t** argv) {
    const bool explorer=argc==4 && std::wstring(argv[2])==L"--explorer";
    if (argc<2 || (argc>3 && !explorer)) return 4;
    testData = exeDir() + L"\\qa-" + std::to_wstring(GetCurrentProcessId()) + L"-" + std::to_wstring(GetTickCount64());
    check(CreateDirectoryW(testData.c_str(), nullptr) != FALSE, "create isolated folder");
    SetProcessDpiAwarenessContext(DPI_AWARENESS_CONTEXT_PER_MONITOR_AWARE_V2);
    check(SUCCEEDED(CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED)), "COM");
    if (explorer) {
        const std::wstring path=argv[3];
        check(path.starts_with(exeDir()+L"\\Explorer-test-") && path.ends_with(L"\\Образец, 1.txt") &&
              path.find(L"..")==std::wstring::npos && fileExists(path),"private test path only");
        Device dev;
        Config cfg;
        check(dev.create() && cfg.load(argv[1]),"Explorer test device");
        design().init(&dev,&cfg);
        SpotlightTestPeer::explorer(dev,cfg,path);
        std::printf("PASS native Spotlight context action\n");
        return 0;
    }
    int result = run(argv[1], argc == 3 && std::wstring(argv[2]) == L"--dwm");
    if(!result) finder::FinderTestPeer::host(argv[1]);
    CoUninitialize();
    std::printf("PASS %d checks\n", countChecks);
    return result;
}
