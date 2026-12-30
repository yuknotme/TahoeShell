#pragma once
#include "core/RuntimeMetrics.h"
#include "platform/WindowCapture.h"
#include "platform/ScreenFreeze.h"

namespace tahoe {
struct CaptureTestPeer {
    static LRESULT CALLBACK metrics(HWND hwnd,UINT msg,WPARAM wp,LPARAM lp) {
        if (msg==WM_APP_RUNTIME) {
            auto value=reinterpret_cast<RuntimeMetrics*>(GetWindowLongPtrW(hwnd,GWLP_USERDATA));
            if (value) return value->result(wp,lp);
        }
        return DefWindowProcW(hwnd,msg,wp,lp);
    }
    static HWND sampleWindow(RuntimeMetrics& value) {
        WNDCLASSW wc{};
        wc.hInstance=GetModuleHandleW(nullptr);
        wc.lpszClassName=L"TahoeShell.LocalMetricsQA";
        wc.lpfnWndProc=metrics;
        RegisterClassW(&wc);
        auto window=CreateWindowExW(0,wc.lpszClassName,L"",0,0,0,0,0,HWND_MESSAGE,nullptr,wc.hInstance,nullptr);
        check(window!=nullptr,"private metrics window");
        SetWindowLongPtrW(window,GWLP_USERDATA,LONG_PTR(&value));
        return window;
    }
    static void crops() {
        FrozenScreen left{nullptr,{-7,-3,0,2},7,5}, right{nullptr,{0,0,8,9},8,9};
        left.bgra.assign(7*5*4,120);
        right.bgra.assign(8*9*4,210);
        std::vector<uint8_t> px;
        UINT w=0,h=0;
        check(cropFrozen({&left,&right},{-3,-2,4,4},0,px,w,h) && w==7 && h==6 &&
              px.size()==w*h*4 && px[0]==120 && px[4*6]==0 && px[4*7*5]==0 &&
              px[4*(7*5+6)]==210,"asymmetric monitor crop, gap, negative origin");
        check(!cropFrozen({nullptr},{0,0,1,1},0,px,w,h),"null frame");
        right.bgra.resize(8*9*4-1);
        check(!cropFrozen({&right},{0,0,1,1},0,px,w,h),"truncated monitor buffer");
        left.rect={-65000,-65000,65000,65000};
        check(!cropFrozen({&left},left.rect,0,px,w,h),"oversize crop");
    }
    static void run(Device& dev,Config& cfg,const std::wstring& config) {
        crops();
        using M=RuntimeMetrics;
        WindowCaptures captures;
        RuntimeSampler sampler;
        auto sample=[&] {
            return sampler.sample(dev.dxgi.Get(),282,captures.count(),captures.queued(),captures.estimatedBytes(),2);
        };
        auto baseline=sample();
        HWND mailbox=sampleWindow(baseline);
        auto roundtrip=M::read(mailbox);
        check(roundtrip.data==baseline.data && baseline[M::WorkingKiB]>0 && baseline[M::WorkingKiB]!=M::missing &&
            baseline[M::PrivateKiB]!=M::missing && baseline[M::Handles]>0 && baseline[M::CpuTenths]==M::missing,"runtime counters");
        check(!SendMessageW(mailbox,WM_APP_RUNTIME,0,2) && !SendMessageW(mailbox,WM_APP_RUNTIME,M::signature,-1) &&
            !SendMessageW(mailbox,WM_APP_RUNTIME,M::signature,M::Count),"numeric protocol boundaries");
        check(M::read(nullptr)[M::Version]==M::missing,"old shell unavailable");
        captures.init(dev,mailbox,9001);
        auto step=[&] {
            pump();
            captures.service();
            if (captures.fetchAll()) captures.clearDirty();
            check(captures.starting_.size()<=4 && captures.pending_.size()<=48,"bounded WGC launch");
        };
        auto waitUntil=[&](auto condition,int timeout) {
            auto start=Clock::now();
            while (ms(start)<timeout && !condition()) { step();Sleep(5); }
            return condition();
        };
        auto frame=[&](HWND w) {
            auto c=captures.get(w);
            return c && c->texture() && c->frameCount();
        };
        auto draw=[](HWND w) {
            RECT r{};
            GetClientRect(w,&r);
            auto dc=GetDC(w);
            auto brush=CreateSolidBrush(RGB(23,125,217));
            FillRect(dc,&r,brush);
            DeleteObject(brush);
            ReleaseDC(w,dc);
            DwmFlush();
        };
        auto first=specimen(740,482);
        auto start=Clock::now();
        captures.want(first,16);
        captures.prune({first});
        captures.service();
        draw(first);
        bool ready=waitUntil([&]{return frame(first);},2000);
        if (!ready) {
            std::printf("WGC unavailable for offscreen fixture: active=%zu queued=%zu failed=%zu\n",
                captures.count(),captures.queued(),captures.failedAt_.size());
            std::fflush(stdout);
        }
        check(ready,"WGC first real frame of test HWND");
        const auto firstMs=ms(start);
        check(captures.estimatedBytes()>0,"buffer estimate nonzero");
        const auto old=captures.get(first)->size();
        SetWindowPos(first,nullptr,0,0,835,530,SWP_NOMOVE|SWP_NOACTIVATE|SWP_NOZORDER);
        draw(first);
        check(waitUntil([&]{auto s=captures.get(first)->size();return s.cx>old.cx+60 && s.cy>old.cy+20;},1300),"WGC resize");
        check(captures.takeResized(),"resize notification");
        RECT wr{};GetWindowRect(first,&wr);
        RECT vis=visibleFrame(first,wr);
        ComPtr<ID3D11Texture2D> copy;
        const bool copied=waitUntil([&]{copy=captures.stillFrame(first,wr,vis);return bool(copy);},700);
        auto* src=captures.get(first);
        D3D11_TEXTURE2D_DESC raw{};
        src->texture()->GetDesc(&raw);
        std::printf("WGC source %u x %u format=%d content=%ld x %ld window=%ld x %ld visible=%ld x %ld shift=%ld x %ld n=%llu\n",
            raw.Width,raw.Height,raw.Format,src->size().cx,src->size().cy,wr.right-wr.left,wr.bottom-wr.top,
            vis.right-vis.left,vis.bottom-vis.top,src->shift().x,src->shift().y,src->frameCount());
        std::fflush(stdout);
        check(copied,"actual cropped frame");
        D3D11_TEXTURE2D_DESC desc{};copy->GetDesc(&desc);
        check(desc.Width>800 && desc.Height>480,"resized crop");
        copy.Reset();
        WindowTransition tr;
        cfg.setUser("motion.windowTransition.closeStyle",Json(std::string("tube")));
        check(cfg.load(config),"tube switch from settings file");
        tr.init(dev,cfg,[]{});
        tr.setStillFrame([&](HWND w,const RECT& r,const RECT& v){ return captures.stillFrame(w,r,v); });
        tr.remember(first,wr,vis);
        start=Clock::now();
        check(tr.closing(first)==tahoehook::kTransitionNone && tr.usesStill(first),"WGC -> transition real source");
        const auto ack=ms(start);
        DestroyWindow(first);
        captures.release(first);
        captures.service();
        check(!captures.count() && tr.active(),"texture survives closing and release");
        unsigned frames=0;
        while (tr.active() && ms(start)<800) {
            tr.tick();tr.render();dev.flushCommit();pump();DwmFlush();++frames;
        }
        check(!tr.active() && !dev.lost && frames>=2,"actual WGC effect completed");
        tr.destroy();
        std::printf("WGC real frame %.2f ms, resize %u x %u, tube reply %.2f ms, %u ticks\n",
            firstMs,desc.Width,desc.Height,ack,frames);
        std::fflush(stdout);

        std::vector<HWND> windows;
        for (int i=0;i<12;++i) windows.push_back(specimen(400+i*20,280+i*8));
        std::vector<M> after;
        for (int round=0;round<4;++round) {
            start=Clock::now();
            for (int k=0;k<100;++k) for (auto w:windows) captures.want(w,16);
            check(captures.queued()==windows.size(),"1200 repeated requests deduplicated");
            captures.prune(windows);
            step();
            check(waitUntil([&]{return std::all_of(windows.begin(),windows.end(),frame);},3000),"12 WGC sessions");
            auto full=ms(start);
            auto total=captures.estimatedBytes();
            check(total>12ull*300*225*4*3 && !captures.queued(),"account for 12 pools");
            while (ms(start)<290) {step();Sleep(10);} // past the 250ms sensor cache
            captures.prune({});
            const auto end=Clock::now();
            auto peak=sample();
            check(peak[M::Captures]==windows.size() && peak[M::BufferKiB]==total/1024,"peak snapshot is current");
            check(waitUntil([&]{captures.prune({});return captures.count()==0;},1100),"evict at pressure");
            step();
            check(captures.graveyard_.empty() && !captures.queued() && !captures.estimatedBytes(),"post-churn empty");
            auto elapsed=ms(end);
            for(int k=0;k<35;++k) {pump();Sleep(8);}
            auto idle=sample();
            check(idle[M::CpuTenths]<=1000 && idle[M::Captures]==0,"second CPU and release sample");
            after.push_back(idle);
            std::printf("WGC cycle %d start %.1f evict %.1f ms, buffers %llu KiB, peak->idle KiB private %u->%u DXGI local %u->%u handles %u->%u\n",
                round+1,full,elapsed,total/1024,peak[M::PrivateKiB],idle[M::PrivateKiB],peak[M::GpuLocalKiB],idle[M::GpuLocalKiB],
                peak[M::Handles],idle[M::Handles]);
            std::fflush(stdout);
        }
        check(after.back()[M::Handles]<=after.front()[M::Handles]+32,"WGC handle stability");
        check(after.back()[M::Gdi]<=after.front()[M::Gdi]+2 && after.back()[M::User]<=after.front()[M::User]+2,"GDI USER stability");
        for (int cycle=0;cycle<32;cycle++) {
            for (auto w:windows) captures.want(w,16);
            captures.service();
            captures.suspend(true);
            captures.want(windows.front(),16);
            check(!captures.count() && !captures.queued() && !captures.pruneDue_ &&
                   captures.lastWanted_.empty() && captures.kept_.empty(),"lock during start");
            captures.suspend(false);
        }
        captures.want(windows.front(),16);
        captures.prune({windows.front()});
        check(waitUntil([&]{return frame(windows.front());},2500),"capture after resume");
        captures.prune({});
        auto grace=Clock::now();
        check(waitUntil([&]{captures.prune({});return !captures.count();},2100) && ms(grace)>=1430,"normal grace preserved");
        captures.stopAll();
        for (auto w:windows) DestroyWindow(w);
        DestroyWindow(mailbox);
        pump();
        std::printf("WGC OK 48 short sessions, 32 interrupted batches, resume, grace %.1f ms, no desktop capture\n",ms(grace));
    }
};
} // namespace tahoe
