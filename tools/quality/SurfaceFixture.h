#pragma once
#include "ui/ControlCenter.h"
#include "ui/Dock.h"
#include "ui/MenuPanel.h"
#include "core/RuntimeMetrics.h"
namespace tahoe {
struct SurfaceTestPeer {
    struct Popup final: GlassPopup {
        void drawGlass(ID3D11RenderTargetView*,UINT,UINT,const BackdropView&,float) override {}
        void drawContent(ID2D1DeviceContext* d,float) override {d->Clear(D2D1::ColorF(.2f,.3f,.4f,1));}
        std::vector<RECT> hitRects() override {return {{0,0,64,64}};}
    };
    static void panel(Device& dev,Config& cfg) {
        Popup p;
        p.activateOnShow=false;
        p.dismissOnOutsideClick=false;
        p.init({&dev,&cfg});
        MonitorInfo m;
        const LONG edge=GetSystemMetrics(SM_XVIRTUALSCREEN)-3000;
        m.rect=m.work={edge,0,edge+1920,1080};
        auto show=[&] {
            p.show(m.rect,m,nullptr);
            for (int i=0;i<100;++i) p.tick(.016);
            const auto until=GetTickCount64()+500;
            do {p.render();pump();Sleep(2);} while(p.showPending_ && GetTickCount64()<until);
            check(p.surface_.width()>=1920 && p.surface_.height()>=1080 && IsWindowVisible(p.visual_) &&
                  p.isOpen() && !p.showPending_ && p.surface_.d2dTarget(),"popup ready");
        };
        show();
        auto& s=p.surface_;
        auto render=[&]{
            const auto end=GetTickCount64()+600;
            do {p.render();dev.flushCommit();pump();Sleep(2);} while ((s.compFresh_ || s.undelivered_) && GetTickCount64()<end);
            check(!s.compFresh_ && !s.undelivered_,"compositor accepted new frame");
        };
        check(!s.beginThemeFade(0) && !s.beginThemeFade(-.17) && !s.fadeLayer_,"zero fade");
        for (int i=0;i<28;++i) {
            auto prior=s.comp_;
            p.themeChanged(.175);
            check(s.fadeLayer_ && s.compFresh_ && s.comp_.Get()!=prior.Get() && s.fadeOpacity_ && s.fadeAge_==0,"one prior surface");
            render();
            check(p.tick(.047) && s.fadeLayer_ && s.fadeAge_>0,"fade mid-frame");
            dev.flushCommit();
            if (i%4==3) {
                p.tick(.129);
                check(!s.fadeLayer_ && !s.fadeOpacity_ && s.fadeAge_==0,"release previous");
            }
        }
        p.themeChanged(.175);
        render();
        check(s.fadeLayer_ && s.resize(128,128) && !s.fadeLayer_ && !s.fadeOpacity_,"resize drops old theme");
        p.hide(false);
        check(!s.beginThemeFade(.175),"no theme resource for hidden HWND");
        show();
        p.themeChanged(.175);
        render();
        p.hide(false);
        p.tick(.016);
        check(!s.fadeLayer_ && !s.fadeOpacity_,"hide during fade");
        show();
        std::puts("THEME OK 28 theme switches on real surface, resize and hide");
        const auto w=p.surface_.width(),h=p.surface_.height();
        p.hide(false);
        check(p.surface_.width()==w && !IsWindowVisible(p.visual_),"short cache");
        show();
        SendMessageW(p.hit_,WM_TIMER,p.trimTimer,0);
        check(p.surface_.width()==w && p.isOpen(),"stale timer cannot shrink visible panel");
        p.hide(true);
        for(int i=0;i<250;++i) p.tick(.016);
        check(!p.visible() && !IsWindowVisible(p.visual_),"animated dismissal");
        const auto until=GetTickCount64()+2500;
        while(GetTickCount64()<until && p.surface_.width()>1) {pump();Sleep(8);}
        check(p.surface_.width()==1 && p.surface_.height()==1 && !p.bgMip_ && !p.bgFlat_ && !p.bgOut_,"delayed release");
        for(int i=0;i<8;++i) {
            show();
            p.hide(false);
            SendMessageW(p.hit_,WM_TIMER,p.trimTimer,0);
            check(p.surface_.width()==1 && p.surface_.d2dTarget(),"repeated shrink");
        }
        p.destroy();
        check(!p.visual_ && !p.hit_ && !dev.lost,"popup released");
        std::printf("SURFACE: %ux%u -> 1x1, animated dismissal, fast reopen, 8 full release cycles OK\n",w,h);
    }
    static void menu(Device& dev,Config& cfg,const std::wstring& config) {
        design().init(&dev,&cfg);
        GlassRenderer renderer;
        check(renderer.init(dev,L""),"menu renderer");
        MenuPanel m;m.init({&dev,&cfg,&renderer});
        MonitorInfo mon;
        LONG edge=GetSystemMetrics(SM_XVIRTUALSCREEN)-5800;
        mon.work=mon.rect={edge,-1200,edge+2400,300};
        for (auto key:{"reveal","none","fade"}) {
            cfg.setUser("motion.menu.style",Json(std::string(key)));
            check(cfg.load(config) && cfg.motion().menu.style==key,"menu config");
            for (float scale:{1.f,1.25f,1.5f,2.f}) {
                mon.scale=scale;mon.dpi=UINT(96*scale);
                for (bool child:{true,false}) {
                    const POINT anchor{mon.work.right-15,mon.work.bottom-12};
                    const int flip=mon.work.right-215;
                    m.open({MenuItem{L"Open"},MenuItem{L"Open in Explorer"}},anchor,child?flip:INT_MIN,mon,nullptr,MenuPlace::Below,child);
                    check(m.motionStyle_==motion::menu(key) && m.submenu_==child && m.window_.right<GetSystemMetrics(SM_XVIRTUALSCREEN),"menu style and left screen");
                    check(m.content_.right==(child?flip:mon.work.right) && m.content_.bottom==mon.work.bottom && m.side_>0,
                        "negative flip coordinate and above anchor");
                    check((m.opacity_.value()==1)==(m.motionStyle_==motion::Menu::None),"none shows immediately");
                    for(int i=0;i<10;++i)m.tick(.016);
                    const auto limit=GetTickCount64()+400;
                    do {
                        m.render();dev.flushCommit();DwmFlush();
                        if(m.needsRender()) m.tick(.005);
                    } while(m.needsRender() && GetTickCount64()<limit);
                    check(IsWindowVisible(m.hwnd_) && !m.showPending_,"menu rendered");
                    for(int i=0;i<100;++i)m.tick(.016);
                    RECT row=m.itemScreenRect(1);
                    check(m.opacity_.value()==1 && m.itemAt({(row.left+row.right)/2,(row.top+row.bottom)/2})==1,"settled menu hit");
                    m.close(true);
                    if (m.motionStyle_==motion::Menu::None) check(!IsWindowVisible(m.hwnd_),"none closes immediately");
                    for(int i=0;i<140;++i)m.tick(.016);
                    check(!m.visible() && !IsWindowVisible(m.hwnd_) && !dev.lost,"menu close");
                }
            }
        }
        m.destroy();
        cfg.setUser("motion.menu.style",Json(std::string("reveal")));
        check(cfg.load(config),"menu restored");
        std::puts("MENU OK 24 cases at negative coordinates and 4 DPI, normal, flipped submenu, hit and dismissal");
    }
    static void icons(Device& dev,Config& cfg,HWND win,const std::wstring& png) {
        IconLoader loader;
        loader.start(win,{});
        ControlCenter cc;
        cc.init({&dev,&cfg});
        cc.svc_.icons=&loader;
        cc.open_=true;
        ControlCenter::Row row{};
        row.title=L"Fixture";row.appKey=L"sample";row.appExe=png;
        for (int i=0;i<500;++i) check(cc.appIcon(row)==nullptr,"paint never decodes icon");
        check(cc.pendingIcons_.size()==1 && !cc.onIconReady(0,{}),"one subscription");
        const auto until=GetTickCount64()+4000;
        while (!cc.pendingIcons_.empty() && GetTickCount64()<until) {
            loader.deliver([&](uint64_t id,IconImage img){check(cc.onIconReady(id,img),"delivered control icon");});
            Sleep(4);
        }
        check(cc.pendingIcons_.empty() && cc.appIcon(row),"control bitmap");
        for (int i=0;i<1000;++i) {row.appKey=std::to_wstring(i);cc.appIcon(row);}
        check(cc.appIconBitmaps_.size()==128 && cc.pendingIcons_.size()<=128,"icon cap");
        auto stale=cc.pendingIcons_.begin()->first;
        cc.open_=false;
        cc.onHide();
        check(!cc.onIconReady(stale,{}) && cc.pendingIcons_.empty() && cc.appIconBitmaps_.empty(),"hidden control no late update");
        loader.stop();
        cc.destroy();
        std::puts("CONTROL: 500 draws -> 1 icon, bitmap released, 1000 rows bounded, late delivery ignored");
    }
    static void standby(Device& dev,Config& cfg) {
        Dock d;
        auto& g=d.genie_;
        RuntimeMetrics sample;
        auto mailbox=CaptureTestPeer::sampleWindow(sample);
        WindowCaptures wc;
        wc.init(dev,mailbox,9301);
        d.env_.cfg=&cfg;d.env_.dev=&dev;d.testMode_=true;
        g.init(dev,cfg,[]{}); // no watch receiver: never install a global watcher in this test
        int copies=0,fresh=0;
        d.env_.captureFrames=[&](HWND h)->uint64_t{auto c=wc.get(h);return c?c->frameCount():0;};
        d.env_.captureFrame=[&](HWND h,const RECT& wr,const RECT& vis,const RECT& shown,ComPtr<ID3D11Texture2D>& out,RECT& crop) {
            auto previous=out;
            if(!wc.copyFrame(h,wr,vis,shown,out,crop)) return false;
            ++copies;
            if(out.Get()!=previous.Get()) ++fresh;
            return true;
        };
        auto reset=[&](HWND w) {
            RECT wr{};
            check(GetWindowRect(w,&wr) && wr.right<GetSystemMetrics(SM_XVIRTUALSCREEN)-500,"hidden source remains offscreen");
            auto vis=visibleFrame(w,wr);
            d.monitor_.rect=wr;
            d.armedPlaces_[0]={w,wr,vis};
            g.arm(w);g.stage(vis,wr);
            return vis;
        };
        auto waitFor=[&](auto done) {
            const auto start=Clock::now();
            do {
                dev.flushCommit();pump();DwmFlush();wc.service();
                wc.fetchAll();wc.clearDirty();
                if(done()) return true;
            } while(ms(start)<2300);
            return false;
        };
        auto pixels=[&](ID3D11Texture2D* texture,RECT crop) {
            std::vector<uint8_t> result;
            check(textureGrid(dev,texture,crop,8,5,result),"read standby mip grid");
            return result;
        };
        ComPtr<ID3D11Texture2D> frozen;
        std::vector<uint8_t> kept;
        RECT keptCrop{};
        for(int n=0;n<3;++n) {
            HWND w=specimen(744,486);
            const auto vis=reset(w);
            Surface surface;
            check(surface.create(dev,w,680,400),"animated test surface");
            wc.want(w,16);wc.prune({w});
            auto frame=d.env_.captureFrames(w);
            auto change=[&](int k) {
                check(waitFor([&]{return surface.ready();}),"producer ready");
                auto target=surface.beginFrame();
                check(target!=nullptr,"producer render target");
                const float c[]={.1f+.2f*n,(k%2)?.85f:.2f,.1f+.05f*k,1};
                dev.ctx->ClearRenderTargetView(target,c);
                surface.finish();surface.present();
                check(waitFor([&]{return d.env_.captureFrames(w)>frame;}),"arrived animated surface");
                frame=d.env_.captureFrames(w);
                check(waitFor([&]{d.refreshStandBy();return g.standingBy()==w && bool(g.frame());}),"real hidden Dock image");
                RECT bounds{};
                check(GetWindowRect(g.window(),&bounds) && bounds.right<GetSystemMetrics(SM_XVIRTUALSCREEN)-300,"effect safely offscreen");
            };
            change(0);
            auto saved=g.frame();
            check(saved && saved.Get()!=frozen.Get() && g.standbyTarget(w,vis).Get()==saved.Get(),"only current source eligible");
            auto different=vis;OffsetRect(&different,1,0);
            check(!g.standbyTarget(mailbox,vis) && !g.standbyTarget(w,different),"foreign hwnd and changed bounds can never borrow a texture");
            const auto initial=fresh;
            int updates=0;
            auto prev=pixels(saved.Get(),g.crop());
            for(int k=1;k<=8;++k) {
                change(k);
                auto next=pixels(saved.Get(),g.crop());
                updates+=(prev!=next);prev=next;
                check(g.frame().Get()==saved.Get() && fresh==initial,"steady standby texture identity");
            }
            check(updates>4,"texture changes with animation instead of freezing");
            if(frozen) check(pixels(frozen.Get(),keptCrop)==kept,"previous minimized snapshot never overwritten");
            g.onWatchedMinimize(w);
            check(!g.standbyTarget(w,vis) && g.showStandBy(w,1000) && !g.standbyTarget(w,vis),"no reuse after first visible frame");
            auto to=vis;to.top=to.bottom-40;to.right=to.left+40;
            check(g.launch(w,to,DockEdge::Bottom) && !g.standbyTarget(w,vis),"no reuse while in flight");
            frozen=g.frame();keptCrop=g.crop();
            kept=pixels(frozen.Get(),keptCrop);
            for(int j=0;j<240 && g.active();++j) {g.tick(1./60);g.render();dev.flushCommit();}
            check(!g.active() && !g.frame() && !dev.lost,"minimize effect releases working frame");
            g.arm(nullptr);g.unstage();wc.release(w);wc.service();
            surface.destroy();DestroyWindow(w);
            pump();
        }
        wc.stopAll();g.destroy();DestroyWindow(mailbox);
        std::printf("DOCK STANDBY OK %d real updates, %d fresh textures, 3 distinct minimize cycles, old pixels intact\n",copies,fresh);
    }
    static void dock(Device& dev) {
        Dock dock;
        auto texture=[&](UINT w,UINT h) {
            D3D11_TEXTURE2D_DESC d{};
            d.Width=w; d.Height=h; d.ArraySize=1; d.MipLevels=0;
            d.SampleDesc.Count=1; d.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
            d.BindFlags=D3D11_BIND_RENDER_TARGET|D3D11_BIND_SHADER_RESOURCE;
            ComPtr<ID3D11Texture2D> t;
            check(SUCCEEDED(dev.d3d->CreateTexture2D(&d,nullptr,&t)),"genie texture");
            ComPtr<ID3D11RenderTargetView> rt;
            check(SUCCEEDED(dev.d3d->CreateRenderTargetView(t.Get(),nullptr,&rt)),"genie target");
            const float rgba[]={.2f,.3f,.4f,1};
            dev.ctx->ClearRenderTargetView(rt.Get(),rgba);
            return t;
        };
        auto gpuKiB=[&] {
            dev.ctx->Flush();
            Sleep(100);
            RuntimeSampler sampler;
            auto m=sampler.sample(dev.dxgi.Get(),282,0,0,0,0);
            using M=RuntimeMetrics;
            return (m[M::GpuLocalKiB]==M::missing || m[M::GpuSharedKiB]==M::missing)?0u:m[M::GpuLocalKiB]+m[M::GpuSharedKiB];
        };
        auto item=[&](unsigned i,UINT w,UINT h) {
            auto it=std::make_unique<DockItem>();
            it->kind=PinnedEntry::Kind::Window;
            it->genieAt=i;
            it->genieFrame=texture(w,h);
            dock.items_.push_back(std::move(it));
        };
        const auto start=gpuKiB();
        item(10,3840,2160);
        item(20,3840,2160);
        auto& icon=dock.iconGenies_[reinterpret_cast<HWND>(3)];
        icon.at=30;
        icon.frame=texture(3840,2160);
        const auto peak=gpuKiB();
        dock.trimGenieFrames();
        check(dock.iconGenies_.size()==1 && !dock.items_[0]->genieFrame && dock.items_[1]->genieFrame,"shared budget, newest across modes");
        const auto trimmed=gpuKiB();
        for (unsigned i=0;i<12;++i) item(40+i,128,128);
        dock.trimGenieFrames();
        check(dock.iconGenies_.empty(),"old icon evicted");
        for (auto& it:dock.items_) check(bool(it->genieFrame)==(it->genieAt>=44),"exact eight newest");
        dock.releaseFrameCache();
        for (auto& it:dock.items_) check(!it->genieFrame,"pressure released all frames");
        dock.items_.clear();
        const auto end=gpuKiB();
        dev.trimIdle();
        const auto idle=gpuKiB();
        std::printf("DOCK: 3 mixed 4K mip frames -> 2, 12 small -> 8 -> 0. Process DXGI total KiB %u -> %u -> %u -> %u, idle trim %u\n",start,peak,trimmed,end,idle);
        item(60,768,432);
        check(dock.items_.back()->genieFrame && !dev.lost,"texture after trim");
    }
};
}
