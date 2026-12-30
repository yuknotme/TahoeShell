#include "ui/DesktopBoard.h"
#include "design/Design.h"
#include "core/Lang.h"
#include <numbers>

namespace tahoe {
namespace {
using Ink=D2D1_COLOR_F;
constexpr float pi=std::numbers::pi_v<float>;
Ink color(UINT32 rgb,float alpha=1.f){return D2D1::ColorF(rgb,alpha);}
RectF inset(RectF r,float x,float y) {return {r.x+x,r.y+y,r.w-2*x,r.h-2*y};}
std::wstring digits(int n){return (n<10?L"0":L"")+std::to_wstring(n);}
std::wstring percent(float n) {return n>=0?std::to_wstring(std::lround(n*100))+L"%":L"—";}
std::wstring dateString(const SYSTEMTIME& day,const wchar_t* pattern) {
    wchar_t buf[96]{};
    GetDateFormatEx(lang::en()?L"en-US":L"ru-RU",0,&day,pattern,buf,int(std::size(buf)),nullptr);
    if(buf[0]) CharUpperBuffW(buf,1);
    return buf;
}
struct Paint {
    Device& dev;
    ID2D1DeviceContext* d;
    float s;
    ComPtr<ID2D1SolidColorBrush> brush;
    void rect(RectF b,float radius,Ink c,float stroke=0) {
        if(b.w<.1f || b.h<.1f) return;
        brush->SetColor(c);
        auto r=D2D1::RoundedRect(toD2D(b),radius,radius);
        if(stroke>0) d->DrawRoundedRectangle(r,brush.Get(),stroke);
        else d->FillRoundedRectangle(r,brush.Get());
    }
    void disk(float x,float y,float r,Ink c,float stroke=0) {
        brush->SetColor(c);auto shape=D2D1::Ellipse({x,y},r,r);
        if(stroke>0) d->DrawEllipse(shape,brush.Get(),stroke);
        else d->FillEllipse(shape,brush.Get());
    }
    void line(float x,float y,float x1,float y1,Ink c,float stroke=1.f) {
        brush->SetColor(c);d->DrawLine({x,y},{x1,y1},brush.Get(),stroke);
    }
    void arrow(RectF r,float dir,Ink c,float a=4) {
        float x=r.cx(),y=r.cy();
        line(x-a*.45f*dir,y-a,x+a*.5f*dir,y,c,a*.39f);
        line(x-a*.45f*dir,y+a,x+a*.5f*dir,y,c,a*.39f);
    }
    void gradient(RectF r,Ink a,Ink b,float radius=0) {
        D2D1_GRADIENT_STOP stops[]={{0,a},{1,b}};
        ComPtr<ID2D1GradientStopCollection> map;
        ComPtr<ID2D1LinearGradientBrush> blend;
        if(SUCCEEDED(d->CreateGradientStopCollection(stops,2,&map)) &&
           SUCCEEDED(d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties({r.x,r.y},{r.x,r.bottom()}),
            map.Get(),&blend))) d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(r),radius,radius),blend.Get());
        else rect(r,radius,a);
    }
    void label(std::wstring value,RectF r,float size,Ink c,DWRITE_FONT_WEIGHT weight=DWRITE_FONT_WEIGHT_MEDIUM,
               TextAlign align=TextAlign::Center,bool file=false) {
        if(value.empty() || r.w<1 || r.h<1) return;
        for(auto& ch:value) if(ch<32) ch=' ';
        const auto font=design().font(size/s,s,weight,align);
        auto text=design().layoutRaw(font,value,r.w,r.h);
        if(!text) return;
        text->SetWordWrapping(file?DWRITE_WORD_WRAPPING_EMERGENCY_BREAK:DWRITE_WORD_WRAPPING_NO_WRAP);
        if(file) text->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        ComPtr<IDWriteInlineObject> ellipsis;
        dev.dwrite->CreateEllipsisTrimmingSign(font.format.Get(),&ellipsis);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER,file?UINT32(L'.'):0u,file?1u:0u};
        text->SetTrimming(&trim,ellipsis.Get());
        brush->SetColor(c);
        d->DrawTextLayout({r.x,r.y},text.Get(),brush.Get(),D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    void coast(float w,float h,float v,float bend,Ink shade,float phase) {
        ComPtr<ID2D1PathGeometry> path;ComPtr<ID2D1GeometrySink> sink;
        if(FAILED(dev.d2dFactory->CreatePathGeometry(&path)) || FAILED(path->Open(&sink))) return;
        sink->BeginFigure({0,h},D2D1_FIGURE_BEGIN_FILLED);
        for(int i=0;i<=220;++i) {
            const float x=i/220.f;
            const float y=v+bend*(std::sin(x*7+phase)+.36f*std::sin(x*18+phase)+.17f*std::cos(x*26-phase)+.036f*std::sin(x*60+phase));
            sink->AddLine({x*w,y*h});
        }
        sink->AddLine({w,h});sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        if(SUCCEEDED(sink->Close())) {brush->SetColor(shade);d->FillGeometry(path.Get(),brush.Get());}
    }
    void backdrop(float w,float h,float hour) {
        const auto sky=board::sky(hour);
        const float top=h*.63f,sz=std::min(w,h);
        gradient({0,0,w,top+2},color(sky.top),color(sky.horizon));
        const float x=w*sky.sunX,y=h*sky.sunY;
        if(sky.light<.98f) for(int i=0;i<120;++i) {
            auto u=unsigned(i+12)*2654435761u,v=(u^(u>>17))*2246822519u;
            disk(w*(float(u%1023)/1023),h*(.39f*float(v%957)/957),(.0005f+.00026f*(i%4))*sz,color(0xe3eeff,.5f*(1-sky.light)));
        }
        const bool moon=sky.light<.21f;
        const float cx=moon?w*.71f:x,cy=moon?h*.245f:y;
        for(int i=12;i>0;--i) disk(cx,cy,sz*(.047f+i*.008f),color(sky.sun,.017f));
        disk(cx,cy,sz*(moon?.034f:.052f),color(sky.sun));
        coast(w,h,.535f,.043f,color(sky.sea,.39f),1.2f);
        coast(w,h,.596f,.064f,color(sky.coast,.49f),3.68f);
        gradient({0,top,w,h-top},color(sky.sea),color(sky.coast));
        for(int i=0;i<100;++i) {
            float t=i/100.f;
            float width=sz*(.005f+.09f*t)*(.7f+.3f*std::sin(189*t));
            float mx=cx+std::sin(89*t)*width;
            line(mx-width,top+.32f*h*t,mx+width,top+.32f*h*t,color(sky.sun,.34f*(1-t)),std::max(1.f,sz*.001f));
        }
        coast(w,h,.863f,.114f,color(sky.coast,.85f),5.1f);
        coast(w,h,.964f,.111f,color(sky.coast),2.96f);
    }
    void meter(float x,float y,float radius,float progress,Ink tone,float weight) {
        Ink bg=tone;bg.a=.18f;disk(x,y,radius,bg,weight);
        const int segments=std::clamp(int(std::lround(progress*112)),0,112);
        float lx=x,ly=y-radius;
        for(int i=1;i<=segments;++i) {
            float angle=i*2*pi/112;
            const auto px=x+std::sin(angle)*radius,py=y-std::cos(angle)*radius;
            line(lx,ly,px,py,tone,weight);
            disk(px,py,weight*.5f,tone);
            lx=px;ly=py;
        }
    }
};
} // namespace
void DesktopBoard::draw(Host& p,ID2D1DeviceContext* d) {
    p.targets.clear();
    const float w=float(p.rect.right-p.rect.left),h=float(p.rect.bottom-p.rect.top);
    const float s=p.scale;
    if(w<=0 || h<=0 || s<=0) return;
    Paint q{*env_.dev,d,s};
    if(FAILED(d->CreateSolidColorBrush(color(0xffffff),&q.brush))) return;
    d->Clear(color(0x182233,p.board()?1.f:0.f));
    d->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    const bool dark=options_.look=="dark" || (options_.look=="auto" && env_.cfg->isDark());
    const bool tint=options_.look=="color";
    auto white=[](float a=1.f){return color(0xffffff,a);};
    constexpr auto bold=DWRITE_FONT_WEIGHT_SEMI_BOLD,normal=DWRITE_FONT_WEIGHT_MEDIUM;
    constexpr auto left=TextAlign::Leading;
    if(p.board()) {
        bool drawn=false;
        if(options_.wall=="system" && env_.wallpaper) if(auto tex=env_.wallpaper(p.display)) {
            ComPtr<IDXGISurface> surface;
            ComPtr<ID2D1Bitmap1> image;
            auto props=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_IGNORE));
            if(SUCCEEDED(tex->QueryInterface(IID_PPV_ARGS(&surface))) && SUCCEEDED(d->CreateBitmapFromDxgiSurface(surface.Get(),&props,&image))) {
                d->DrawBitmap(image.Get(),D2D1::RectF(0,0,w,h));drawn=true;
            }
        }
        if(!drawn) q.backdrop(w,h,options_.wall=="night"?0.f:options_.wall=="dawn"?6.3f:options_.wall=="sky"?minute_/60.f:12.f);
        const auto& layout=p.layout;
        const auto a=layout.panel;
        const auto* g=group(p);
        auto hover=[&](Action action,int n=-1){return p.hover.type==action && p.hover.index==n;};
        auto pill=[&](RectF box,Action id,float opacity=.14f) {
            q.rect(box,box.h/2,white(hover(id)?.26f:opacity));q.rect(box,box.h/2,white(.13f),s);
        };
        if(g) {
            q.rect({0,0,w,h},0,color(0x020a1b,.28f));
            q.gradient(a,color(0x223046,.965f),color(0x111d2f,.975f),26*s);
            q.rect(inset(a,.6f*s,.6f*s),26*s,white(.18f),1.1f*s);
            pill(layout.back,Action::Back);
            q.arrow(layout.back,-1,white(),5*s);
            auto title=board::title(g->type)+L"   ·   "+std::to_wstring(g->items.size());
            q.label(title,layout.caption,21*s,white(),bold,left);
            pill(layout.openFolder,Action::Folder);
            q.label(lang::tr(L"Открыть папку"),layout.openFolder,13.5f*s,white(),bold);
        } else {
            q.rect(layout.mode,20*s,color(0x11213b,hover(Action::Mode)?.87f:.67f));
            q.label(lang::tr(options_.groupDates?L"По дате":L"По типу"),layout.mode,13*s,white(),bold);
            auto r=layout.settings;
            q.rect(r,20*s,color(0x11213b,hover(Action::Settings)?.87f:.67f));
            for(int i=-1;i<=1;++i) q.disk(r.cx()+i*6*s,r.cy(),1.6f*s,white());
            if(p.groups.empty()) {
                auto b=layout.panel;
                q.rect({b.x,b.y+56*s,b.w,42*s},18*s,color(0x0d1b2e,.67f));
                q.label(lang::tr(L"Нет файлов"),{b.x,b.y+56*s,b.w,42*s},13*s,white(.82f));
            }
        }
        for(int i=0;i<int(layout.cells.size());++i) {
            auto file=entry(p,i);
            if(!file) continue;
            auto cell=layout.cells[i];
            const bool hot=hover(g?Action::File:Action::Stack,i);
            const auto side=std::min({(g?66:54)*s,cell.w*.68f,cell.h-(g?40:38)*s});
            const auto x=cell.cx(),y=cell.cy()-12*s;
            if(g && (hot || file->path==p.selected)) q.rect(cell,18*s,file->path==p.selected?color(0x2879d6,.83f):white(.09f));
            auto icon=RectF{x-side/2,y-side/2,side,side};
            if(!g) {
                for(int j=2;j>0;--j) {
                    auto card=inset(icon,j*3.f*s,0);card.y-=j*4*s;
                    q.rect(card,10*s,color(0xeaf2ff,.93f-j*.22f));
                    q.rect(card,10*s,color(0x172952,.27f),s);
                }
                q.rect(icon,11*s,white(hot?1.f:.93f));icon=inset(icon,3*s,3*s);
            }
            if(auto pos=p.icons.find(file->path);pos!=p.icons.end() && pos->second.pixels) {
                const auto dim=pos->second.pixels->GetPixelSize();
            const auto fit=std::min(icon.w/std::max(1u,dim.width),icon.h/std::max(1u,dim.height));
            const float iw=dim.width*fit,ih=dim.height*fit;
            RectF dest{x-iw/2,y-ih/2,iw,ih};
            if(g && pos->second.photo) {
                q.rect({dest.x-3*s,dest.y-2*s,iw+6*s,ih+7*s},5*s,color(0x071325,.46f));
                q.rect({dest.x-2*s,dest.y-2*s,iw+4*s,ih+4*s},4*s,white(.92f));
            }
            d->DrawBitmap(pos->second.pixels.Get(),toD2D(dest));
            } else {
                constexpr unsigned palette[]={0x299fe8,0x596cbb,0x9962c0,0xd26085,0x178d88,0x486bc6,0xc08a31,0x6077a7};
                auto kind=board::kind(*file,false,day_);
                auto tone=color(palette[unsigned(kind)%8]);
                q.rect(icon,icon.w*.19f,tone);
                const auto u=icon.w;
                if(file->folder) {
                    q.rect({x-icon.w*.37f,y-icon.h*.21f,icon.w*.74f,icon.h*.47f},4*s,white(.86f));
                    q.rect({x-icon.w*.37f,y-icon.h*.29f,icon.w*.31f,icon.h*.17f},3*s,white(.86f));
                } else if(kind==K::Links) {
                    q.disk(x,y,u*.32f,white(.93f));
                    q.line(x-u*.14f,y+u*.14f,x+u*.14f,y-u*.14f,tone,.062f*u);
                    q.line(x-u*.08f,y-u*.14f,x+u*.17f,y-u*.14f,tone,.062f*u);
                    q.line(x+u*.14f,y-u*.14f,x+u*.14f,y+u*.08f,tone,.062f*u);
                } else if(kind==K::Movies) {
                    q.disk(x,y,u*.33f,white(.92f));
                    for(int j=0;j<=10;++j) {
                        auto height=u*(10-j)*.016f;
                        q.line(x-u*.095f+u*.025f*j,y-height,x-u*.095f+u*.025f*j,y+height,tone,.041f*u);
                    }
                } else if(kind==K::Photos) {
                    q.rect(inset(icon,u*.16f,u*.23f),.07f*u,white(.95f),.047f*u);
                    q.disk(x+.147f*u,y-.105f*u,u*.063f,white(.93f));
                    q.line(x-.302f*u,y+.178f*u,x-.095f*u,y-.04f*u,white(),.053f*u);
                    q.line(x-.117f*u,y-.04f*u,x+.08f*u,y+.157f*u,white(),.053f*u);
                    q.line(x+.055f*u,y+.157f*u,x+.148f*u,y+.07f*u,white(),.053f*u);
                    q.line(x+.12f*u,y+.07f*u,x+.28f*u,y+.238f*u,white(),.053f*u);
                } else if(kind==K::Archives) {
                    q.rect({x-.31f*u,y-.139f*u,.62f*u,.381f*u},.038f*u,white(.94f));
                    q.rect({x-.37f*u,y-.282f*u,.74f*u,.11f*u},.022f*u,white(.95f));
                    q.line(x-.108f*u,y-.035f*u,x+.108f*u,y-.035f*u,tone,.047f*u);
                } else {
                    q.rect({x-icon.w*.24f,y-icon.h*.32f,icon.w*.48f,icon.h*.64f},3*s,white(.95f));
                    for(int j=-1;j<2;++j) q.line(x-icon.w*.15f,y+j*icon.h*.1f,x+icon.w*.15f,y+j*icon.h*.1f,color(0x425c8e,.72f),1.5f*s);
                }
            }
            if(g) {
                q.label(file->name,{cell.x+6*s,y+side/2+5*s,cell.w-12*s,34*s},12.5f*s,white(),normal,TextAlign::Center,true);
            } else {
                const auto& stack=p.groups[layout.start+i];
                RectF counter{x+side*.5f-11*s,y-side/2-4*s,29*s,21*s};
                if(stack.items.size()>=100) {counter.x-=6*s;counter.w+=12*s;}
                q.rect(counter,11*s,color(0x1267c8));
                q.label(std::to_wstring(stack.items.size()),counter,11.5f*s,white(),bold);
                RectF caption{cell.x,y+side/2+6*s,cell.w,25*s};
                q.rect(caption,12.5f*s,color(hot?0x1766c0:0x09172b,.72f));
                q.label(board::title(stack.type),inset(caption,3*s,0),12.5f*s,white(),bold);
            }
        }
        if(layout.pages>1) {
            auto first=layout.previous,last=layout.next;
            RectF track{first.x,first.y,last.right()-first.x,first.h};
            q.rect(track,18*s,color(0x09172b,.72f));
            q.arrow(first,-1,white(layout.page>0?1.f:.32f),4*s);
            q.arrow(last,1,white(layout.page+1<layout.pages?1.f:.32f),4*s);
            q.label(std::to_wstring(layout.page+1)+L" / "+std::to_wstring(layout.pages),inset(track,28*s,0),12*s,white(.92f));
        }
        if(g && a.w>480*s) {
            RectF hint{a.x+30*s,a.bottom()-50*s,a.w*.5f-113*s,33*s};
            const auto* over=p.hover.type==Action::File?entry(p,p.hover.index):nullptr;
            q.label(over?over->name:lang::tr(L"Двойной щелчок — открыть"),hint,12*s,white(.86f),normal,left);
        }
        return;
    }

    const float width=w/s;
    const float mid=width/2;
    auto R=[&](float x,float y,float a,float b) {return RectF{x*s,y*s,a*s,b*s};};
    bool wide=p.wide;
    bool inverted=tint || dark;
    auto ink=[&](float a=1.f){return color(inverted?0xf9fbff:0x152136,a);};
    constexpr unsigned palette[]={0x376d9a,0x904764,0x674885,0x156980,0x267563,0x326db1};
    auto base=tint?palette[size_t(p.widget)]:dark?0x222935u:0xfafcfeu;
    auto end=tint?((base>>1)&0x7f7f7f):dark?0x121822u:0xe1e9f5u;
    q.gradient({0,0,w,h},color(base,.975f),color(end,.97f),26*s);
    q.rect(inset({0,0,w,h},.7f*s,.7f*s),25*s,white(inverted?.23f:.65f),1.3f*s);
    const auto accent=color(inverted?0x85cafa:0x156abc);
    auto control=[&](RectF r,Action type) {
        p.targets.push_back({{type},r});
        q.rect(r,r.h/2,ink(p.hover.type==type?.20f:.085f));
    };
    auto label=[&](std::wstring text,RectF b,float size,Ink c,DWRITE_FONT_WEIGHT weight=DWRITE_FONT_WEIGHT_MEDIUM,TextAlign align=TextAlign::Center) {
        q.label(std::move(text),b,size*s,c,weight,align);
    };
    auto today=local_;
    if(p.widget==W::Clock) {
        const float cx=wide?85:mid,cy=82;
        q.disk(cx*s,cy*s,72*s,color(inverted?0x0b111c:0xffffff,.87f));
        auto hand=[&](float n,float a,float b,float weight,Ink c) {
            float dx=std::sin(n*pi*2)*s,dy=-std::cos(n*pi*2)*s;
            q.line(cx*s+dx*a,cy*s+dy*a,cx*s+dx*b,cy*s+dy*b,c,weight*s);
            if(weight>=2.f) q.disk(cx*s+dx*b,cy*s+dy*b,weight*.5f*s,c);
        };
        for(int i=0;i<60;++i) hand(i/60.f,i%5?65.f:60.f,68,i%5?.9f:1.8f,ink(i%5?.32f:.84f));
        for(int i=1;i<=12;++i) {
            auto a=i*pi/6;
            label(std::to_wstring(i),R(cx+48*std::sin(a)-11,cy-48*std::cos(a)-10,22,20),13.f,ink(),bold);
        }
        hand((today.wHour+today.wMinute/60.f)/12,-5,33,4.8f,ink());
        hand(today.wMinute/60.f,-6,53,3.1f,ink());
        q.disk(cx*s,cy*s,4.3f*s,color(0xf48032));
        if(wide) {
            auto zone=width-184;
            label(dateString(today,L"dddd"),R(170,30,zone,25),15,ink(.71f),bold);
            label(digits(today.wHour)+L":"+digits(today.wMinute),R(170,53,zone,52),37,ink(),bold);
            label(dateString(today,lang::en()?L"MMMM d":L"d MMMM"),R(170,106,zone,22),14,ink(.84f));
        }
    } else if(p.widget==W::Calendar) {
        const int absolute=today.wYear*12+today.wMonth-1+p.month;
        SYSTEMTIME day{};day.wDay=1;day.wYear=WORD(absolute/12);day.wMonth=WORD(absolute%12+1);
        SYSTEMTIME next=day;
        if(++next.wMonth==13){next.wMonth=1;++next.wYear;}
        const int start=board::dayNumber(day),length=board::dayNumber(next)-start;
        const float gridLeft=wide?width-158.f:6.f;
        if(wide) {
            auto area=gridLeft-16;
            label(dateString(today,L"dddd"),R(12,19,area,24),14,ink(.72f),bold);
            label(std::to_wstring(today.wDay),R(12,39,area,75),59,ink(),DWRITE_FONT_WEIGHT_LIGHT);
            label(dateString(today,L"MMMM"),R(12,114,area,24),16,ink(.89f),bold);
        }
        auto red=color(inverted?0xff8d8a:0xc13c35);
        auto prev=R(gridLeft+4,9,24,24),forward=R(gridLeft+124,9,24,24);
        control(prev,Action::LastMonth);control(forward,Action::NextMonth);
        q.arrow(prev,-1,ink(.82f),3.6f*s);q.arrow(forward,1,ink(.82f),3.6f*s);
        label(dateString(day,day.wYear==today.wYear?L"MMMM":L"MMM yy"),R(gridLeft+29,8,94,26),13,red,bold);
        const wchar_t* days=lang::en()?L"MTWTFSS":L"ПВСЧПСВ";
        for(int i=0;i<7;++i)
            label(std::wstring(1,days[i]),R(gridLeft+6+20.f*i,35,20,15),10.2f,ink(.55f),bold);
        for(int n=1;n<=length;++n) {
            int slot=start%7+n-1;
            auto b=R(gridLeft+6+20.f*(slot%7),50+16.8f*(slot/7),20,16.8f);
            bool active=p.month==0 && n==today.wDay;
            if(active) q.disk(b.cx(),b.cy(),8.5f*s,color(0xe54842));
            label(std::to_wstring(n),b,10.5f,active?white():ink(slot%7>=5?.58f:1.f),bold);
        }
    } else if(p.widget==W::System) {
        label(board::title(W::System),R(18,11,width-36,25),14,ink(),bold,left);
        auto meter=[&](float x,float y,float radius,float value,Ink shade,std::wstring name) {
            if(wide) {
                q.meter(x*s,y*s,radius*s,value,shade,7*s);
                label(percent(value),R(x-radius,y-15,2*radius,30),19,ink(),bold);
                label(name,R(x-width*.22f,126,width*.44f,25),12,ink(.76f),bold);
            } else {
                label(name,R(18,y-19,80,21),12,ink(.76f),bold,left);
                label(percent(value),R(width-74,y-20,56,22),14,ink(),bold,TextAlign::Trailing);
                q.rect(R(18,y+8,width-36,8),4*s,ink(.10f));
                if(value>0) q.rect(R(18,y+8,(width-36)*value,8),4*s,shade);
            }
        };
        meter(width*.25f,wide?81.f:64.f,39,load_.cpu,accent,lang::tr(L"ЦП"));
        meter(width*.75f,wide?81.f:116.f,39,load_.ram,color(inverted?0xb6a0ff:0x825ac8),lang::tr(L"Память"));
    } else if(p.widget==W::Battery) {
        auto x=wide?83.f:mid,y=wide?82.f:67.f;
        float charge=load_.percent<=100?load_.percent*.01f:-1;
        auto tone=color(!load_.charging && charge>=0 && charge<.2f?0xf16650:inverted?0x52dc97:0x17885b);
        q.meter(x*s,y*s,wide?52*s:44*s,charge,tone,8*s);
        q.rect(R(x-17,y-11,31,22),5*s,ink(),2*s);
        q.rect(R(x+17,y-4,3,8),1*s,ink());
        if(charge>0) q.rect(R(x-14,y-8,25*charge,16),3*s,tone);
        if(load_.plugged || load_.charging) {
            auto bolt=color(inverted?0xffe980:0xf69528);
            q.line((x+3)*s,(y-14)*s,(x-5)*s,y*s,bolt,3.4f*s);
            q.line((x-6)*s,y*s,(x+4)*s,y*s,bolt,3.4f*s);
            q.line((x+3)*s,y*s,(x-5)*s,(y+14)*s,bolt,3.4f*s);
        }
        auto status=lang::tr(load_.charging?L"Заряжается":load_.plugged?L"От сети":load_.battery?L"От батареи":L"Нет данных");
        if(wide) {
            label(load_.battery?percent(charge):lang::tr(L"Питание"),R(148,42,width-160,47),31,ink(),bold);
            label(status,R(148,92,width-160,24),15,ink(.76f));
        } else label(load_.battery?percent(charge):status,R(10,118,width-20,32),21,ink(),bold);
    } else if(p.widget==W::Media) {
        auto art=wide?R(15,17,130,130):R(mid-22,12,44,44);
        q.rect(art,12*s,ink(.15f));
        const auto side=media_.artSide;
        bool image=false;
        if(media_.has && side>0 && side<=1024 && media_.artPixels.size()==size_t(side)*side*4) {
            ComPtr<ID2D1Bitmap1> bmp;
            const auto prop=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED));
            if(SUCCEEDED(d->CreateBitmap({side,side},media_.artPixels.data(),side*4,&prop,&bmp))) {
                d->DrawBitmap(bmp.Get(),toD2D(inset(art,3*s,3*s)));image=true;
            }
        }
        if(!image) {
            auto a=art.cx(),b=art.cy(),u=art.w*.19f;
            q.disk(a-u*.7f,b+u*.89f,u*.45f,ink());
            q.disk(a+u*.85f,b+u*.57f,u*.45f,ink());
            q.line(a-u*.35f,b+u,a-u*.35f,b-u,ink(),u*.23f);
            q.line(a+u*1.2f,b+u*.6f,a+u*1.2f,b-u*1.18f,ink(),u*.23f);
            q.line(a-u*.45f,b-u*.92f,a+u*1.29f,b-u*1.06f,ink(),u*.41f);
        }
        auto off=wide?156.f:10.f,span=width-off-(wide?15.f:10.f),cx=off+span*.5f;
        label(media_.has && !media_.title.empty()?media_.title:board::title(W::Media),
              R(off,wide?25.f:57.f,span,23),wide?15.f:13.f,ink(),bold);
        label(media_.has?media_.artist:lang::tr(L"Нет воспроизведения"),
              R(off,wide?49.f:79.f,span,20),12,ink(.71f));
        auto button=[&](Action kind,int dir,bool available) {
            auto r=R(cx+dir*43-18,wide?94.f:110.f,36,36);
            auto tone=ink(available?.94f:.28f);
            if(available) control(r,kind);
            float x=r.cx(),y=r.cy();
            if(dir==0 && media_.playing) {
                for(auto i:{-1,1}) q.rect({x+(i*4-2)*s,y-7*s,4*s,14*s},s,tone);
            } else {
                const auto k=float(dir?dir:1);
                for(int i=-6;i<=6;++i)
                    q.line(x-4.5f*k*s,y+i*s,x+(5.5f-1.6f*std::abs(i))*k*s,y+i*s,tone,1.1f*s);
                if(dir) q.line(x+6*k*s,y-6*s,x+6*k*s,y+6*s,tone,2*s);
            }
        };
        button(Action::Previous,-1,media_.has && media_.canPrevious);
        button(Action::Play,0,media_.has);
        button(Action::Forward,1,media_.has && media_.canNext);
    } else if(p.widget==W::Weather) {
        bool ready=options_.useWeather() && weather_.state==board::Weather::Ready;
        auto name=ready?weather_.city:options_.city.empty()?board::title(W::Weather):options_.city;
        const float font=wide || name.size()<13?16.f:name.size()<=17?14.f:12.f;
        label(name,R(wide?16.f:8.f,11,width-(wide?32.f:16.f),26),font,ink(),bold,wide?left:TextAlign::Center);
        if(ready) {
            auto code=weather_.code;
            float x=wide?width-85:123,y=wide?80.f:67.f;
            float f=wide?1.4f:.74f;
            if(code<3) q.disk(x*s,y*s,(code?17:21)*f*s,color(weather_.day?0xffc044:0x98b8fa));
            if(code!=0) {
                auto cloud=color(inverted?0xf5faff:0x98accb);
                q.disk((x-13*f)*s,(y+7*f)*s,12*f*s,cloud);
                q.disk((x+1*f)*s,(y+1*f)*s,15*f*s,cloud);
                q.disk((x+15*f)*s,(y+9*f)*s,10*f*s,cloud);
                q.rect(R(x-15*f,y+5*f,30*f,14*f),3*s,cloud);
                if(code>=95) {
                    auto bolt=color(0xffba35);
                    q.line((x+2*f)*s,(y+13*f)*s,(x-5*f)*s,(y+23*f)*s,bolt,4*f*s);
                    q.line((x-6*f)*s,(y+23*f)*s,(x+6*f)*s,(y+23*f)*s,bolt,4*f*s);
                    q.line((x+5*f)*s,(y+23*f)*s,(x-2*f)*s,(y+34*f)*s,bolt,4*f*s);
                } else if((code>=71 && code<=77) || code==85 || code==86) {
                    for(int n=-1;n<=1;++n) q.disk((x+n*11*f)*s,(y+(n?25:30)*f)*s,2.8f*f*s,cloud);
                } else if(code>=51) for(int n=-1;n<=1;++n)
                    q.line((x+n*11*f)*s,(y+22*f)*s,(x+(n*11-3)*f)*s,(y+28*f)*s,accent,2.6f*f*s);
            }
            label(std::to_wstring(weather_.temperature)+L"°",R(14,wide?37.f:40.f,wide?width-152:88,57),wide?45.f:34.f,ink(),DWRITE_FONT_WEIGHT_REGULAR,wide?left:TextAlign::Center);
            label(board::condition(code),R(12,wide?94.f:100.f,width-24,26),wide?14:11.6f,ink(),normal,wide?left:TextAlign::Center);
        } else {
            auto status=!options_.useWeather()?L"Настроить погоду":
                weather_.state==board::Weather::Loading?L"Обновление…":
                weather_.state==board::Weather::UnknownCity?L"Проверьте город":L"Нет данных";
            q.disk(mid*s,64*s,17*s,color(0xf8bb46));
            q.rect(R(mid-23,64,46,16),8*s,color(inverted?0xdcecff:0x99afd1));
            label(lang::tr(status),R(7,93,width-14,26),13,ink(),bold);
        }
        label(L"Open-Meteo",R(15,129,width-30,21),11,ink(.71f),normal,wide?left:TextAlign::Center);
    }
}
} // namespace tahoe
