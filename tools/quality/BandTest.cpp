// Версии 280/281 собираются с исходным GlassRenderer.cpp и шейдером соответствующей ревизии.
// Для теста не нужны запущенная оболочка, захват реальных окон или доступ к рабочему столу.
#include "render/GlassRenderer.h"
#if VERSION >= 281
#include "core/ImmersiveInsets.h"
#endif
#include "core/Log.h"
#include <cstdint>
#include <cstdio>
#include <chrono>
#include <string>
#include <fstream>

namespace tahoe { // запуск рендерера без всего приложения и менеджера настроек
std::string readFileUtf8(const std::wstring& path, bool* ok) {
    std::ifstream in(path.c_str(), std::ios::binary);
    if (ok) *ok = in.good();
    return std::string(std::istreambuf_iterator<char>(in), std::istreambuf_iterator<char>());
}
}

using namespace tahoe;
using Pixel = uint32_t;
constexpr Pixel dark = 0xff1d2430, light = 0xfff2f4f9, closeRed = 0xffe81123, side = 0xff6d253c;
static void ok(HRESULT hr) { if (FAILED(hr)) { printf("D3D error 0x%08lx\n",(unsigned long)hr);exit(2); } }
static int difference(Pixel a, Pixel b) {
    int diff=0;
    for(int s: {0,8,16}) diff=std::max(diff,std::abs((int)((a>>s)&255)-(int)((b>>s)&255)));
    return diff;
}
struct Case {
    const char* name;
    float scale = 1;
    bool white=false, hover=false, frame=false, text=false, two=false, rtl=false, caption=false;
    int width=936;
    float opacity=1;
    bool custom=false, gradient=false;
};

