#pragma once
#include "ui/MissionControl.h"
#include "ui/AppExpose.h"
#include "render/Snapshot.h"
#include "platform/WindowCapture.h"
#include "platform/WindowTracker.h"
#include "platform/MissionPlacement.h"

namespace tahoe {
struct MissionTestPeer {
    using V=MissionControl;
    using S=overview::Source;
    using B=overview::Button;
    using Z=overview::Zone;
    using L=overview::Layout;
    using Key=overview::Key;
    static void geometry() {
        auto contains=[](RectF r,RectF a) {
            return a.x>=r.x-.05f && a.y>=r.y-.05f && a.right()<r.right()+.05f && a.bottom()<r.bottom()+.05f &&
                   a.w>0 && a.h>0 && std::isfinite(a.x+a.y+a.w+a.h);
        };
        auto overlap=[](RectF a,RectF b){
            return a.right()>b.x+.05f && a.x<b.right()-.05f && a.bottom()>b.y+.05f && a.y<b.bottom()-.05f;
        };
        int layouts=0;
        for(auto sz:{SIZE{360,220},SIZE{640,480},SIZE{1024,600},SIZE{1280,720},SIZE{1366,768},SIZE{1440,900},SIZE{900,1600},
                     SIZE{1920,1080},SIZE{2160,3840},SIZE{3840,2160},SIZE{5120,1440},SIZE{7680,4320}})
        for(float scale:{.8f,1.f,1.25f,1.5f,1.75f,2.f,2.25f,3.f})
        for(int count:{0,1,2,3,4,5,6,7,8,9,10,11,12,13,14,15,16,17,34,125,425})
        for(int page:{-1,1,999}) for(int flags:{0,1,2,3}) {
            ++layouts;
            auto a=overview::arrange(float(sz.cx),float(sz.cy),scale,count,page,flags==1?1:flags==2?2:12,flags&1,flags&2);
            RectF whole{0,0,float(sz.cx),float(sz.cy)};
            check(contains(whole,a.content) && contains(whole,a.top) && contains(whole,a.header) && contains(whole,a.footer),"MC geometry");
            check(a.capacity<=15 && a.capacity>=1 && a.page<a.pages && a.page>=0 && a.start==a.page*a.capacity &&
                  int(a.cells.size())==std::min(count-a.start,a.capacity),"MC bounded pagination");
            bool buttons=true,cards=true;
            for(size_t i=0;i<a.buttons.size();++i) {
                auto r=a.buttons[i].box;
                buttons&=contains(whole,r) && !overlap(r,a.content);
                for(size_t j=0;j<i;++j) buttons&=!overlap(a.buttons[j].box,r);
            }
            check(buttons,"MC no overlapping search, screens, desktops or page controls");
            for(int i=0;i<int(a.cells.size());++i) {
                const auto& c=a.cells[i];
                cards&=contains(a.content,c.panel) && contains(c.panel,c.preview) && contains(c.panel,c.label) &&
                       contains(c.panel,c.close) && !overlap(c.close,c.label) && !overlap(c.close,c.preview) && !overlap(c.label,c.preview);
                for(int j=0;j<i;++j) cards&=!overlap(c.panel,a.cells[j].panel);
                for(auto ratio:{.15f,1.f,1.7f,3.9f,13.f}) cards&=contains(c.preview,overview::fit(c.preview,ratio));
                for(auto dir:{POINT{-1,0},POINT{1,0},POINT{0,-1},POINT{0,1}}) {
                    int next=overview::neighbor(a,i,dir.x,dir.y);
                    cards&=next>=0 && next<int(a.cells.size());
                }
            }
            check(cards,"MC disjoint tiles, previews, titles, close buttons and neighbors");
        }
        for(int w:{701,1537,1920,3441}) for(int h:{691,1080,1573}) {
            RECT r{-2111,-121,-2111+w,-121+h};
            auto a=overview::tile(r,Z::TopLeft),b=overview::tile(r,Z::TopRight),
                 c=overview::tile(r,Z::BottomLeft),d=overview::tile(r,Z::BottomRight);
            check(a.left==r.left && a.top==r.top && a.bottom==c.top && a.right==b.left && b.bottom==d.top &&
                  b.right==r.right && c.bottom==r.bottom && d.bottom==r.bottom && c.right==d.left,"MC no gaps at negative origin");
            for(auto z:{Z::Left,Z::Right,Z::TopLeft,Z::TopRight,Z::BottomLeft,Z::BottomRight}) {
                auto tile=overview::tile(r,z);
                POINT pt{tile.left==r.left?r.left+1:r.right-1,z==Z::Left||z==Z::Right?r.top+h/2:tile.top==r.top?r.top+1:r.bottom-1};
                check(overview::dropZone(pt,r,false)==z && overview::dropZone(pt,r,true)==z,"MC drop edge maps correctly");
            }
            check(overview::dropZone({r.left+w/2,r.top+h/2},r,false)==Z::None &&
                  overview::dropZone({r.left+w/2,r.top+h/2},r,true)==Z::Screen &&
                  overview::dropZone({r.left+w/2,r.top},r,true)==Z::Fill &&
                  overview::dropZone({r.right,r.top},r,true)==Z::None,"MC center, top, outside");
        }
        double last=0;
        for(int i=0;i<=1000;++i) {
            auto x=overview::smooth(i/1000.);
            check(x+1e-5>=last && x>=0 && x<1.00001,"MC monotone easing");last=x;
        }
        std::printf("MISSION LAYOUT OK %d grids, no overlaps, negative origins, odd-pixel splits\n",layouts);
        std::fflush(stdout);
    }
    static void shot(V& v,int idx,Device& dev,const std::wstring& name) {
        auto& p=*v.pages_[idx];
        auto r=v.monitors_[p.screen].rect;
        auto d=dev.d2d.Get();
        ComPtr<ID2D1Bitmap1> target;
        auto props=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED));
        check(SUCCEEDED(d->CreateBitmap({UINT(r.right-r.left),UINT(r.bottom-r.top)},nullptr,0,props,&target)),"MC D2D fixture");
        d->SetTarget(target.Get());d->BeginDraw();
        v.paint(p,d,1,true);
        auto hr=d->EndDraw();
        d->SetTarget(nullptr);
        ComPtr<IDXGISurface> surface;
        ComPtr<ID3D11Texture2D> tex;
        check(SUCCEEDED(hr) && SUCCEEDED(target->GetSurface(&surface)) && SUCCEEDED(surface.As(&tex)) &&
              saveTexturePng(dev,tex.Get(),testData+L"\\"+name+L".png"),"MC fallback tiles render");
    }
    static void frame(V& v,int n=23) {
        v.render();
        for(int i=0;i<n;++i) {pump();v.tick(1./60);v.render();}
    }
    static POINT middle(V& v,int slot,RectF b) {
        RECT r=v.monitors_[v.pages_[slot]->screen].rect;
        return {r.left+std::lround(b.cx()),r.top+std::lround(b.cy())};
    }
    static POINT button(V& v,int slot,B act,int index=-1) {
        for(auto& b:v.pages_[slot]->layout.buttons)
            if(b.button==act && b.index==index) return middle(v,slot,b.box);
        check(false,"MC button missing");return {};
    }
    static void click(V& v,POINT pt) {
        v.pointer(WM_MOUSEMOVE,pt);
        v.pointer(WM_LBUTTONDOWN,pt);
        v.pointer(WM_LBUTTONUP,pt);
    }
    static MonitorInfo monitor(LONG x,LONG y,int w,int h,float scale) {
        MonitorInfo m;
        m.rect={x,y,x+w,y+h};m.work={x+5,y+38,x+w-6,y+h-36};
        m.scale=scale;m.dpi=std::lround(scale*96);m.device=std::to_wstring(x);
        return m;
    }
    static void placementTest() {
        // Owned transparent no-activation window, deliberately invisible even on first placement.
        auto m=primaryDisplay(enumerateMonitors());
        auto r=m.work;
        check(!IsRectEmpty(&r) && m.handle,"MC current work area");
        auto h=CreateWindowExW(WS_EX_LAYERED|WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_TRANSPARENT,
            L"TahoeShell.LocalMotionQA",L"Mission private placement",WS_POPUP,r.left+35,r.top+40,357,281,
            nullptr,nullptr,GetModuleHandleW(nullptr),nullptr);
        check(h && SetLayeredWindowAttributes(h,0,0,LWA_ALPHA),"MC invisible test surface");
        BOOL noAnimation=TRUE;
        DwmSetWindowAttribute(h,DWMWA_TRANSITIONS_FORCEDISABLED,&noAnimation,sizeof(noAnimation));
        SetWindowPos(h,HWND_BOTTOM,0,0,0,0,SWP_SHOWWINDOW|SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE);
        WINDOWPLACEMENT origin{sizeof(origin)};
        RECT previous{},now{};
        check(GetWindowPlacement(h,&origin) && GetWindowRect(h,&previous) && !IsRectEmpty(&previous),"MC actual placement snapshot");
        for(auto z:{Z::TopLeft,Z::TopRight,Z::Left,Z::Right,Z::BottomLeft,Z::BottomRight,Z::Fill}) {
            auto rect=overview::tile(r,z);
            check(placement::tileWindow(h,m,z,origin) && GetWindowRect(h,&now) && EqualRect(&rect,&now),"MC real tile");
            check(placement::restoreWindow(h,origin) && GetWindowRect(h,&now) && EqualRect(&previous,&now),"MC real exact undo");
        }
        check(!placement::tileWindow(h,m,Z::None,origin) && !placement::restoreWindow(h,{}) &&
              GetWindowRect(h,&now) && EqualRect(&previous,&now),"MC invalid placement does nothing");
        DestroyWindow(h);
        check(!placement::tileWindow(h,m,Z::Left,origin) && !placement::restoreWindow(h,origin),"MC destroyed handle");
    }
    using SampleView=ComPtr<ID2D1HwndRenderTarget>;
    static void style(Device& dev,HWND h,SampleView& target,int index,bool update=false) {
        RECT r{};GetClientRect(h,&r);
        auto w=float(r.right),height=float(r.bottom);
        if(!target) {
            auto props=D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_IGNORE),96,96);
            auto desc=D2D1::HwndRenderTargetProperties(h,D2D1::SizeU(r.right,r.bottom),D2D1_PRESENT_OPTIONS_IMMEDIATELY);
            check(SUCCEEDED(dev.d2dFactory->CreateHwndRenderTarget(props,desc,&target)),"MC private sample canvas");
        }
        constexpr UINT32 colors[]={0x1c62b7,0x278f9a,0x765ebb,0xc92814,0xb46048,0x266a5b,0x3f74a8,0x95507d};
        const auto shade=update?0xda5315u:colors[index%8];
        ComPtr<ID2D1SolidColorBrush> brush;
        check(SUCCEEDED(target->CreateSolidColorBrush(D2D1::ColorF(shade),&brush)),"MC private sample brush");
        target->BeginDraw();
        target->Clear(D2D1::ColorF(shade));
        auto box=[&](float x,float y,float width,float size,float a,float radius=6.f) {
            brush->SetColor(D2D1::ColorF(0xffffff,a));
            target->FillRoundedRectangle(D2D1::RoundedRect({x,y,x+width,y+size},radius,radius),brush.Get());
        };
        box(0,0,w,46,.93f,0);box(0,45,135,height-45,.14f,0);
        for(int i=0;i<6;++i) {
            box(15.f,64.f+31*i,14,14,.8f,4);
            box(38.f,66.f+31*i,float(45+(2*i%3)*15),9,.56f);
        }
        box(156.f,68.f,135,18,.93f);
        box(156.f,102.f,w-206,8,.57f);box(156.f,119.f,w-246,8,.57f);
        box(156.f,136.f,w-276,8,.57f);
        box(156.f,179.f,105,30,.85f,14);
        brush->SetColor(D2D1::ColorF(shade,.35f));
        target->FillRoundedRectangle(D2D1::RoundedRect({17,15,w-18,31},8,8),brush.Get());
        check(SUCCEEDED(target->EndDraw()),"MC private sample frame");
    }
    static bool liveShot(V& v,Device& dev,std::vector<SampleView>& views,const std::wstring& name) {
        const auto& p=*v.pages_[0];
        const auto h=p.hwnd;
        DWORD pid=0;
        check(GetWindowThreadProcessId(h,&pid) && pid==GetCurrentProcessId() && v.test_ && !p.thumbs.empty(),"MC only private thumbnail test windows");
        auto sink=CreateWindowExW(0,L"STATIC",L"Private thumbnail sink",0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);
        check(sink!=nullptr,"MC WGC sink");
        WindowCaptures wc;
        wc.init(dev,sink,9904);
        wc.want(h,16);wc.prune({h});
        auto start=Clock::now();
        bool saved=false,second=false;
        const auto& tile=p.thumbs.at(100)->last;
        LONG x=tile.left+(tile.right-tile.left)*3/4,y=tile.top+(tile.bottom-tile.top)*3/4;
        std::vector<uint8_t> pixel;
        bool logged=false;
        auto first=v.windows_[0].hwnd;
        for(size_t i=0;i<views.size();++i) style(dev,v.windows_[i].hwnd,views[i],int(i));
        while(!second && ms(start)<2800) {
            wc.service();v.invalidate();v.render();pump();DwmFlush();
            if(wc.fetchAll()) wc.clearDirty();
            auto c=wc.get(h);
            if(c && c->texture() && c->frameCount() && ms(start)>145) {
                if(!logged && ms(start)>640) {
                    saveTexturePng(dev,c->texture(),testData+L"\\mission-diagnostics.png");
                    logged=true;
                    style(dev,first,views[0],0,saved);
                }
                if(!textureGrid(dev,c->texture(),{x-3,y-3,x+3,y+3},1,1,pixel)) continue;
                if(!saved && pixel[0]>pixel[2]+80 && pixel[1]>60) {
                    saved=saveTexturePng(dev,c->texture(),testData+L"\\"+name+L".png");
                    if(saved) style(dev,first,views[0],0,true);
                } else if(saved && pixel[2]>pixel[0]+80) second=true;
            }
            Sleep(6);
        }
        wc.stopAll();DestroyWindow(sink);pump();
        if(!second && !pixel.empty()) std::printf("MC last BGR %u %u %u first=%d\n",pixel[0],pixel[1],pixel[2],int(saved));
        return saved && second;
    }
    static void run(Device& dev,Config& cfg) {
        auto initial=countChecks;
        geometry();placementTest();
        lang::force("ru");design().init(&dev,&cfg);
        auto& prefs=const_cast<Theme::Mission&>(cfg.theme().mission);
        const auto old=prefs;
        prefs={};
        const auto x=GetSystemMetrics(SM_XVIRTUALSCREEN)-9100;
        auto one=monitor(x,0,1280,800,1),two=monitor(x+1280,-360,900,1440,1.75f);
        std::vector<MonitorInfo> monitors{one,two};
        std::vector<S> list;
        std::vector<HWND> handles;
        std::vector<SampleView> views(8);
        const std::wstring names[]={L"Проводник",L"Браузер",L"Редактор",L"Почта",L"Календарь",L"Заметки",L"Проводник",L"Музыка"};
        const std::wstring titles[]={L"Фотографии поездки",L"Документация по Windows",L"Дизайн — новый проект",L"Скрытое письмо",
                                     L"Планы на неделю",L"Наброски и идеи",L"Моя папка с документами",L"Плейлист"};
        for(int i=0;i<8;++i) {
            auto w=specimen(480+(i%4)*66,310+(i%3)*38);
            handles.push_back(w);
            S s;s.hwnd=w;s.pid=GetCurrentProcessId();s.id=100+i;s.screen=i>=6;
            s.app=names[i];s.title=titles[i];s.active=i==1;s.minimized=i==4;s.hidden=i==3;
            s.group=s.app;s.closable=i!=4;s.movable=i!=4;
            list.push_back(s);
            SetWindowLongPtrW(w,GWL_EXSTYLE,GetWindowLongPtrW(w,GWL_EXSTYLE)|WS_EX_LAYERED);
            check(SetLayeredWindowAttributes(w,0,255,LWA_ALPHA)!=FALSE,"MC redirected test client");
            SetWindowTextW(w,titles[i].c_str());
            style(dev,w,views[i],i);
        }
        list[5].group=list[0].group;list[5].app=list[0].app;
        DwmFlush();
        const auto base=list;
        V v;
        v.test_=true;
        V::Env env;
        env.dev=&dev;env.cfg=&cfg;
        int refreshes=0,opens=0,invalidations=0;
        std::vector<V::Command> calls;
        bool interrupted=false;
        env.list=[&] {++refreshes;if(interrupted) v.reset();return list;};
        env.perform=[&](const V::Command& cmd) {
            calls.push_back(cmd);
            return true;
        };
        env.available=[](B){return true;};
        env.request=[&]{++invalidations;};
        env.onOpen=[&](bool opened){opens+=opened?1:-1;};
        v.init(env);
        auto open=[&] {
            check(v.open(monitors,0,nullptr) && !v.open(monitors,0,nullptr),"MC open once");
            frame(v);
            check(v.open_ && opens==1 && v.shown_ && v.t_==1 && !v.closing_ && !v.dirty_,"MC shown at rest");
            for(auto& page:v.pages_) {
                RECT r{};
                check(page->target && page->opacity==255 && GetWindowRect(page->hwnd,&r) &&
                  r.right<GetSystemMetrics(SM_XVIRTUALSCREEN) && (GetWindowLongW(page->hwnd,GWL_EXSTYLE)&WS_EX_NOACTIVATE),
                  "MC isolated offscreen without focus");
            }
        };
        auto closed=[&] {
            check(!v.isOpen() && !opens && v.pages_.empty() && v.windows_.empty() && v.monitors_.empty() &&
                  v.status_.empty() && !v.dirty_ && v.filter_.query.empty(),"MC no pages, thumbs or queries retained");
        };
        auto pt=[&](int slot,int i,bool close=false) {
            auto& c=v.pages_[slot]->layout.cells.at(i);
            return middle(v,slot,close?c.close:c.preview);
        };
        prefs.enabled=false;
        check(!v.open(monitors,1,nullptr),"MC disabled");
        prefs.enabled=true;
        check(!v.open({},1,nullptr) && !v.open({one,monitor(x,12,11,44,1)},0,nullptr) && v.pages_.empty(),"MC partial window allocation rollback");
        open();
        check(v.pages_.size()==2 && v.pages_[0]->groups.size()==6 && v.pages_[1]->groups.size()==2 &&
              v.selection_.id==101 && !v.tick(.05),"MC monitors and no continuous redraw after animation");
        auto& a=*v.pages_[0];auto& b=*v.pages_[1];
        check(a.thumbs.size()==5 && b.thumbs.size()==2 && !a.thumbs.contains(103),"MC visible DWM thumbnails without hidden content");
        for(auto& [id,live]:a.thumbs)
            check(!IsRectEmpty(&live->last) && live->alpha==255 && live->natural.cx>300 && live->natural.cy>200,"MC DWM natural size and opacity");
        shot(v,0,dev,L"mission-grid");shot(v,1,dev,L"mission-portrait");
        const bool wgc=liveShot(v,dev,views,L"mission-live");
        check(wgc,"MC capture only owned test overview");
        const int loads=refreshes,requests=invalidations;
        for(int i=0;i<10000;++i) v.changed();
        check(invalidations==requests+1,"MC burst wakes UI only once");
        frame(v);
        check(refreshes==loads+1,"MC burst folded into one rescan");
        const int idle=invalidations;
        for(int i=0;i<1200;++i) check(!v.tick(.016),"MC stays still");
        check(invalidations==idle,"MC no work when idle");
        v.key(VK_RIGHT,true,false,false);
        check(v.selection_.id==106 && calls.empty(),"MC keyboard changes display without moving");
        click(v,button(v,0,B::Screen,0));
        click(v,button(v,0,B::Apps));
        check(v.filter_.grouped && a.groups.size()==5 && b.groups.size()==2 && a.groups[0].indices.size()==2,
              "MC group within each monitor only");
        v.select(0,0);
        v.key('W',true,false,false);
        check(calls.empty() && !v.canClose(v.selection_),"MC no closing entire group");
        frame(v);shot(v,0,dev,L"mission-groups");
        v.key(VK_RETURN,false,false,false);
        check(!v.filter_.application.empty() && a.groups.size()==2 && b.groups.size()==1 && v.selection_.id==100,"MC open group by keyboard");
        v.key(VK_ESCAPE,false,false,false);
        check(v.filter_.application.empty() && v.filter_.grouped && a.groups.size()==5,"MC Esc from group");
        click(v,button(v,0,B::All));
        for(auto c:std::wstring(L"СКРЫТОЕ")) v.type(c);
        check(a.groups.empty() && b.groups.empty() && v.selection_.id==0,"MC hidden title excluded from search");
        click(v,button(v,0,B::Clear));
        v.type(0xd83d);v.type(0xde80);v.key(VK_BACK,false,false,false);
        check(v.filter_.query.empty(),"MC Unicode Backspace");
        for(auto c:std::wstring(L"дизайн")) v.type(c);
        check(a.groups.size()==1 && a.thumbs.size()==1 && b.groups.empty() && b.thumbs.empty() &&
              v.selection_.id==102,"MC search titles and release thumbnails");
        frame(v);shot(v,0,dev,L"mission-search");
        v.key(VK_ESCAPE,false,false,false);
        auto source=pt(0,0);
        auto target=POINT{two.rect.right-5,two.rect.top+12};
        v.pointer(WM_LBUTTONDOWN,source);v.pointer(WM_MOUSEMOVE,target);
        frame(v,2);
        check(v.drag_.id==100 && v.drag_.target==1 && v.drag_.zone==Z::TopRight && a.thumbs[100]->alpha==0,"MC drag negative display");
        shot(v,1,dev,L"mission-placement");
        v.pointer(WM_LBUTTONUP,target);
        check(calls.size()==1 && calls.back().action==B::Screen && calls.back().source.id==100 && calls.back().screen==1 &&
              calls.back().zone==Z::TopRight && !v.drag_.id,"MC drop exactly once");
        frame(v,10);
        check(a.thumbs[100]->alpha==255,"MC previews restored after drag");
        check(!v.tick(.016) && !v.status_.empty(),"MC no busy loop during status");
        SendMessageW(a.hwnd,WM_TIMER,1,0);
        check(v.status_.empty(),"MC expire static hint");
        v.key('Z',true,false,false);
        click(v,button(v,1,B::Store));click(v,button(v,0,B::Recall));
        check(calls.size()==4 && calls[1].action==B::Undo && calls[2].action==B::Store && calls[3].action==B::Recall,"MC undo, save and restore dispatch");
        v.pointer(WM_LBUTTONDOWN,source);v.pointer(WM_MOUSEMOVE,target);
        v.key(VK_ESCAPE,false,false,false);v.pointer(WM_LBUTTONUP,target);
        check(calls.size()==4 && !v.drag_.id && !v.pressed_.id,"MC Escape cancels drag");
        v.pointer(WM_LBUTTONDOWN,source);
        std::swap(list[0],list[1]);v.changed();frame(v);
        v.pointer(WM_LBUTTONUP,source);
        check(calls.size()==4 && !v.closing_ && !v.pressed_.id,"MC resort between down and up cancels");
        list=base;v.changed();frame(v);
        click(v,pt(0,0,true));
        check(calls.size()==5 && calls.back().action==B::Close && calls.back().source.id==100,"MC close correct target");
        list.erase(list.begin());v.rebuild(false,true);
        click(v,pt(0,0,true));
        check(calls.size()==5 && !v.closing_,"MC second click cannot close replacement window");
        v.closeAfter_=0;
        v.select(0,3);v.key('W',true,false,false);
        check(calls.size()==5 && !v.canClose(v.selection_),"MC permission-aware keyboard");
        list=base;
        for(int i=0;i<41;++i) {
            auto sample=list[0];sample.id=200+i;sample.title+=std::to_wstring(i);sample.hwnd=nullptr;
            list.push_back(sample);
        }
        v.rebuild(false,true);frame(v,2);
        check(a.layout.pages>1 && a.layout.page==0,"MC paged large set");
        shot(v,0,dev,L"mission-pages");
        v.pointer(WM_MOUSEWHEEL,source,-80);check(a.layout.page==0,"MC fine wheel");
        v.pointer(WM_MOUSEWHEEL,source,-40);check(a.layout.page==1 && a.thumbs.empty(),"MC paged release");
        v.key(VK_PRIOR,false,false,false);
        check(a.layout.page==0 && a.thumbs.size()==5,"MC previous page restores thumbs");
        v.key(VK_TAB,false,false,false);v.key(VK_TAB,false,true,false);
        check(v.selection_.display==0 && v.selection_.index==int(a.layout.cells.size())-1,"MC page round trip");
        list=base;v.rebuild(false,true);
        auto oldH=a.hwnd;
        click(v,pt(1,1));frame(v);
        check(calls.size()==6 && calls.back().action==B::Card && calls.back().source.id==107 && !IsWindow(oldH),
              "MC activation after teardown only");
        closed();
        prefs.previews=false;prefs.close=false;prefs.minimized=false;prefs.allScreens=false;
        open();
        check(v.pages_.size()==1 && v.pages_[0]->groups.size()==7 && v.pages_[0]->thumbs.empty() && !v.canClose(v.selection_),
              "MC no thumbnails, no close, no minimized and one overview");
        v.key(VK_RIGHT,true,false,false);
        check(calls.size()==6,"MC unified arrow never moves windows");
        v.key('2',true,false,false);
        check(calls.size()==7 && calls.back().source.id==101 && calls.back().zone==Z::Screen && calls.back().screen==1,
              "MC explicit Ctrl+2 moves");
        lang::force("en");v.notice_=0;v.status_.clear();frame(v,1);shot(v,0,dev,L"mission-unified");lang::force("ru");
        prefs.allScreens=true;
        v.refreshPreferences();closed();
        prefs={};
        list[0].pid+=1;
        open();
        check(!v.pages_[0]->thumbs.contains(100),"MC mismatched owner denied");
        interrupted=true;v.changed();frame(v);closed();interrupted=false;
        list=base;
        for(auto b:{B::Desktop,B::Previous,B::Next,B::NewDesktop}) {
            open();
            size_t n=calls.size();
            click(v,button(v,0,b));
            check(v.closing_ && n==calls.size(),"MC don't switch desktops during overlay");
            frame(v);closed();
            check(calls.size()==n+1 && calls.back().action==b,"MC intercepted desktop action without sending shortcuts");
        }
        list.clear();open();shot(v,0,dev,L"mission-empty");v.cancel();frame(v);closed();list=base;
        std::array<DWORD,3> before{},after{};
        auto resources=[&] {
            dev.flushCommit();dev.ctx->Flush();DwmFlush();pump();
            DWORD h=0;
            GetProcessHandleCount(GetCurrentProcess(),&h);
            return std::array<DWORD,3>{h,GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS),GetGuiResources(GetCurrentProcess(),GR_USEROBJECTS)};
        };
        monitors={monitor(x,0,820,532,1)};
        for(int cycle=0;cycle<22;++cycle) {
            open();v.reset();closed();
            if(cycle==4) before=resources();
        }
        after=resources();
        std::printf("MISSION resources handles/GDI/USER %lu/%lu/%lu -> %lu/%lu/%lu\n",before[0],before[1],before[2],after[0],after[1],after[2]);
        check(after[0]<=before[0]+24 && after[1]<=before[1]+2 && after[2]<=before[2]+2,"MC release after 22 reopenings");
        AppExpose ex;
        ex.testMode_=true;
        ex.init({&dev,&cfg});
        check(!ex.open({nullptr},{},one,{},nullptr,nullptr) && !ex.surface_.hwnd(),"App Expose allocation rollback");
        for(int i=0;i<8;++i) {
            check(ex.open({handles[0],handles[1]},{},one,{},nullptr,nullptr),"App Expose reopen");
            for(int k=0;k<52;++k) {ex.tick(1./60.);ex.render();pump();}
            check(ex.isOpen() && ex.surface_.hwnd(),"App Expose ready");
            if(i%2) {ex.cancel();for(int k=0;k<50;++k) {ex.tick(1./60.);ex.render();pump();}}
            else ex.reset();
            check(!ex.isOpen() && !ex.surface_.hwnd() && !ex.background_ && ex.items_.empty(),"App Expose releases backing store after exit");
        }
        ex.destroy();
        views.clear();
        for(auto h:handles) DestroyWindow(h);
        prefs=old;pump();
        std::printf("MISSION OK %d checks, DWM/WGC, mixed scales, search, groups, pages, placements, close safety, 22+8 cycles\n",countChecks-initial);
        std::fflush(stdout);
    }
};
} // namespace tahoe
