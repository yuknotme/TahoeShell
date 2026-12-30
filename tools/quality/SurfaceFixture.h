#pragma once
#include "ui/ControlCenter.h"
#include "ui/Dock.h"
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