int wmain(int argc,wchar_t** argv) {
    bool hardware=argc>1 && !wcscmp(argv[1],L"hardware");
    const char* device=hardware?"hardware":"warp";
    std::string prefix=std::string("band-")+device+"-"+std::to_string(VERSION);
    FILE *metrics=nullptr, *examples=nullptr;
    fopen_s(&metrics,(prefix+".csv").c_str(),"w");
    fopen_s(&examples,(prefix+"-rows.csv").c_str(),"w");
    if(!metrics || !examples)return 2;
    logInit(widen(prefix+".log"));
    Device dev;
    D3D_FEATURE_LEVEL level;
    ok(D3D11CreateDevice(nullptr,hardware?D3D_DRIVER_TYPE_HARDWARE:D3D_DRIVER_TYPE_WARP,nullptr,D3D11_CREATE_DEVICE_BGRA_SUPPORT,
        nullptr,0,D3D11_SDK_VERSION,&dev.d3d,&level,&dev.ctx));
    if(level<D3D_FEATURE_LEVEL_11_0) return 3;
    GlassRenderer glass;
    const auto shaderPath=argc>2 ? argv[2] : VERSION==280 ? L"..\\baseline\\shaders" : L"..\\src\\shaders";
    if(!glass.init(dev, shaderPath)) {
        fprintf(stderr,"Shader initialization failed. See %s.log\n",prefix.c_str());return 4;
    }
    fprintf(metrics,"case,scale,width,height,off_by_16,peak_diff,alpha_diff,vertical_diff,median_ms\n");
    std::vector<Case> cases;
    for (float k: {1.f,1.25f,1.5f,2.f}) {
        cases.push_back({"dark_close",k,false,true});
        cases.push_back({"light_close",k,true,true});
        cases.push_back({"white_border",k,false,false,true});
        cases.push_back({"white_lettering",k,false,false,false,true});
        cases.push_back({"two_colors",k,false,true,false,true,true});
        cases.push_back({"left_close",k,false,true,false,false,false,true});
        cases.push_back({"system_buttons",k,false,true,true,true,false,false,true});
        cases.push_back({"plain",k});
        cases.push_back({"custom_buttons",k,false,true,true,false,false,false,true,936,1,true});
        cases.push_back({"custom_left",k,false,true,true,false,false,true,true,936,1,true});
        cases.push_back({"left_screen",k,false,true,true,true,true,false,true,1280});
        cases.push_back({"left_caption",k,false,true,true,false,false,true,true,936});
        cases.push_back({"narrow_group",k,false,true,false,false,false,false,true,321});
        cases.push_back({"tinted",k,false,true,false,false,false,false,false,1320,1,false,true});
    }
    cases.push_back({"crossfade",1,false,true,true,false,false,false,false,805,0.5f});
    cases.push_back({"wide",1,false,true,false,true,true,false,false,1920});
    cases.push_back({"narrow",1,false,true,false,false,false,false,false,321});
    if(hardware) cases.push_back({"4k",2,false,true,false,false,true,false,true,1920});
    int failures=0, badTotal=0;
    for(const auto& cs:cases) {
        float scale=cs.scale;
        auto px=[scale](int pts){return (int)std::round(scale*pts);};
        int w=px(cs.width),h=px(26);
        int sh=(int)ceil(scale*(VERSION==280?3:7))+1;
        std::vector<Pixel> input(w*sh), ideal(w);
        for(int x=0; x<w; x++) {
            const int edge=cs.rtl?x:w-1-x;
            Pixel bg=cs.white?light:cs.two&&x<w/3?side:dark;
            if (cs.gradient) bg+=0x010101u*(uint32_t)(58*x/w);
            ideal[x]=bg;
            for(int y=0; y<sh; y++) {
                Pixel color=bg;
                if(cs.text && ((x>px(50) && x<px(225)) || (x>w/2-px(90)&&x<w/2+px(90)))) {
                    int u=(int)floor(x/scale)%11;
                    if(u<2 || (u>=5&&u<7) || ((int)floor(y/scale)==3 && u<7)) color=0xfffefefe;
                }
                if(cs.frame && y<px(2)) color=0xffffffff;
                if(cs.hover && edge<px(47)) color=closeRed;
                if(cs.caption && edge>=px(47) && edge<px(138)) color=0xffeeeeee;
                if(cs.hover && std::abs(edge-px(23))<px(2)) color=0xffffffff;
                input[y*w+x]=color;
            }
        }
        D3D11_TEXTURE2D_DESC d{};
        d.Width=w; d.Height=sh; d.ArraySize=d.MipLevels=d.SampleDesc.Count=1;
        d.Format=DXGI_FORMAT_B8G8R8A8_UNORM;
        d.Usage=D3D11_USAGE_DEFAULT;d.BindFlags=D3D11_BIND_SHADER_RESOURCE;
        D3D11_SUBRESOURCE_DATA init{input.data(),(UINT)w*4,0};
        ComPtr<ID3D11Texture2D> src,dst,read;
        ComPtr<ID3D11ShaderResourceView> srv;
        ComPtr<ID3D11RenderTargetView> rtv;
        ok(dev.d3d->CreateTexture2D(&d,&init,&src)); ok(dev.d3d->CreateShaderResourceView(src.Get(),nullptr,&srv));
        d.Height=h;d.BindFlags=D3D11_BIND_RENDER_TARGET;
        ok(dev.d3d->CreateTexture2D(&d,nullptr,&dst)); ok(dev.d3d->CreateRenderTargetView(dst.Get(),nullptr,&rtv));
        d.BindFlags=0;d.Usage=D3D11_USAGE_STAGING;d.CPUAccessFlags=D3D11_CPU_ACCESS_READ;
        ok(dev.d3d->CreateTexture2D(&d,nullptr,&read));
        auto ctx=dev.ctx.Get();
        auto render=[&] {
            float clear[4]={};
            ctx->ClearRenderTargetView(rtv.Get(), clear);
            const BackdropView bg{srv.Get(),(UINT)w,(UINT)sh,0,0};
#if VERSION==280
            GlassStyle st;
            st.tint=Color{0,0,0,0};st.saturation=1;st.blur=st.refraction=0;
            st.specular=st.rim=st.innerLine=st.innerGlow=0;st.outline=Color{0,0,0,0};
            st.shadowOpacity=st.adaptAmount=st.adaptAmountDark=0;
            GlassShape shape;
            shape.rect=RectF{-2,-2,(float)w+4,(float)h+2};
            shape.radius=shape.bezelOverride=0.01f;shape.cornerExponent=2;shape.refractionOverride=0;
            shape.opacity=cs.opacity;shape.extendRow=std::floor(scale);
            shape.extendRows=(float)px(2);shape.extendSpread=(float)px(48);shape.extendReject=0.12f;
            glass.draw(rtv.Get(),w,h,bg,st,shape,scale,GlassDebug::Off);
#else
            ImmersiveBand band;
            band.firstRow=2*scale;band.rows=5*scale;band.spread=48*scale;band.opacity=cs.opacity;
            const int origin=std::string(cs.name)=="left_screen"? -w : 172;
            RECT screen{origin,-100,origin+w,-100+px(850)};
            const int border=px(8);
            RECT window{origin-border,-100-border,origin+w+border,screen.bottom+border};
            RECT buttons{};
            if(cs.caption&&!cs.custom) {
                const int x=border+(cs.rtl?0:w-px(138));
                buttons={x,border,x+px(138),border+px(31)};
            }
            auto guard=titleInsets(screen,scale,cs.rtl,window,buttons);
            band.left=guard.left;band.right=guard.right;
            glass.drawImmersive(rtv.Get(),w,h,bg,band);
#endif
        };
        std::vector<double> timing;
        // Время до чтения результата включает синхронизацию D3D и копирование. Это не FPS рабочего стола.
        const int repeats=hardware?10:1;
        D3D11_MAPPED_SUBRESOURCE mapped{};
        for (int run=0;run<repeats;run++) {
            const auto t0=std::chrono::steady_clock::now();
            render();
            ctx->CopyResource(read.Get(),dst.Get());
            ok(ctx->Map(read.Get(),0,D3D11_MAP_READ,0,&mapped));
            auto t1=std::chrono::steady_clock::now();
            if(run>0 || repeats==1)timing.push_back(std::chrono::duration<double,std::milli>(t1-t0).count());
            if(run+1<repeats)ctx->Unmap(read.Get(),0);
        }
        std::sort(timing.begin(),timing.end());
        double ms=timing[timing.size()/2];
        auto row=[&](int y) { return reinterpret_cast<Pixel*>((BYTE*)mapped.pData+mapped.RowPitch*y); };
        int bad=0,peak=0,alpha=0,vert=0;
        for(int x=0;x<w;x++) {
            Pixel want=0;
            for(int shift: {0,8,16,24})want|=(uint32_t)std::round(((ideal[x]>>shift)&255)*cs.opacity)<<shift;
            auto got=row(h/2)[x];
            bool seam=cs.two && std::abs(x-w/3)<=px(4);
            int delta=difference(want,got);
            if(!seam)peak=std::max(peak,delta);
            if(delta>16&&!seam)bad++;
            alpha=std::max(alpha,abs((int)(want>>24)-(int)(got>>24)));
            vert=std::max(vert,difference(row(0)[x],row(h-1)[x]));
        }
        fprintf(metrics,"%s,%.2f,%d,%d,%d,%d,%d,%d,%.5f\n",cs.name,cs.scale,w,h,bad,peak,alpha,vert,ms);
        if(scale==1&&w<1000) {
            fprintf(examples,"%s,%d,%d,",cs.name,w,sh);
            for(int j=0;j<w;j++) fprintf(examples,"%06x",row(h/2)[j]&0xffffff);
            fprintf(examples,",");
            for(auto color:input) fprintf(examples,"%06x",color&0xffffff);
            fprintf(examples,"\n");
        }
        ctx->Unmap(read.Get(),0);
        badTotal+=bad;
        if(bad>0||alpha>1||vert>2) failures++;
        if((bad || alpha>1 || vert>2)&&scale==1) printf("%s: %d/%d columns, peak %d, alpha %d, vertical %d\n",cs.name,bad,w,peak,alpha,vert);
    }
    printf("v%d %s: %zu cases, %d failed, %d incorrect columns\n",VERSION,device,cases.size(),failures,badTotal);
    fclose(metrics);fclose(examples);
    return VERSION>=281 && failures?1:0;
}
