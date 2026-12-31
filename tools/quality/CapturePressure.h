#pragma once
#include "CaptureFixture.h"

// Opt-in load check. Only paint and capture HWNDs created by this process, off screen.
// Retain sizes and counts only. No memory contents, screenshots, user profile, or desktop.
namespace tahoe::capturepressure {
struct LargeBlocks {
    size_t bytes=0, count=0, largest=0;
    static LargeBlocks measure() {
        LargeBlocks result;
        MEMORY_BASIC_INFORMATION b{};
        uintptr_t at=0;
        while(VirtualQuery(reinterpret_cast<void*>(at),&b,sizeof b)==sizeof b) {
            if(b.State==MEM_COMMIT && b.Type==MEM_PRIVATE && b.RegionSize>=8*1024*1024) {
                ++result.count;
                result.bytes+=b.RegionSize;
                result.largest=std::max<size_t>(result.largest,b.RegionSize);
            }
            auto next=reinterpret_cast<uintptr_t>(b.BaseAddress)+b.RegionSize;
            if(next<=at) break;
            at=next;
        }
        return result;
    }
};
inline void run(Device& dev) {
    using M=RuntimeMetrics;
    WindowCaptures captures;
    RuntimeSampler sampler;
    M last{};
    auto mailbox=CaptureTestPeer::sampleWindow(last);
    captures.init(dev,mailbox,9002);
    std::vector<HWND> sources={specimen(1920,1080),specimen(1440,900),specimen(1120,768)};
    Surface fronts[3];
    for(int i=0;i<3;++i) {
        RECT r{};
        GetClientRect(sources[i],&r);
        check(fronts[i].create(dev,sources[i],r.right,r.bottom),"create animated fixture");
    }
    auto paint=[&](int i,int k) {
        auto& surface=fronts[i];
        if(!surface.ready()) return;
        if(auto rt=surface.beginFrame()) {
            const float color[]={float((k*3)&255)/255.f,.13f*(i+1),float((k*7)&255)/255.f,1.f};
            dev.ctx->ClearRenderTargetView(rt,color);
            surface.finish();
            surface.present();
        }
    };
    auto step=[&] {
        pump();
        captures.service();
        captures.fetchAll();
        captures.clearDirty();
    };
    auto reading=[&](const char* label,int pass) {
        last=sampler.sample(dev.dxgi.Get(),290,captures.count(),captures.queued(),captures.estimatedBytes(),0);
        const auto b=LargeBlocks::measure();
        uint64_t frames=0;
        for(auto h:sources) if(auto c=captures.get(h)) frames+=c->frameCount();
        std::printf("CAPTURE LOAD %s %d frames %llu buffers %u private %u resident %u gpu %u cpu %u handles %u blocks %zu bytes %zu largest %zu\n",
            label,pass,(unsigned long long)frames,last[M::BufferKiB],last[M::PrivateKiB],last[M::WorkingKiB],last[M::GpuLocalKiB],
            last[M::CpuTenths],last[M::Handles],b.count,b.bytes,b.largest);
        std::fflush(stdout);
    };
    auto drain=[&](int duration) {
        auto t=Clock::now();
        while(ms(t)<duration){step();Sleep(8);}
    };
    auto stage=[&](const char* label,int n,int interval,int seconds,bool copy,bool resize) {
        for(int i=0;i<n;++i) captures.want(sources[i],interval);
        captures.prune(std::vector<HWND>(sources.begin(),sources.begin()+n));
        drain(450);
        reading(label,0);
        auto t=Clock::now();
        int k=0,next=1,standbys=0,allocated=0,changed=0;
        std::vector<uint8_t> previous;
        const bool reuse=strcmp(label,"reuse")==0;
        ComPtr<ID3D11Texture2D> dest;
        while(ms(t)<1000.*seconds) {
            if(resize && !(k%12)) {
                int w=((k/12)%2)?1920:1520;
                int h=((k/12)%2)?1080:940;
                SetWindowPos(sources[0],nullptr,0,0,w,h,SWP_NOACTIVATE|SWP_NOZORDER|SWP_NOMOVE);
            }
            for(int i=0;i<std::max(n,1);++i) paint(i,k+1);
            step();
            if((reuse || strcmp(label,"standby")==0) && standbys<seconds*10 && ms(t)>=standbys*100.) {
                auto w=sources[0];
                RECT window{},crop{};
                GetWindowRect(w,&window);
                auto vis=visibleFrame(w,window);
                ComPtr<ID3D11Texture2D> scratch;
                if(reuse) scratch=dest;
                check(captures.copyFrame(w,window,vis,vis,scratch,crop) && scratch,"standby frame with mips");
                if(scratch.Get()!=dest.Get()) ++allocated;
                std::vector<uint8_t> pixels;
                check(textureGrid(dev,scratch.Get(),crop,6,4,pixels),"standby mip samples");
                if(!previous.empty() && previous!=pixels) ++changed;
                previous=std::move(pixels);
                dest=std::move(scratch);
                ++standbys;
            }
            if(copy) {
                if(auto c=captures.get(sources[0]);c && c->texture()) {
                    D3D11_TEXTURE2D_DESC desc{};
                    c->texture()->GetDesc(&desc);
                    if(!dest) {
                        desc.BindFlags=D3D11_BIND_SHADER_RESOURCE;
                        desc.Usage=D3D11_USAGE_DEFAULT;
                        desc.CPUAccessFlags=desc.MiscFlags=0;
                        check(SUCCEEDED(dev.d3d->CreateTexture2D(&desc,nullptr,dest.GetAddressOf())),"scratch texture");
                    }
                    dev.ctx->CopyResource(dest.Get(),c->texture());
                    dev.ctx->Flush();
                }
            }
            dev.flushCommit();
            DwmFlush();
            ++k;
            if(ms(t)>=next*1000.) reading(label,next++);
            if(ms(t)<k*16.) Sleep(DWORD(std::min(16.,std::max(0.,k*16.-ms(t)))));
        }
        for(int i=0;i<n;++i) {
            auto c=captures.get(sources[i]);
            check(c && c->texture() && c->frameCount()>3,"continuous updates for synthetic windows");
        }
        if(standbys) {
            std::printf("STANDBY %s refreshed=%d allocated=%d different=%d\n",label,standbys,allocated,changed);
            check(changed>=standbys*3/4 && allocated==(reuse?1:standbys),"only the hidden working image is updated in place");
        }
        if(resize) drain(650);
        check(!captures.queued() && !dev.lost,"capture pressure drained");
        dest.Reset();
        captures.suspend(true);
        captures.suspend(false);
        drain(650);
        reading(label,-1);
    };
    if(GetEnvironmentVariableW(L"TAHOE_TEST_STANDBY",nullptr,0)) {
        stage("standby",1,16,24,false,false);
        drain(4000);reading("after",0);
        stage("reuse",1,16,24,false,false);
        drain(4000);reading("after",1);
    } else {
        stage("paint",0,0,3,false,false);
        stage("single",1,16,8,false,false);
        stage("three",3,16,8,false,false);
        stage("copy",3,16,8,true,false);
        stage("resize",1,16,8,false,true);
        stage("slow",1,40,8,false,false);
    }
    for(auto& front:fronts) front.destroy();
    for(auto w:sources) DestroyWindow(w);
    drain(1000);
    reading("end",0);
    captures.stopAll();
    DestroyWindow(mailbox);
    std::printf("CAPTURE LOAD OK continuous updates on isolated test windows\n");
}
}
