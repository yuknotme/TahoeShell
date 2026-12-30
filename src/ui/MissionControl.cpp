#include "ui/MissionControl.h"
#include "core/Lang.h"
#include "core/CloseMotion.h"
#include "platform/Launcher.h"
#include "platform/CaptureVisibility.h"
#include <windowsx.h>

namespace tahoe {
namespace {
constexpr auto cls=L"TahoeShell.Overview";
float spanX(const RECT& r){return float(r.right-r.left);}
float spanY(const RECT& r){return float(r.bottom-r.top);}
bool cardAction(overview::Button b){return b==overview::Button::Card || b==overview::Button::Close;}
}
LRESULT CALLBACK MissionControl::windowProc(HWND h,UINT msg,WPARAM wp,LPARAM lp) {
    auto* p=reinterpret_cast<Page*>(GetWindowLongPtrW(h,GWLP_USERDATA));
    if(msg==WM_NCCREATE) {
        p=static_cast<Page*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        if(!p) return FALSE;
        p->hwnd=h;
        SetWindowLongPtrW(h,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(p));
    }
    if(!p) return DefWindowProcW(h,msg,wp,lp);
    if(msg==WM_NCDESTROY) {
        SetWindowLongPtrW(h,GWLP_USERDATA,0);p->hwnd=nullptr;
        return DefWindowProcW(h,msg,wp,lp);
    }
    return p->owner->message(*p,msg,wp,lp);
}
bool MissionControl::canvas(Page& p) {
    p.icons.clear();p.brush.Reset();p.target.Reset();
    const auto r=monitors_[p.screen].rect;
    auto props=D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_IGNORE),96,96);
    auto hwnd=D2D1::HwndRenderTargetProperties(p.hwnd,D2D1::SizeU(r.right-r.left,r.bottom-r.top),D2D1_PRESENT_OPTIONS_IMMEDIATELY);
    if(FAILED(env_.dev->d2dFactory->CreateHwndRenderTarget(props,hwnd,&p.target))) return false;
    return SUCCEEDED(p.target->CreateSolidColorBrush(D2D1::ColorF(0xffffff),&p.brush));
}
bool MissionControl::create(Page& p) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc=windowProc;
    wc.hInstance=GetModuleHandleW(nullptr);
    wc.lpszClassName=cls;
    wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
    if(!RegisterClassExW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return false;
    const auto r=monitors_[p.screen].rect;
    const DWORD ex=WS_EX_TOOLWINDOW|WS_EX_LAYERED|(test_?WS_EX_NOACTIVATE:WS_EX_TOPMOST);
    const auto h=CreateWindowExW(ex,cls,L"TahoeShell Mission Control",WS_POPUP,r.left,r.top,r.right-r.left,r.bottom-r.top,
                                 nullptr,nullptr,wc.hInstance,&p);
    if(!h) return false;
    BOOL disable=TRUE;
    DwmSetWindowAttribute(h,DWMWA_TRANSITIONS_FORCEDISABLED,&disable,sizeof(disable));
    if(!test_) capture::protect(h);
    if(!SetLayeredWindowAttributes(h,0,0,LWA_ALPHA)) return false;
    return canvas(p);
}
bool MissionControl::owns(HWND h) const {
    return h && std::any_of(pages_.begin(),pages_.end(),[&](const auto& p){return p->hwnd==h;});
}
void MissionControl::invalidate(int slot) {
    if(!open_) return;
    for(auto& p:pages_) if(slot<0 || p->slot==slot) p->dirty=true;
    const bool first=!dirty_;dirty_=true;
    if(first && env_.request) env_.request();
}
bool MissionControl::open(std::vector<MonitorInfo> screens,int active,HWND previous) {
    if(open_ || rebuilding_ || !env_.dev || env_.dev->lost || !env_.cfg || !env_.list || screens.empty() || screens.size()>32) return false;
    preferences_=env_.cfg->theme().mission;
    if(!preferences_.enabled) return false;
    active=std::clamp(active,0,int(screens.size())-1);
    filter_={preferences_.group,preferences_.minimized,!preferences_.allScreens};
    monitors_=std::move(screens);
    previous_=previous;previousPid_=0;
    if(previous_) GetWindowThreadProcessId(previous_,&previousPid_);
    for(int i=0;i<int(monitors_.size());++i) {
        if(filter_.unified && i!=active) continue;
        const auto& r=monitors_[i].rect;
        if(spanX(r)<180 || spanY(r)<144 || spanX(r)>16384 || spanY(r)>16384) {release();return false;}
        auto& p=*pages_.emplace_back(std::make_unique<Page>());
        p.owner=this;p.slot=int(pages_.size())-1;p.screen=i;
        if(!create(p)) {release();return false;}
    }
    focus_=filter_.unified?0:active;
    animate_=windowMotionAllowed(env_.cfg->motion().windowTransition.respectWindows);
    shown_=closing_=dirty_=searchFocus_=restore_=false;
    t_=animate_?0.:1.;wheel_=0;notice_=refresh_=focusTime_=0;
    open_=true;
    rebuild(false,true);
    if(!open_) return false;
    if(env_.onOpen) env_.onOpen(true);
    return open_;
}
void MissionControl::release() {
    open_=dirty_=shown_=closing_=refreshPending_=false;
    if(owns(GetCapture())) ReleaseCapture();
    for(auto& ptr:pages_) {
        auto& p=*ptr;
        p.thumbs.clear();p.brush.Reset();p.target.Reset();
        if(p.hwnd) {KillTimer(p.hwnd,1);ShowWindow(p.hwnd,SW_HIDE);DestroyWindow(p.hwnd);}
    }
    pages_.clear();monitors_.clear();windows_.clear();
    selection_=hover_=pressed_={};drag_={};filter_={};
    pending_={};status_.clear();previous_=nullptr;previousPid_=0;
    lastPoint_={LONG_MIN,LONG_MIN};
}
void MissionControl::reset() {
    if(!open_) return;
    release();
    if(env_.onOpen) env_.onOpen(false);
}
void MissionControl::end() {
    const auto requested=std::move(pending_);
    DWORD pid=0;
    const bool back=restore_ && !test_ && owns(GetForegroundWindow()) && previous_ && previousPid_ &&
        GetWindowThreadProcessId(previous_,&pid) && pid==previousPid_ && IsWindowVisible(previous_) && !IsIconic(previous_);
    const auto previous=previous_;
    reset();
    if(requested.action!=Button::None) {
        if(env_.perform) env_.perform(requested);
    } else if(back) activateWindowNow(previous);
}
void MissionControl::closeWith(Command command,bool restore) {
    if(!open_ || closing_) return;
    closing_=true;restore_=restore;pending_=std::move(command);
    clearDrag();
    invalidate();
}
void MissionControl::cancel(bool restore){closeWith({},restore);}
void MissionControl::changed() {
    if(!open_ || closing_) return;
    if(refreshPending_) return;
    refresh_=.07;
    refreshPending_=true;
    if(env_.request) env_.request();
}
void MissionControl::refreshPreferences() {
    if(!open_) return;
    if(!(preferences_==env_.cfg->theme().mission)) {reset();return;}
    for(auto& p:pages_) p->text.clear();
    rebuild(true,true);
}
const MissionControl::Source* MissionControl::find(Key key) const {
    if(key) for(auto& w:windows_) if(w.id==key) return &w;
    return nullptr;
}
void MissionControl::relayout(Page& p,int page) {
    const auto& m=monitors_[p.screen];
    p.layout=overview::arrange(spanX(m.rect),spanY(m.rect),env_.cfg->scaleFor(m.scale),
        int(p.groups.size()),page,int(monitors_.size()),!filter_.application.empty(),!filter_.query.empty());
    p.text.clear();
    if(env_.icons) {
        std::unordered_map<std::wstring,Icon> icons;
        for(int i=0;i<int(p.layout.cells.size());++i) {
            const auto& key=windows_[p.groups[p.layout.start+i].indices.front()].icon;
            if(key.empty() || icons.contains(key)) continue;
            auto prev=p.icons.find(key);
            if(prev!=p.icons.end()) icons.emplace(key,std::move(prev->second));
            else icons[key].request=env_.icons->request(key,96);
        }
        p.icons=std::move(icons);
    }
    refreshThumbs(p);
    invalidate(p.slot);
}
void MissionControl::rebuild(bool keep,bool reload) {
    if(!open_ || rebuilding_ || closing_) return;
    rebuilding_=true;
    if(reload) {
        refreshPending_=false;
        auto fresh=env_.list();
        // The desktop manager can dispatch session or display changes while we wait.
        if(!open_ || closing_) {rebuilding_=false;return;}
        windows_=std::move(fresh);
    }
    if(!filter_.application.empty() && std::none_of(windows_.begin(),windows_.end(),[&](auto& w){return w.group==filter_.application;}))
        filter_.application.clear();
    Key chosen=keep?selection_.id:0;
    if(!chosen) for(auto& s:windows_) if(s.active) {chosen=s.id;break;}
    hover_={};
    for(auto& ptr:pages_) {
        auto& p=*ptr;
        p.groups=overview::collect(windows_,filter_,p.screen);
        relayout(p,keep?p.layout.page:0);
    }
    syncSelection(chosen);
    if(pressed_.id && (!find(pressed_.id) || (!drag_.id && cellAt(pressed_.display,pressed_.index).id!=pressed_.id))) clearDrag();
    rebuilding_=false;
}
void MissionControl::syncSelection(Key id) {
    selection_={};
    for(auto& ptr:pages_) {
        auto& p=*ptr;
        for(int i=0;i<int(p.groups.size());++i) {
            auto& members=p.groups[i].indices;
            if(std::none_of(members.begin(),members.end(),[&](auto k){return windows_[k].id==id;})) continue;
            if(int page=i/p.layout.capacity;page!=p.layout.page) relayout(p,page);
            select(p.slot,i-p.layout.start);
            return;
        }
    }
    for(int n=0;n<int(pages_.size());++n) {
        int next=(focus_+n)%int(pages_.size());
        if(!pages_[next]->layout.cells.empty()) {select(next,0);return;}
    }
}
bool MissionControl::iconReady(uint64_t id,const IconImage& image) {
    if(!id || !open_) return false;
    for(auto& p:pages_) for(auto& [key,ic]:p->icons) {
        if(ic.request!=id) continue;
        ic.request=0;
        if(p->target && image.valid() && image.width<=512 && image.height<=512) {
            p->target->CreateBitmap(D2D1::SizeU(image.width,image.height),image.pixels.data(),image.width*4,
                 D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED)),&ic.bitmap);
            invalidate(p->slot);
        }
        return true;
    }
    return false;
}
void MissionControl::refreshThumbs(Page& p) {
    std::unordered_map<Key,std::unique_ptr<Live>> next;
    for(int i=0;i<int(p.layout.cells.size()) && preferences_.previews;++i) {
        const auto& w=windows_[p.groups[p.layout.start+i].indices.front()];
        if(!w.hwnd || w.hidden || !IsWindow(w.hwnd)) continue;
        DWORD pid=0,affinity=0;
        if(!GetWindowThreadProcessId(w.hwnd,&pid) || pid!=w.pid || (GetWindowDisplayAffinity(w.hwnd,&affinity) && affinity)) continue;
        auto& current=next[w.id];
        auto existing=p.thumbs.find(w.id);
        if(existing!=p.thumbs.end()) current=std::move(existing->second);
        if(!current) {
            current=std::make_unique<Live>();
            if(FAILED(DwmRegisterThumbnail(p.hwnd,w.hwnd,&current->thumb))) {next.erase(w.id);continue;}
        }
        auto& size=current->natural;
        if(FAILED(DwmQueryThumbnailSourceSize(current->thumb,&size)) || size.cx<8 || size.cy<8) next.erase(w.id);
    }
    p.thumbs.swap(next);
}
void MissionControl::positionThumbs(Page& p,float intro) {
    for(int i=0;i<int(p.layout.cells.size());++i) {
        const auto& w=windows_[p.groups[p.layout.start+i].indices.front()];
        auto found=p.thumbs.find(w.id);
        if(found==p.thumbs.end()) continue;
        auto& t=*found->second;
        const auto& frame=p.layout.cells[i].preview;
        auto box=overview::fit(frame,float(t.natural.cx)/std::max(1L,t.natural.cy));
        const float dx=box.w*.027f*(1-intro),dy=box.h*.027f*(1-intro);
        const bool dragging=drag_.id!=0;
        const int opacity=dragging?0:int(std::lround(255*intro));
        const RECT r{std::lround(box.x+dx),std::lround(box.y+dy),std::lround(box.right()-dx),std::lround(box.bottom()-dy)};
        if(t.alpha==opacity && EqualRect(&t.last,&r)) continue;
        DWM_THUMBNAIL_PROPERTIES params{};
        params.dwFlags=DWM_TNP_RECTDESTINATION|DWM_TNP_VISIBLE|DWM_TNP_SOURCECLIENTAREAONLY|DWM_TNP_OPACITY;
        params.fVisible=opacity>0 && !IsRectEmpty(&r);params.opacity=BYTE(opacity);params.rcDestination=r;
        params.fSourceClientAreaOnly=FALSE;
        if(SUCCEEDED(DwmUpdateThumbnailProperties(t.thumb,&params))) {t.last=r;t.alpha=opacity;}
        else p.thumbs.erase(found);
    }
}
bool MissionControl::tick(double dt) {
    if(!open_) return false;
    dt=std::clamp(std::isfinite(dt)?dt:0.,0.,.12);
    if(closing_) {
        t_=animate_?std::max(0.,t_-dt/.155):0.;
        if(t_<=0) {end();return false;}
        invalidate();
        return true;
    }
    if(shown_ && t_<1) {t_=std::min(1.,t_+dt/.245);invalidate();}
    if(refreshPending_ && !drag_.id && !rebuilding_ && (refresh_-=dt)<=0) rebuild(true,true);
    if(notice_>0 && (notice_-=dt)<=0) {status_.clear();invalidate();}
    if(shown_ && !test_ && focusTime_>0 && (focusTime_-=dt)<=0 && !owns(GetForegroundWindow())) cancel(false);
    return t_<1 || notice_>0 || focusTime_>0 || (refreshPending_ && !drag_.id) || closing_;
}
void MissionControl::render() {
    if(!open_ || !dirty_ || rebuilding_) return;
    const float intro=overview::smooth(t_);
    bool failed=false;
    dirty_=false;
    for(auto& ptr:pages_) {
        auto& p=*ptr;
        if(!p.dirty) continue;
        p.dirty=false;
        if(!p.hwnd || !p.target) {failed=true;break;}
        positionThumbs(p,intro);
        p.target->BeginDraw();
        paint(p,p.target.Get(),intro);
        auto hr=p.target->EndDraw();
        if(hr==D2DERR_RECREATE_TARGET && canvas(p)) {invalidate();return;}
        if(FAILED(hr)) {failed=true;break;}
        int opacity=std::max(1,int(std::lround(255*intro)));
        if(p.opacity!=opacity) {
            if(!SetLayeredWindowAttributes(p.hwnd,0,BYTE(opacity),LWA_ALPHA)) {failed=true;break;}
            p.opacity=opacity;
        }
    }
    if(failed) {reset();return;}
    if(!shown_) {
        shown_=true;
        for(auto& p:pages_) SetWindowPos(p->hwnd,test_?HWND_BOTTOM:HWND_TOPMOST,0,0,0,0,
                           SWP_NOMOVE|SWP_NOSIZE|SWP_NOACTIVATE|SWP_NOOWNERZORDER|SWP_SHOWWINDOW);
        if(!test_) {
            focusTime_=.5;
            activateWindowNow(pages_[focus_]->hwnd);
        }
        if(env_.request) env_.request();
    }
}
MissionControl::Hit MissionControl::cellAt(int slot,int index) const {
    if(slot<0 || slot>=int(pages_.size())) return {};
    auto& p=*pages_[slot];
    if(index<0 || index>=int(p.layout.cells.size())) return {};
    auto& g=p.groups[p.layout.start+index];
    return {Button::Card,slot,index,windows_[g.indices.front()].id};
}
bool MissionControl::multiple(const Hit& h) const {
    if(!h.id || cellAt(h.display,h.index).id!=h.id) return false;
    const auto& p=*pages_[h.display];
    return p.groups[p.layout.start+h.index].indices.size()>1;
}
bool MissionControl::canClose(const Hit& h) const {
    auto* s=find(h.id);
    return preferences_.close && s && s->closable && !multiple(h);
}
int MissionControl::atScreen(POINT point) const {
    for(auto& p:pages_) if(PtInRect(&monitors_[p->screen].rect,point)) return p->slot;
    return -1;
}
MissionControl::Hit MissionControl::hit(POINT screen) const {
    int slot=atScreen(screen);
    if(slot<0) return {};
    const auto& p=*pages_[slot];
    const auto r=monitors_[p.screen].rect;
    const float x=float(screen.x-r.left),y=float(screen.y-r.top);
    for(auto& b:p.layout.buttons) if(b.box.contains(x,y)) return {b.button,slot,b.index};
    for(int i=0;i<int(p.layout.cells.size());++i) {
        auto& cell=p.layout.cells[i];
        if(!cell.panel.contains(x,y)) continue;
        auto h=cellAt(slot,i);
        if(cell.close.contains(x,y) && canClose(h)) h.button=Button::Close;
        return h;
    }
    return {Button::None,slot};
}
void MissionControl::select(int slot,int cell) {
    const Hit item=cellAt(slot,cell);
    if(!item.id || item==selection_) return;
    const int last=selection_.display;
    selection_=item;focus_=slot;
    invalidate(last);invalidate(slot);
}
void MissionControl::goPage(int slot,int delta) {
    if(slot<0 || slot>=int(pages_.size())) return;
    auto& p=*pages_[slot];
    int next=std::clamp(p.layout.page+delta,0,p.layout.pages-1);
    if(next==p.layout.page) return;
    clearDrag();hover_={};
    relayout(p,next);select(slot,delta>0?0:int(p.layout.cells.size())-1);
}
void MissionControl::focusScreen(int screen) {
    if(screen<0 || screen>=int(monitors_.size())) return;
    if(filter_.unified) {
        if(selection_.id && !multiple(selection_)) move(selection_,screen,Zone::Screen);
        return;
    }
    for(auto& p:pages_) if(p->screen==screen) {
        focus_=p->slot;
        if(p->layout.cells.empty()) {selection_={};invalidate();}
        else select(focus_,0);
        return;
    }
}
void MissionControl::feedback(std::wstring text) {
    status_=std::move(text);
    // Status text is static. Don’t keep the whole shell animating at the display refresh rate.
    notice_=(!pages_.empty() && SetTimer(pages_.front()->hwnd,1,2000,nullptr))?0.:2.;
    invalidate();
}
bool MissionControl::execute(const Command& cmd) {
    if(env_.perform && env_.perform(cmd)) return true;
    feedback(lang::tr(L"Действие недоступно для этого окна"));
    return false;
}
void MissionControl::move(const Hit& h,int screen,Zone zone) {
    if(screen<0 || screen>=int(monitors_.size()) || zone==Zone::None || !h.id ||
       cellAt(h.display,h.index).id!=h.id || multiple(h)) return;
    const Source* source=find(h.id);
    if(!source || !source->movable || (source->screen==screen && zone==Zone::Screen)) return;
    if(execute({Button::Screen,*source,screen,zone})) {
        feedback(lang::tr(L"Отменить перемещение · Ctrl+Z"));changed();
    }
}
void MissionControl::back() {
    if(pressed_.display>=0 || drag_.id) {clearDrag();return;}
    if(!filter_.query.empty()) {filter_.query.clear();searchFocus_=false;rebuild(false,false);}
    else if(!filter_.application.empty()) {filter_.application.clear();rebuild(false,false);}
    else cancel();
}
void MissionControl::choose(Hit h) {
    if(!open_ || closing_) return;
    const auto b=h.button;
    if(cardAction(b)) {
        if(!h.id || cellAt(h.display,h.index).id!=h.id) return;
        auto source=find(h.id);
        if(!source) return;
        if(b==Button::Close) {
            const auto now=GetTickCount64();
            if(now>=closeAfter_ && canClose(h) && execute({Button::Close,*source})) {
                // The next card can slide under the same pointer before a second click.
                closeAfter_=now+GetDoubleClickTime();
                changed();
            }
        } else if(multiple(h)) {
            filter_.application=source->group;
            filter_.query.clear();
            rebuild(false,false);syncSelection(h.id);
        } else closeWith({Button::Card,*source},false);
        return;
    }
    searchFocus_=b==Button::Search || b==Button::Clear;
    switch(b) {
    case Button::All:case Button::Apps:
        filter_.grouped=b==Button::Apps;
        filter_.application.clear();rebuild(false,false);break;
    case Button::Back:filter_.application.clear();rebuild(false,false);break;
    case Button::Store:case Button::Recall:case Button::Undo:
        if(env_.available && !env_.available(b)) break;
        if(execute({b})) {
            feedback(lang::tr(b==Button::Store?L"Раскладка окон сохранена до выхода":
                b==Button::Recall?L"Раскладка восстановлена":L"Перемещение отменено"));
            changed();
        }
        break;
    case Button::PageUp:case Button::PageDown:goPage(h.display,b==Button::PageUp?-1:1);break;
    case Button::Screen:focusScreen(h.index);break;
    case Button::Search:invalidate();break;
    case Button::Clear:filter_.query.clear();rebuild(false,false);break;
    case Button::None:case Button::Exit:cancel();break;
    case Button::Desktop:case Button::NewDesktop:case Button::Previous:case Button::Next:
        closeWith({b},false);break;
    default:break;
    }
}
void MissionControl::clearDrag() {
    const bool dirty=pressed_.display>=0 || drag_.id;
    drag_={};pressed_={};
    if(!test_ && owns(GetCapture())) ReleaseCapture();
    if(dirty) invalidate();
}
void MissionControl::dropAt(POINT point) {
    drag_.screen=point;drag_.target=-1;drag_.zone=Zone::None;
    auto* w=find(drag_.id);
    if(!w) return;
    auto h=hit(point);
    if(h.button==Button::Screen) {
        if(h.index!=w->screen) {drag_.target=h.index;drag_.zone=Zone::Screen;}
        return;
    }
    for(int i=0;i<int(monitors_.size());++i) {
        const auto r=monitors_[i].rect;
        if(!PtInRect(&r,point)) continue;
        drag_.target=i;
        drag_.zone=overview::dropZone(point,r,i!=w->screen);
        return;
    }
}
void MissionControl::pointer(UINT msg,POINT screen,int wheel) {
    if(!open_ || closing_) return;
    const auto h=hit(screen);
    if(msg==WM_MOUSEWHEEL) {
        if(drag_.id || h.display<0) return;
        wheel_+=wheel;
        const auto turns=wheel_/WHEEL_DELTA;
        wheel_%=WHEEL_DELTA;
        if(turns) goPage(h.display,-turns);
    } else if(msg==WM_MOUSEMOVE) {
        if(screen.x==lastPoint_.x && screen.y==lastPoint_.y) return;
        lastPoint_=screen;
        if(pressed_.button==Button::Card && pressed_.id && !drag_.id && !multiple(pressed_)) {
            const auto* w=find(pressed_.id);
            const float distance=std::hypot(float(screen.x-pressPoint_.x),float(screen.y-pressPoint_.y));
            if(w && w->movable && distance>6*pages_[pressed_.display]->layout.scale) drag_.id=w->id;
        }
        if(drag_.id) {
            dropAt(screen);invalidate();return;
        }
        if(hover_==h) return;
        const int old=hover_.display;
        hover_=h;
        if(h.id && pressed_.display<0) select(h.display,h.index);
        invalidate(old);invalidate(h.display);
    } else if(msg==WM_LBUTTONDOWN) {
        clearDrag();
        if(h.display<0) return;
        pressed_=h;pressPoint_=screen;
        if(h.id) select(h.display,h.index);
        if(!test_) SetCapture(pages_[h.display]->hwnd);
        invalidate(h.display);
    } else if(msg==WM_LBUTTONUP) {
        const Hit down=pressed_;
        if(drag_.id) dropAt(screen);
        const auto drop=drag_;
        clearDrag();
        if(drop.id) move(down,drop.target,drop.zone);
        else if(down.display>=0 && h==down) choose(h);
    } else if(msg==WM_RBUTTONDOWN) back();
}
void MissionControl::key(UINT vk,bool ctrl,bool shift,bool repeat) {
    if(!open_ || closing_) return;
    if(vk==VK_ESCAPE) {if(!repeat) back();return;}
    if(pressed_.display>=0 || drag_.id) {clearDrag();return;}
    if(ctrl) {
        if(repeat) return;
        if(vk=='W' && canClose(selection_)) {
            Hit close=selection_;close.button=Button::Close;choose(close);
        } else if(vk=='Z') choose({Button::Undo});
        else if(vk=='F') choose({Button::Search});
        else if(vk>='1' && vk<='9') move(selection_,int(vk-'1'),Zone::Screen);
        else if(vk=='G') choose({filter_.grouped?Button::All:Button::Apps});
        else if(!filter_.unified && (vk==VK_LEFT || vk==VK_RIGHT)) {
            auto& p=pages_[focus_];
            focusScreen((p->screen+int(monitors_.size())+(vk==VK_LEFT?-1:1))%int(monitors_.size()));
        }
        return;
    }
    if(vk==VK_BACK) {
        if(filter_.query.empty()) {
            if(!repeat && !filter_.application.empty()) choose({Button::Back});
        } else {
            if(filter_.query.size()>=2 && IS_LOW_SURROGATE(filter_.query.back()) &&
               IS_HIGH_SURROGATE(filter_.query[filter_.query.size()-2])) filter_.query.pop_back();
            filter_.query.pop_back();rebuild(false,false);
        }
        return;
    }
    if(vk==VK_RETURN && selection_.id && !repeat) {choose(selection_);return;}
    if(vk==VK_PRIOR || vk==VK_NEXT) {goPage(focus_,vk==VK_PRIOR?-1:1);return;}
    if(vk==VK_TAB) {
        int pos=selection_.index+(shift?-1:1);
        if(pos>=0 && pos<int(pages_[focus_]->layout.cells.size())) {select(focus_,pos);return;}
        auto& page=pages_[focus_]->layout;
        if(shift?page.page>0:page.page+1<page.pages) {goPage(focus_,shift?-1:1);return;}
        for(int n=1;n<=int(pages_.size());++n) {
            int i=(focus_+int(pages_.size())+(shift?-n:n))%int(pages_.size());
            auto& p=*pages_[i];
            if(p.layout.cells.empty()) continue;
            int dest=shift?p.layout.pages-1:0;
            if(p.layout.page!=dest) relayout(p,dest);
            select(i,shift?int(p.layout.cells.size())-1:0);break;
        }
        return;
    }
    if(vk==VK_LEFT || vk==VK_RIGHT || vk==VK_UP || vk==VK_DOWN) {
        auto& p=*pages_[focus_];
        int next=overview::neighbor(p.layout,selection_.index,(vk==VK_RIGHT)-(vk==VK_LEFT),(vk==VK_DOWN)-(vk==VK_UP));
        if(next==selection_.index && (vk==VK_DOWN || vk==VK_UP)) goPage(focus_,vk==VK_DOWN?1:-1);
        else select(focus_,next);
    }
}
void MissionControl::type(wchar_t c) {
    if(!open_ || closing_ || c<32 || c==127 || filter_.query.size()>=72 || pressed_.display>=0) return;
    if(IS_HIGH_SURROGATE(c) && filter_.query.size()==71) return;
    if(IS_LOW_SURROGATE(c) && (filter_.query.empty() || !IS_HIGH_SURROGATE(filter_.query.back()))) return;
    filter_.query+=c;searchFocus_=true;rebuild(false,false);
}
LRESULT MissionControl::message(Page& p,UINT msg,WPARAM wp,LPARAM lp) {
    const auto h=p.hwnd;
    if(msg==WM_ERASEBKGND) return 1;
    if(msg==WM_PAINT) {
        PAINTSTRUCT paint{};
        BeginPaint(h,&paint);EndPaint(h,&paint);
        if(open_) invalidate(p.slot);
        return 0;
    }
    if(!open_) return DefWindowProcW(h,msg,wp,lp);
    switch(msg) {
    case WM_DPICHANGED:case WM_DISPLAYCHANGE:
        cancel(false);return 0;
    case WM_ACTIVATE:
        if(!test_ && shown_ && LOWORD(wp)==WA_INACTIVE && !owns(reinterpret_cast<HWND>(lp))) {
            if(closing_) {restore_=false;pending_={};}
            else cancel(false);
        }
        return 0;
    case WM_TIMER:
        if(wp==1) {KillTimer(h,1);status_.clear();invalidate();return 0;}
        break;
    case WM_CLOSE:cancel();return 0;
    case WM_CANCELMODE:case WM_CAPTURECHANGED:clearDrag();return 0;
    case WM_KEYDOWN:
        key(UINT(wp),GetKeyState(VK_CONTROL)<0,GetKeyState(VK_SHIFT)<0,(lp&0x40000000)!=0);
        return 0;
    case WM_CHAR:
        if(GetKeyState(VK_CONTROL)>=0) type(wchar_t(wp));
        return 0;
    case WM_MOUSEMOVE:case WM_LBUTTONDOWN:case WM_LBUTTONUP:case WM_RBUTTONDOWN:case WM_MOUSEWHEEL: {
        if(test_) return 0;
        POINT point{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
        if(msg!=WM_MOUSEWHEEL) ClientToScreen(h,&point);
        pointer(msg,point,GET_WHEEL_DELTA_WPARAM(wp));return 0;
    }
    case WM_SETCURSOR:
        if(LOWORD(lp)==HTCLIENT) {
            SetCursor(LoadCursorW(nullptr,drag_.id?IDC_SIZEALL:hover_.button==Button::Search?IDC_IBEAM:
                hover_.button!=Button::None?IDC_HAND:IDC_ARROW));return TRUE;
        }
        break;
    }
    return DefWindowProcW(h,msg,wp,lp);
}
} // namespace tahoe
