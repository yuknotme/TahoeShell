#include "ui/DesktopBoard.h"
#include "core/Lang.h"
#include "platform/CaptureVisibility.h"
#include "platform/DesktopShell.h"
#include "platform/Launcher.h"
#include "render/Device.h"
#include <shellapi.h>

namespace tahoe {
namespace {
constexpr auto cls=L"TahoeShell.DesktopBoard";
constexpr UINT slow=3000,fast=260;
bool inside(RECT container,RECT content) {
    return container.left<=content.left && container.top<=content.top &&
           container.right>=content.right && container.bottom>=content.bottom;
}
RECT local(RECT r,RECT host) {OffsetRect(&r,-host.left,-host.top);return r;}
}
LRESULT CALLBACK DesktopBoard::proc(HWND h,UINT msg,WPARAM wp,LPARAM lp) {
    auto p=reinterpret_cast<Host*>(GetWindowLongPtrW(h,GWLP_USERDATA));
    if(msg==WM_NCCREATE) {
        p=static_cast<Host*>(reinterpret_cast<CREATESTRUCTW*>(lp)->lpCreateParams);
        if(!p) return FALSE;
        p->window=h;SetWindowLongPtrW(h,GWLP_USERDATA,reinterpret_cast<LONG_PTR>(p));
    }
    if(!p) return DefWindowProcW(h,msg,wp,lp);
    if(msg==WM_NCDESTROY) {
        SetWindowLongPtrW(h,GWLP_USERDATA,0);p->window=nullptr;
        return DefWindowProcW(h,msg,wp,lp);
    }
    return p->owner->message(*p,msg,wp,lp);
}
bool DesktopBoard::create(Host& p) {
    WNDCLASSEXW wc{sizeof(wc)};
    wc.hInstance=GetModuleHandleW(nullptr);wc.lpfnWndProc=proc;
    wc.lpszClassName=cls;wc.hCursor=LoadCursorW(nullptr,IDC_ARROW);
    if(!RegisterClassExW(&wc) && GetLastError()!=ERROR_CLASS_ALREADY_EXISTS) return false;
    const auto r=p.rect;
    const auto w=r.right-r.left,h=r.bottom-r.top;
    if(w<16 || h<16 || w>16384 || h>16384 || uint64_t(w)*h>34000000) return false;
    auto window=CreateWindowExW(WS_EX_NOACTIVATE|WS_EX_TOOLWINDOW|WS_EX_NOREDIRECTIONBITMAP,cls,
        L"TahoeShell Desktop",WS_POPUP,r.left,r.top,w,h,nullptr,nullptr,wc.hInstance,&p);
    if(!window) return false;
    BOOL noAnimation=TRUE;
    DwmSetWindowAttribute(window,DWMWA_TRANSITIONS_FORCEDISABLED,&noAnimation,sizeof(noAnimation));
    if(!test_) capture::protect(window);
    if(!p.board()) {
        int d=std::lround(51*p.scale);
        HRGN clip=CreateRoundRectRgn(0,0,w+1,h+1,d,d);
        if(clip && !SetWindowRgn(window,clip,FALSE)) DeleteObject(clip);
    }
    SetWindowPos(window,HWND_BOTTOM,0,0,0,0,SWP_NOACTIVATE|SWP_NOSIZE|SWP_NOMOVE|SWP_NOOWNERZORDER);
    return true;
}
void DesktopBoard::remove(Host& p) {
    if(p.window && p.window==press_.window) cancel();
    if(p.window && IsWindowVisible(p.window)) ShowWindow(p.window,SW_HIDE);
    dropIcons(p);p.buffer.destroy();
    if(p.window) DestroyWindow(p.window);
}
void DesktopBoard::reset() {
    cancel();
    for(auto& ptr:hosts_) remove(*ptr);
    hosts_.clear();
}
void DesktopBoard::setTimer(UINT ms) {
    if(!env_.app || test_ || !running_ || ms==delay_) return;
    if(SetTimer(env_.app,timer,ms,nullptr)) delay_=ms;
}
void DesktopBoard::stop() {
    running_=false;++revision_;
    if(subscription_) SHChangeNotifyDeregister(subscription_);
    subscription_=0;
    if(env_.app && delay_) KillTimer(env_.app,timer);
    delay_=0;desk_=nullptr;
    reset();
    scan_.cancel();forecast_.cancel();
    scan_.take();forecast_.take();
    monitors_.clear();files_.clear();options_={};
    media_={};weather_={};load_={};
    day_=0;minute_=-1;ready_=false;
    scanAt_=checkAt_=weatherAt_=loadAt_=retry_=0;
}
void DesktopBoard::subscribe() {
    if(test_ || !env_.app || !options_.stacks || subscription_) return;
    PIDLIST_ABSOLUTE pidl=nullptr;
    if(FAILED(SHGetKnownFolderIDList(FOLDERID_Desktop,KF_FLAG_DONT_VERIFY,nullptr,&pidl))) return;
    SHChangeNotifyEntry e{pidl,FALSE};
    const LONG events=SHCNE_RENAMEITEM|SHCNE_CREATE|SHCNE_DELETE|SHCNE_MKDIR|SHCNE_RMDIR|SHCNE_ATTRIBUTES|
        SHCNE_UPDATEDIR|SHCNE_UPDATEITEM|SHCNE_RENAMEFOLDER;
    subscription_=SHChangeNotifyRegister(env_.app,SHCNRF_ShellLevel|SHCNRF_InterruptLevel|SHCNRF_NewDelivery,
        events,WM_APP_BOARD_CHANGED,1,&e);
    CoTaskMemFree(pidl);
}
void DesktopBoard::configure(std::vector<MonitorInfo> monitors,bool constrained) {
    if(constrained || !env_.cfg || !env_.dev || monitors.empty()) {stop();return;}
    const auto prefs=env_.cfg->theme().board;
    if(!prefs.stacks && !prefs.anyWidgets()) {stop();return;}
    for(auto& m:monitors) m.scale=env_.cfg->scaleFor(m.scale);
    const bool same=running_ && monitors_.size()==monitors.size() &&
        std::equal(monitors_.begin(),monitors_.end(),monitors.begin(),[](auto& a,auto& b) {
            return a.device==b.device && a.scale==b.scale && a.primary==b.primary &&
                   EqualRect(&a.rect,&b.rect) && EqualRect(&a.work,&b.work);
        });
    if(!same) stop();
    if(options_.useWeather()!=prefs.useWeather() || options_.city!=prefs.city) {
        forecast_.cancel();weatherAt_=0;weather_={};
    }
    ++revision_;
    monitors_=std::move(monitors);
    const auto old=options_;
    options_=prefs;running_=true;
    if(!prefs.stacks) {
        ready_=false;scan_.cancel();files_.clear();scanAt_=0;
        if(subscription_) SHChangeNotifyDeregister(subscription_);
        subscription_=0;
    } else if(!old.stacks) {subscribe();scanAt_=1;}
    if(!prefs.shows(W::Media)) media_={};
    if(!prefs.shows(W::System)) load_={};
    loadAt_=0;
    GetLocalTime(&local_);day_=board::dayNumber(local_);
    if(!same || !(old==prefs)) sync();
    else for(auto& p:hosts_) p->dirty=true;
    updateMedia();service();
}
DesktopBoard::Host* DesktopBoard::find(HWND h) {
    if(h) for(auto& p:hosts_) if(p->window==h) return p.get();
    return nullptr;
}
DesktopBoard::Host* DesktopBoard::panel(int display) {
    for(auto& p:hosts_) if(p->board() && p->display==display) return p.get();
    return nullptr;
}
void DesktopBoard::sync() {
    if(!running_) return;
    reset();
    auto add=[&](int display,W type,RECT r,float scale,bool wide=false) {
        auto host=std::make_unique<Host>();
        host->owner=this;host->display=display;host->widget=type;
        host->rect=r;host->scale=scale;host->wide=wide;
        if(!create(*host)) {remove(*host);return false;}
        if(host->board()) arrange(*host);
        hosts_.push_back(std::move(host));
        return true;
    };
    // The window list is also the desired z-order, front to back.
    for(auto& w:board::place(monitors_,options_)) add(w.screen,w.type,w.bounds,w.scale,w.wide);
    if(ready_ && options_.stacks) for(int i=0;i<int(monitors_.size());++i) {
        auto& m=monitors_[i];
        const auto z=board::usable(m,m.scale,true,options_.right,0);
        if(!IsRectEmpty(&z.rail)) add(i,W::Count,m.rect,z.scale);
    }
    checkAt_=0;
}
void DesktopBoard::refreshFiles() {
    if(!running_ || !options_.stacks) return;
    const auto when=GetTickCount64()+360;
    if(!scanAt_ || scanAt_>when) scanAt_=when;
    setTimer(fast);
}
void DesktopBoard::refresh(W type) {
    for(auto& host:hosts_) if(host->widget==type) host->dirty=true;
}
void DesktopBoard::wallpaperChanged() {
    if(running_) {refresh(W::Count);setTimer(fast);}
}
void DesktopBoard::updateMedia() {
    if(!running_ || !env_.media || !options_.shows(W::Media)) return;
    auto next=env_.media->stateWithArt(media_.artworkSerial);
    if(next.has && next.artworkSerial==media_.artworkSerial && next.artPixels.empty()) {
        next.artPixels=std::move(media_.artPixels);next.artSide=media_.artSide;
    }
    media_=std::move(next);
    refresh(W::Media);setTimer(fast);
}
void DesktopBoard::accept(board::Folder folder) {
    if(!running_ || !options_.stacks) return;
    bool enabled=folder.state==board::Folder::Ready;
    if(!enabled) {
        scanAt_=GetTickCount64()+30000;
        if(ready_) {files_.clear();ready_=false;sync();}
        return;
    }
    if(ready_ && files_==folder.files) return;
    cancel();
    files_=std::move(folder.files);
    if(!ready_) {ready_=true;sync();}
    else for(auto& host:hosts_) if(host->board()) arrange(*host);
}
void DesktopBoard::poll() {
    const auto now=GetTickCount64();
    if(auto result=scan_.take()) accept(std::move(*result));
    if(auto result=forecast_.take()) {
        if(options_.useWeather()) {
            weather_=std::move(*result);
            weatherAt_=now+(weather_.state==board::Weather::Ready?1800000:900000);
            refresh(W::Weather);
        }
    }
    if(test_) return;
    if(options_.stacks && scanAt_ && now>=scanAt_ && !scan_.pending()) {
        scanAt_=now+(subscription_?180000:30000);
        if(!scan_.start([m=monitors_](auto& stop){return board::readFolder(m,stop);})) scanAt_=now+5000;
    }
    if(options_.useWeather() && now>=weatherAt_ && !forecast_.pending()) {
        weather_.state=board::Weather::Loading;refresh(W::Weather);
        if(!forecast_.start([city=options_.city,en=lang::en()](auto& stop){return board::fetchWeather(city,en,stop);})) {
            weatherAt_=now+900000;weather_.state=board::Weather::Unavailable;
        }
    }
}
bool DesktopBoard::obscured(Host& p) {
    if(!p.board()) if(auto* desk=panel(p.display);desk && desk->expanded) return true;
    if(!desk_ || press_.window==p.window) return false;
    auto h=test_?testForeground_:GetForegroundWindow();
    if(!h || find(h) || desk_==h || IsIconic(h) || !IsWindowVisible(h)) return false;
    RECT b{};
    if(FAILED(DwmGetWindowAttribute(h,DWMWA_EXTENDED_FRAME_BOUNDS,&b,sizeof(b)))) return false;
    if(!p.board()) return inside(b,p.rect);
    return inside(b,monitors_[p.display].work);
}
void DesktopBoard::order(Host& p) {
    if(!p.window) return;
    HWND after=HWND_BOTTOM;
    if(!test_ || desk_) {
        if(!desk_ || !IsWindow(desk_)) return;
        auto prev=GetWindow(desk_,GW_HWNDPREV);
        for(size_t i=0;i<hosts_.size() && find(prev);++i) prev=GetWindow(prev,GW_HWNDPREV);
        if(prev && (GetWindowLongW(prev,GWL_EXSTYLE)&WS_EX_TOPMOST)) prev=nullptr;
        after=prev;
        for(auto& before:hosts_) {
            if(before.get()==&p) break;
            if(before->window && before->shown && IsWindowVisible(before->window)) after=before->window;
        }
        if(p.shown && IsWindowVisible(p.window) && GetWindow(p.window,GW_HWNDPREV)==after) return;
    } else if(p.shown) return;
    if(after!=p.window) p.shown=SetWindowPos(p.window,after,0,0,0,0,
        SWP_NOMOVE|SWP_NOSIZE|SWP_NOOWNERZORDER|SWP_NOACTIVATE|SWP_SHOWWINDOW)!=FALSE;
}
void DesktopBoard::service() {
    if(!running_ || updating_ || !env_.dev || env_.dev->lost) return;
    updating_=true;
    const auto now=GetTickCount64();
    if(!test_) {
        if(!desk_ || !IsWindow(desk_) || now>=checkAt_) {
            auto current=desk::findWindows().top;
            if(desk_!=current) {
                if(desk_ && subscription_) {SHChangeNotifyDeregister(subscription_);subscription_=0;}
                desk_=current;subscribe();refreshFiles();
            }
            checkAt_=now+30000;
        }
        if(!desk_) {
            if(!hosts_.empty()) reset();
            setTimer(slow);updating_=false;return;
        }
        if(hosts_.empty() && (ready_ || options_.anyWidgets()) && now>=retry_) {retry_=now+6000;sync();}
        GetLocalTime(&local_);
    }
    poll();
    if(!running_) {updating_=false;return;}
    const int today=board::dayNumber(local_),time=local_.wHour*60+local_.wMinute;
    if(today!=day_) {
        day_=today;
        refresh(W::Calendar);
        for(auto& p:hosts_) if(p->board()) arrange(*p);
    }
    if(time!=minute_) {
        minute_=time;refresh(W::Clock);
        if(options_.wall=="sky" && time%5==0) refresh(W::Count);
    }
    if(now>=loadAt_ && !test_) {
        const bool sampleCpu=options_.shows(W::System),samplePower=options_.shows(W::Battery);
        if(sampleCpu || samplePower) {
            bool activeCpu=false,activePower=false;
            for(auto& h:hosts_) {
                if(h->widget==W::System && !obscured(*h)) activeCpu=true;
                if(h->widget==W::Battery && !obscured(*h)) activePower=true;
            }
            load_.sample(activeCpu,activePower);
            if(activeCpu) refresh(W::System);
            if(activePower) refresh(W::Battery);
        }
        loadAt_=now+2900;
    }
    bool retry=false;
    for(auto& h:hosts_) {
        auto& p=*h;
        if(!p.window) continue;
        if(obscured(p)) {
            if(!p.covered) p.covered=now;
            if((p.shown || p.buffer.hwnd() || !p.icons.empty()) && (!p.board() || now-p.covered>6500)) {
                if(p.shown) ShowWindow(p.window,SW_HIDE);
                p.shown=false;
                dropIcons(p);p.buffer.destroy();p.dirty=true;
            }
            continue;
        }
        if(p.covered) {p.covered=0;p.dirty=true;}
        if(now<p.retryAt) continue;
        if(p.dirty || !p.shown) paint(p);
        if(!p.dirty) order(p);
        else if(!p.retryAt) retry=true;
    }
    const bool waiting=scan_.pending() || forecast_.pending() || (scanAt_ && scanAt_<=now+slow);
    setTimer(waiting || retry?fast:slow);
    updating_=false;
}
void DesktopBoard::paint(Host& p) {
    if(!p.window || env_.dev->lost) return;
    auto& buffer=p.buffer;
    const auto w=UINT(p.rect.right-p.rect.left),h=UINT(p.rect.bottom-p.rect.top);
    auto unavailable=[&] {
        if(p.shown) ShowWindow(p.window,SW_HIDE);
        p.shown=false;p.dirty=true;buffer.destroy();dropIcons(p);
        p.failures=std::min(5,p.failures+1);
        p.retryAt=GetTickCount64()+(1000ull<<p.failures);
    };
    p.retryAt=0;
    if(!buffer.hwnd() && !buffer.create(*env_.dev,p.window,w,h)) {unavailable();return;}
    if(!buffer.ready() || !buffer.beginFrame()) return;
    if(p.board() && p.icons.empty()) refreshIcons(p);
    auto* d=env_.dev->d2d.Get();
    d->SetTarget(buffer.d2dTarget());d->BeginDraw();
    d->SetTransform(D2D1::Matrix3x2F::Identity());
    draw(p,d);
    auto hr=d->EndDraw();
    d->SetTarget(nullptr);
    if(FAILED(hr)) {unavailable();return;}
    p.failures=0;
    buffer.present();
    env_.dev->flushCommit();
    p.dirty=false;
}
const board::Stack* DesktopBoard::group(const Host& p) const {
    if(p.expanded) for(auto& stack:p.groups) if(*p.expanded==stack.type) return &stack;
    return nullptr;
}
const board::File* DesktopBoard::entry(const Host& p,int n) const {
    if(n<0 || n>=int(p.layout.cells.size())) return nullptr;
    const int index=p.layout.start+n;
    size_t id=files_.size();
    if(auto* g=group(p)) {
        if(index<int(g->items.size())) id=g->items[index];
    } else if(index<int(p.groups.size()) && !p.groups[index].items.empty()) id=p.groups[index].items[0];
    return id<files_.size()?&files_[id]:nullptr;
}
void DesktopBoard::arrange(Host& p) {
    auto& m=monitors_[p.display];
    auto zone=board::usable(m,m.scale,true,options_.right,0);
    p.groups=board::collect(files_,p.display,options_.groupDates,day_);
    auto g=group(p);
    if(!g) p.expanded.reset();
    const int items=int(g?g->items.size():p.groups.size());
    p.layout=board::arrange(local(g?zone.safe:zone.rail,p.rect),zone.scale,items,g?p.page:p.rootPage,g!=nullptr);
    p.scale=p.layout.scale;
    if(g) p.page=p.layout.page;else p.rootPage=p.layout.page;
    p.hover={};p.selected.clear();p.doubleUntil=0;p.dirty=true;
    if(!p.icons.empty()) refreshIcons(p);
}
void DesktopBoard::dropIcons(Host& p) {
    if(env_.icons) for(auto& [_,value]:p.icons) env_.icons->cancel(value.request);
    p.icons.clear();
}
void DesktopBoard::refreshIcons(Host& p) {
    if(!env_.icons) return;
    std::unordered_map<std::wstring,Host::Icon> icons;
    for(int i=0;i<int(p.layout.cells.size());++i) {
        auto f=entry(p,i);
        if(!f || !f->local || f->special || f->link || icons.contains(f->path)) continue;
        auto type=board::kind(*f,false,day_);
        if(type==K::Links) continue;
        if(auto old=p.icons.find(f->path);old!=p.icons.end() && old->second.write==f->write) {
            icons.emplace(f->path,std::move(old->second));
            p.icons.erase(old);
        } else {
            auto& image=icons[f->path];
            image.write=f->write;image.photo=type==K::Photos;
        }
    }
    dropIcons(p);
    for(auto& [path,image]:icons) if(!image.request && !image.pixels) {
        auto prefix=image.photo?L"preview:":L"fileicon:";
        image.request=env_.icons->request(prefix+path,128);
    }
    p.icons=std::move(icons);
}
bool DesktopBoard::iconReady(uint64_t id,const IconImage& image) {
    if(!running_ || !id) return false;
    for(auto& p:hosts_) for(auto& [key,entry]:p->icons) {
        if(entry.request!=id) continue;
        entry.request=0;
        if(image.valid() && image.width<=512 && image.height<=512) {
            const auto prop=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED));
            if(SUCCEEDED(env_.dev->d2d->CreateBitmap({UINT(image.width),UINT(image.height)},image.pixels.data(),image.width*4,
                &prop,&entry.pixels))) {p->dirty=true;setTimer(fast);}
        }
        return true;
    }
    return false;
}
void DesktopBoard::changePage(Host& p,int delta) {
    int index=std::clamp(p.layout.page+delta,0,p.layout.pages-1);
    if(index==p.layout.page) return;
    if(p.expanded) p.page=index;else p.rootPage=index;
    arrange(p);service();
}
DesktopBoard::Hit DesktopBoard::hit(const Host& p,POINT pt) {
    const float x=float(pt.x-p.rect.left),y=float(pt.y-p.rect.top);
    if(!PtInRect(&p.rect,pt)) return {};
    for(auto& [h,b]:p.targets) if(b.contains(x,y)) return h;
    if(!p.board()) return {Action::Widget};
    const auto& a=p.layout;
    auto on=[&](RectF b){return b.w>0 && b.h>0 && b.contains(x,y);};
    if(on(a.settings)) return {Action::Settings};
    if(on(a.mode)) return {Action::Mode};
    if(on(a.previous) && a.page>0) return {Action::Prev};
    if(on(a.next) && a.page+1<a.pages) return {Action::Next};
    if(on(a.openFolder)) return {Action::Folder};
    if(on(a.back)) return {Action::Back};
    for(int i=0;i<int(a.cells.size());++i) if(on(a.cells[i])) return {p.expanded?Action::File:Action::Stack,i};
    return {};
}
void DesktopBoard::save(const std::string& key,Json value) {
    if(env_.save) env_.save("theme.board."+key,std::move(value));
}
std::vector<MenuItem> DesktopBoard::menuForDesktop() {
    if(!env_.cfg) return {};
    const auto prefs=env_.cfg->theme().board;
    std::vector<MenuItem> menu;
    auto item=[&](std::wstring label,std::function<void()> fn,bool on=false) {
        MenuItem i;i.title=std::move(label);i.action=std::move(fn);i.checked=on;menu.push_back(std::move(i));
    };
    item(L"Использовать стопки",[this,on=!prefs.stacks]{save("stacks",Json(on));},prefs.stacks);
    if(prefs.stacks) {
        MenuItem by;by.title=L"Группировать стопки";
        for(bool date:{false,true}) {
            MenuItem choose;
            choose.title=date?L"По дате изменения":L"По типу";
            choose.checked=date==prefs.groupDates;
            choose.action=[this,date]{save("group",Json(date?"date":"kind"));};
            by.children.push_back(std::move(choose));
        }
        menu.push_back(std::move(by));
        item(L"Обновить стопки",[this]{refreshFiles();});
    }
    item(L"Показывать виджеты",[this,on=!prefs.widgets]{save("widgets",Json(on));},prefs.widgets);
    item(L"Изменить виджеты…",[this]{if(env_.settings) env_.settings(L"dock/board");});
    return menu;
}
void DesktopBoard::context(Host& p,Hit h,POINT screen) {
    if(!env_.menu) return;
    std::vector<MenuItem> items;
    auto add=[&](std::wstring name,std::function<void()> action,bool checked=false) {
        MenuItem item;item.title=std::move(name);item.action=std::move(action);item.checked=checked;
        items.push_back(std::move(item));
    };
    if(p.board()) {
        if(h.type==Action::File) if(auto* entryPtr=entry(p,h.index)) {
            const auto item=*entryPtr;
            auto current=[this,item] {
                return running_ && ready_ && std::find(files_.begin(),files_.end(),item)!=files_.end();
            };
            auto open=[this,current,item](bool reveal) {
                if(current() && env_.file) env_.file(item,reveal);
            };
            add(L"Открыть",[open]{open(false);});
            if(!item.special) {
                add(L"Показать в Проводнике",[open]{open(true);});
                if(!item.folder && !item.link)
                    add(L"Быстрый просмотр",[this,item,current]{if(env_.preview && current()) env_.preview(item.path);});
                const auto& island=env_.cfg->theme().island;
                if(island.enabled && island.shelf && env_.shelf)
                    add(L"Добавить на полку",[this,item,current]{if(current() && env_.shelf) env_.shelf(item.path);});
            }
            items.push_back(MenuItem::sep());
        }
        if(p.expanded) {
            add(L"Свернуть стопку",[this,slot=p.display]{if(auto* h=panel(slot)) {h->expanded.reset();arrange(*h);service();}});
        }
        add(L"Открыть папку рабочего стола",[this]{if(env_.openFolder) env_.openFolder();});
    } else {
        auto type=p.widget;
        if(!options_.locked) {
            add(p.wide?L"Сделать компактным":L"Сделать широким",[this,type,wide=!p.wide]{
                auto changed=options_;changed.slots[size_t(type)].wide=wide;
                save("layout",changed.layout());
            });
            if(monitors_.size()>1) {
                MenuItem dest;dest.title=L"Перенести на экран";
                for(int i=0;i<int(monitors_.size());++i) {
                    MenuItem screenItem;screenItem.checked=p.display==i;
                    screenItem.title=lang::trf(L"Экран {0}",{std::to_wstring(i+1)});
                    screenItem.action=[this,type,device=monitors_[i].device]{
                        auto changed=options_;auto& s=changed.slots[size_t(type)];
                        s.screen=device;s.x=options_.right?.9:.1;s.y=.12;
                        save("layout",changed.layout());
                    };
                    dest.children.push_back(std::move(screenItem));
                }
                items.push_back(std::move(dest));
            }
        }
        add(L"Закрепить виджеты",[this]{save("locked",Json(!options_.locked));},options_.locked);
        add(L"Убрать виджет",[this,type]{save(board::ids[size_t(type)],Json(false));});
    }
    items.push_back(MenuItem::sep());
    auto other=menuForDesktop();
    items.insert(items.end(),other.begin(),other.end());
    env_.menu(std::move(items),screen);
}
void DesktopBoard::invoke(Host& p,Hit h,POINT pt) {
    switch(h.type) {
    case Action::None:case Action::Back:
        if(p.expanded) {p.expanded.reset();p.page=0;arrange(p);service();}
        else if(h.type==Action::None && env_.wallpaperClick) env_.wallpaperClick(pt);
        break;
    case Action::Stack:
        if(h.index>=0 && h.index<int(p.layout.cells.size())) {
            p.expanded=p.groups[p.layout.start+h.index].type;p.page=0;arrange(p);service();
        }
        break;
    case Action::File:
        if(auto* f=entry(p,h.index);f && env_.file) {
            const auto item=*f;
            if(p.selected==item.path && GetTickCount64()<p.doubleUntil) {
                p.selected.clear();p.doubleUntil=0;p.dirty=true;
                env_.file(item,false);
            } else {
                p.selected=item.path;p.doubleUntil=GetTickCount64()+GetDoubleClickTime();
                p.dirty=true;service();
            }
        }
        break;
    case Action::Prev:changePage(p,-1);break;
    case Action::Next:changePage(p,1);break;
    case Action::Folder:if(env_.openFolder) env_.openFolder();break;
    case Action::Settings:case Action::Mode:context(p,h,pt);break;
    case Action::Play:if(media_.has && env_.media) env_.media->playPause();break;
    case Action::Previous:if(media_.has && media_.canPrevious && env_.media) env_.media->previous();break;
    case Action::Forward:if(media_.has && media_.canNext && env_.media) env_.media->next();break;
    case Action::LastMonth:case Action::NextMonth:
        p.month=std::clamp(p.month+(h.type==Action::NextMonth?1:-1),-120,120);
        p.dirty=true;service();break;
    case Action::Widget:
        if(p.widget==W::Calendar) {p.month=0;p.dirty=true;service();}
        else if(p.widget==W::Weather && env_.settings) env_.settings(L"dock/board");
        else if(p.widget==W::System && env_.settings) env_.settings(L"general/runtime");
        else if(p.widget==W::Clock && !test_) openShellPath(L"ms-settings:dateandtime");
        else if(p.widget==W::Battery && !test_) openShellPath(L"ms-settings:powersleep");
        break;
    }
}
void DesktopBoard::cancel() {
    const auto old=press_;
    press_={};
    if(old.window && !test_) {
        KillTimer(old.window,1);
        if(GetCapture()==old.window) ReleaseCapture();
    }
    if(old.drag) if(auto p=find(old.window))
        SetWindowPos(p->window,nullptr,p->rect.left,p->rect.top,0,0,SWP_NOACTIVATE|SWP_NOSIZE|SWP_NOZORDER);
}
void DesktopBoard::track(POINT screen) {
    auto p=find(press_.window);
    if(!p || (!press_.drag && std::hypot(float(screen.x-press_.point.x),float(screen.y-press_.point.y))<6*p->scale)) return;
    if(p->board()) {
        if(press_.hit.type!=Action::File) return;
        auto item=entry(*p,press_.hit.index);
        auto path=(item && item->local && !item->special)?item->path:std::wstring{};
        p->selected.clear();p->doubleUntil=0;p->dirty=true;
        cancel();
        if(!path.empty() && env_.drag) env_.drag(path);
        return;
    }
    if(options_.locked || press_.hit.type!=Action::Widget) return;
    press_.drag=true;
    if(!test_) SetWindowPos(p->window,nullptr,screen.x-press_.offset.x,screen.y-press_.offset.y,0,0,
                            SWP_NOACTIVATE|SWP_NOSIZE|SWP_NOZORDER|SWP_NOOWNERZORDER);
}
void DesktopBoard::pointer(Host& p,UINT msg,POINT screen,int wheel) {
    if(!running_ || updating_) return;
    if(msg==WM_MOUSELEAVE && press_.window) return;
    auto h=hit(p,screen);
    if(msg==WM_MOUSEWHEEL) {
        if(press_.window) return;
        p.wheel+=wheel;
        int steps=p.wheel/WHEEL_DELTA;p.wheel%=WHEEL_DELTA;
        if(!steps) return;
        if(p.board()) changePage(p,-steps);
        else if(p.widget==W::Calendar) invoke(p,{steps>0?Action::LastMonth:Action::NextMonth},screen);
    } else if(msg==WM_MOUSEMOVE || msg==WM_MOUSELEAVE) {
        if(press_.window) {track(screen);return;}
        if(msg==WM_MOUSELEAVE) h={};
        else if(!test_) {
            TRACKMOUSEEVENT trackMouse{sizeof(trackMouse),TME_LEAVE,p.window};TrackMouseEvent(&trackMouse);
        }
        if(p.hover.type!=h.type || p.hover.index!=h.index) {p.hover=h;p.dirty=true;service();}
    } else if(msg==WM_LBUTTONDOWN) {
        cancel();
        press_={p.window,h,screen,{screen.x-p.rect.left,screen.y-p.rect.top}};
        if(!test_) {
            SetCapture(p.window);
            if((!p.board() && !options_.locked) || h.type==Action::File) SetTimer(p.window,1,16,nullptr);
        }
    } else if(msg==WM_LBUTTONUP && press_.window==p.window) {
        if(!p.board()) track(screen);
        const auto old=press_;
        cancel();
        if(old.drag) {
            auto index=board::destination(monitors_,screen);
            if(index<0) return;
            auto prefs=options_;
            prefs.slots[size_t(p.widget)]=board::pin(monitors_[index],screen,p.wide);
            save("layout",prefs.layout());return;
        }
        if(old.hit.index==h.index && old.hit.type==h.type) invoke(p,h,screen);
    } else if(msg==WM_RBUTTONUP) {cancel();context(p,h,screen);}
}
LRESULT DesktopBoard::message(Host& p,UINT msg,WPARAM wp,LPARAM lp) {
    const auto h=p.window;
    if(msg==WM_ERASEBKGND) return 1;
    if(msg==WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    if(msg==WM_PAINT) {
        PAINTSTRUCT ps{};BeginPaint(h,&ps);EndPaint(h,&ps);return 0;
    }
    if(msg==WM_CLOSE) return 0;
    if(!running_ || test_) return DefWindowProcW(h,msg,wp,lp);
    switch(msg) {
    case WM_TIMER:
        if(wp==1 && press_.window==h) {
            POINT pt{};
            if(!GetCursorPos(&pt)) cancel();
            else if(GetAsyncKeyState(VK_ESCAPE)&0x8000) cancel();
            else if(!(GetAsyncKeyState(GetSystemMetrics(SM_SWAPBUTTON)?VK_RBUTTON:VK_LBUTTON)&0x8000))
                pointer(p,WM_LBUTTONUP,pt);
            else track(pt);
        }
        return 0;
    case WM_CANCELMODE:case WM_CAPTURECHANGED:
        if(press_.window==h) cancel();
        return 0;
    case WM_MOUSEMOVE:case WM_MOUSELEAVE:case WM_LBUTTONDOWN:case WM_LBUTTONUP:case WM_RBUTTONUP:case WM_MOUSEWHEEL: {
        POINT pt{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
        if(msg!=WM_MOUSEWHEEL) ClientToScreen(h,&pt);
        pointer(p,msg,pt,GET_WHEEL_DELTA_WPARAM(wp));
        return 0;
    }
    case WM_SETCURSOR:
        if(LOWORD(lp)==HTCLIENT) {
            SetCursor(LoadCursorW(nullptr,press_.drag?IDC_SIZEALL:p.hover.type!=Action::None?IDC_HAND:IDC_ARROW));
            return TRUE;
        }
        break;
    }
    return DefWindowProcW(h,msg,wp,lp);
}
} // namespace tahoe
