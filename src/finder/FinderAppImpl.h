#pragma once
#include "finder/FinderApp.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "finder/FinderLink.h"
#include "finder/FinderState.h"
#include "finder/FinderWindow.h"
#include "platform/LocalPreview.h"
#include "ui/AppHost.h"
#include <dbt.h>
#include <map>
#include <set>

namespace tahoe::finder {
inline constexpr UINT kMsgClosed=WM_APP+0x320;
inline constexpr UINT kMsgMetadata=WM_APP+0x321;
inline constexpr UINT_PTR kTimerSave=20, kTimerSettle=22;
std::wstring homeFolder();

// One normal user process for the whole browser. Window records and commands
// belong to that process. Posted messages never carry owning pointers.
class FinderApp {
    friend struct FinderTestPeer;
public:
    FinderApp(const Options& options,const Names& names,HANDLE ready):o_(options),names_(names),ready_(ready) {}
    const FinderTheme& theme() const {return theme_;}
    ~FinderApp() {
        host_.shutdown();
        wins_.clear();
        thumbs_.stop();
        shell_.stop();
    }
    int run() {
        AppHost::Options ho;
        ho.configDir=o_.configDir;ho.shaderDir=o_.shaderDir;
        ho.appClass=names_.appClass.c_str();ho.title=L"Finder";ho.logTag="finder";
        ho.appearance=o_.appearance;ho.lang=o_.lang;ho.uiScale=o_.uiScale;
        host_.onMessage=[this](UINT msg,WPARAM wp,LPARAM lp,LRESULT& r){return onMessage(msg,wp,lp,r);};
        host_.onConfigReloaded=[this]{reloadTheme();};
        if(!host_.init(ho)) return 2;
        reloadTheme();
        thumbs_.start(host_.hwnd(),host_.dev().d2d.Get());shell_.start();
        sessionPath_=names_.stateFile;
        if(o_.path.empty()) restoreSession();
        if(!o_.path.empty() || wins_.empty()) {
            auto path=o_.path.empty()?homeFolder():o_.path;
            if(path.empty() || !open(path)) return 2;
        }
        saveSession(false);
        if(ready_) SetEvent(ready_);
        int code=host_.run();
        if(ready_) ResetEvent(ready_);
        saveSession(DWORD(code)!=kExitDeviceLost);
        return code;
    }
private:
    void reloadTheme() {
        auto& cfg=host_.cfg();
        theme_.read(cfg.theme().prefs,cfg.finderTheme(),cfg.finderMotion());
        thumbs_.releaseAll();
        for(auto& w:wins_) w->themeChanged();
    }
    FinderWindow* open(const std::wstring& path,const SavedWindow* place=nullptr,bool activate=true) {
        if(wins_.size()>=kWindows || quitting_) return nullptr;
        FinderEnv env;
        env.theme=&theme_;env.thumbs=&thumbs_;env.shell=&shell_;
        env.storage=appDataDir();
        env.transfer=transfer_;
        env.destination=[this](POINT pt,const std::wstring& path)->FinderWindow* {
            if(!path.empty()) return open(path);
            auto hit=WindowFromPoint(pt);
            auto top=hit?GetAncestor(hit,GA_ROOT):nullptr;
            for(auto& window:wins_) if(window->hwnd()==top && !closing_.contains(window.get())) return window.get();
            return nullptr;
        };
        if(host_.options().tool) {env.test=true;env.sandbox=o_.path;}
        env.windowClass=names_.windowClass.c_str();env.shadowClass=names_.shadowClass.c_str();env.appId=names_.appId.c_str();
        auto w=std::make_unique<FinderWindow>(env,env.test?L"":names_.windowFile);
        auto raw=w.get();
        w->setCallbacks([this,raw](std::wstring requested) {
            if(wins_.size()+requests_.queue.size()>=kWindows ||
                !requests_.put({std::move(requested),true},host_.hwnd())) raw->windowLimitReached();
        },[this,raw](bool tags) {
            for(auto& other:wins_) if(other.get()!=raw) {
                auto& files=metadata_[other.get()];files=files || tags;
            }
            if(!metadata_.empty() && !metadataPosted_) metadataPosted_=PostMessageW(host_.hwnd(),kMsgMetadata,0,0)!=FALSE;
        });
        w->activateOnShow=activate && !env.test;
        if(env.test) {w->ignoreRealMouse(true);w->animateShowClose=false;}
        if(!w->create(host_.env(raw),host_.monitorUnderCursor())) {w->destroy();return nullptr;}
        if(place && !IsRectEmpty(&place->rect)) applyPlace(*raw,*place);
        else if(!wins_.empty()) {
            auto r=wins_.back()->screenRect(),wk=w->monitor().work;
            auto rect=w->screenRect();
            LONG dx=LONG(w->pt(28));
            auto x=r.left+dx,y=r.top+dx;
            if(x>=wk.left && y>=wk.top && x+rect.right-rect.left<=wk.right && y+rect.bottom-rect.top<=wk.bottom)
                w->moveTo(x,y);
        }
        w->onClosed=[this,raw] {
            if(closing_.insert(raw).second) PostMessageW(host_.hwnd(),kMsgClosed,0,0);
        };
        w->onFolderChanged=[this,raw]{folderChanged(raw);};
        w->onFolderShown=[this]{checkSettled();};
        w->onPlaceChanged=[this]{scheduleSave();};
        wins_.push_back(std::move(w));
        host_.add(raw);
        raw->navigate(path);
        if(!env.test) raw->showWhenReady();
        scheduleSave();
        return raw;
    }
    void drainClosed() {
        auto closed=std::exchange(closing_,{});
        for(auto* w:closed) {
            auto it=std::find_if(wins_.begin(),wins_.end(),[&](auto& owner){return owner.get()==w;});
            if(it==wins_.end()) continue;
            host_.remove(w);
            navAt_.erase(w);metadata_.erase(w);
            w->destroy();wins_.erase(it);
        }
        if(wins_.empty() && requests_.queue.empty()) requestQuit();
        else if(!wins_.empty()) scheduleSave();
    }
    void dispatch() {
        while(!quitting_) {
            auto request=requests_.pop();
            if(!request) {
                if(wins_.empty()) requestQuit();
                return;
            }
            if(!request->separate) {
                if(request->path.empty()) {
                    for(auto* p:host_.zOrder()) if(p && !closing_.contains(static_cast<FinderWindow*>(p))) {
                        if(!host_.options().tool) p->activate();
                        break;
                    }
                    if(closing_.size()<wins_.size()) continue;
                }
                bool found=false;
                for(auto& w:wins_) if(!closing_.contains(w.get()) && samePath(w->folder(),request->path)) {
                    if(!host_.options().tool) w->activate();
                    found=true;break;
                }
                if(found) continue;
            }
            auto path=request->path.empty()?homeFolder():request->path;
            if(!open(path) && !wins_.empty()) {
                if(!host_.options().tool) wins_.back()->activate();
                wins_.back()->windowLimitReached();
            }
        }
    }
    void restoreSession() {
        const auto prev=readSession(sessionPath_);
        if(prev.clean || !names_.instance.empty()) return;
        const int maxFailures=std::clamp(int(std::lround(theme_.crashStrikes)),1,4);
        for(auto it=prev.windows.rbegin();it!=prev.windows.rend();++it) {
            const auto& path=it->folder;
            if(!validAddress(path) || !preview::fixedDisk(path)) continue;
            if(std::any_of(wins_.begin(),wins_.end(),[&](auto& w){return samePath(path,w->folder());})) continue;
            int recent=it->settled?0:1;
            if(recent) for(auto& [p,n]:prev.strikes) if(samePath(path,p)) {recent+=n;break;}
            if(recent>=maxFailures) continue;
            if(recent) strikes_.emplace_back(path,recent);
            // Reading contents is asynchronous, including for a missing disk.
            open(path,&*it,it+1==prev.windows.rend());
        }
    }
    void applyPlace(FinderWindow& w, const SavedWindow& p) {
        RECT r = p.rect;
        HMONITOR hm = MonitorFromRect(&r, MONITOR_DEFAULTTONULL);
        if (!hm) return;
        for (const MonitorInfo& m : enumerateMonitors()) {
            if (m.handle != hm) continue;
            const float k = host_.cfg().scaleFor(m.scale) / std::max(0.01f, p.scale);
            const LONG wd = std::lround((r.right - r.left) * k), ht = std::lround((r.bottom - r.top) * k);
            const RECT& wk = m.work;
            const LONG x = std::clamp<LONG>(r.left, wk.left, std::max(wk.left, wk.right - wd));
            const LONG y = std::clamp<LONG>(r.top, wk.top, std::max(wk.top, wk.bottom - ht));
            w.moveTo(x, y); // сначала на свой монитор (там свой масштаб), потом размер в его px
            w.setWidth(std::min<LONG>(wd, wk.right - wk.left));
            w.setHeight(std::min<LONG>(ht, wk.bottom - wk.top));
            return;
        }
    }
    // Окна — в файл через finder.stateSaveMs после последнего изменения (открыли, закрыли, перешли, сдвинули)
    void scheduleSave() {
        if (sessionPath_.empty() || sessionFinal_) return;
        SetTimer(host_.hwnd(), kTimerSave, (UINT)std::max(1.0f, theme_.stateSaveMs), nullptr);
    }

    // Окно перешло в папку (и при открытии): для защиты от падений по кругу оно снова «недавнее», пока не покажет папку и
    // не проработает с ней finder.crashSettleMs
    void folderChanged(const FinderWindow* w) {
        navAt_[w] = Nav{GetTickCount64(), false};
        if (!sessionPath_.empty() && !sessionFinal_) SetTimer(host_.hwnd(), kTimerSettle, (UINT)std::max(1.0f, theme_.crashSettleMs), nullptr);
        scheduleSave();
    }

    // Будильник «проработало» (и папка окна прочитана — onFolderShown): окну, которое показало папку и проработало с ней
    // finder.crashSettleMs, снять счёт падений её папки и записать файл (settled) — ненормальный конец после этого её не
    // задевает. Срок не вышел — будильник на ближайший; вышел, а папка ещё читается (сеть) — ждём её события, без опроса
    void checkSettled() {
        if (sessionPath_.empty() || sessionFinal_) return;
        const ULONGLONG now = GetTickCount64();
        const ULONGLONG need = (ULONGLONG)std::max(1.0f, theme_.crashSettleMs);
        ULONGLONG next = ~0ull;
        bool changed = false;
        for (auto& w : wins_) {
            auto it = navAt_.find(w.get());
            if (it == navAt_.end() || it->second.settled) continue;
            const ULONGLONG age = now - it->second.at;
            if (age < need) {
                next = std::min(next, need - age);
                continue;
            }
            if (w->folderShown()) {
                it->second.settled = true;
                changed = true;
                const auto k = std::remove_if(strikes_.begin(), strikes_.end(), [&](const auto& s) { return samePath(s.first, w->folder()); });
                if (k != strikes_.end()) {

                    strikes_.erase(k, strikes_.end());
                }
            }
        }
        if (next != ~0ull) SetTimer(host_.hwnd(), kTimerSettle, (UINT)std::max<ULONGLONG>(1, next), nullptr);
        if (changed) scheduleSave();
    }

    // clean — процесс заканчивает штатно: счёт падений сброшен. Окна — сверху вниз (как на экране)
    void saveSession(bool clean) {
        if (sessionPath_.empty() || sessionFinal_) return;
        KillTimer(host_.hwnd(), kTimerSave);
        SessionState s;
        s.clean = clean;
        if (!clean) s.strikes = strikes_;
        std::vector<FinderWindow*> order;
        for (AppWindow* a : host_.zOrder())
            for (auto& w : wins_)
                if (w.get() == a) order.push_back(w.get());
        for (auto& w : wins_)
            if (std::find(order.begin(), order.end(), w.get()) == order.end()) order.push_back(w.get());
        for (FinderWindow* w : order) {
            if(clean || !validAddress(w->folder()) || !preview::fixedDisk(w->folder())) continue;
            SavedWindow sw;
            sw.folder = w->folder();
            sw.rect = w->screenRect();
            sw.scale = w->scale();
            const auto nav = navAt_.find(w);
            sw.settled = nav != navAt_.end() && nav->second.settled;
            s.windows.push_back(std::move(sw));
        }
        if(!writeSession(sessionPath_,s)) TLOG("finder: cannot save window state (%lu)",GetLastError());
        if(clean) sessionFinal_=true;
    }
    void requestQuit() {
        if(quitting_) return;
        quitting_=true;
        if(ready_) ResetEvent(ready_);
        saveSession(true);
        host_.quit(quitCode_);
    }
    bool onMessage(UINT msg,WPARAM wp,LPARAM lp,LRESULT& r) {
        r=0;
        switch(msg) {
        case kMsgClosed:
            if(!closing_.empty()) drainClosed();
            return true;
        case kMsgMetadata: {
            metadataPosted_=false;
            auto pending=std::exchange(metadata_,{});
            for(auto& w:wins_) if(auto it=pending.find(w.get());it!=pending.end()) w->metadataChanged(it->second);
            return true;
        }
        case WM_COPYDATA: {
            const auto* data=reinterpret_cast<const COPYDATASTRUCT*>(lp);
            if(!quitting_ && data) r=requests_.accept(*data,host_.hwnd())?TRUE:FALSE;
            return true;
        }
        case WM_CLOSE:
            if(std::none_of(wins_.begin(),wins_.end(),[](auto& w){return w->busy();})) requestQuit();
            return true;
        case WM_QUERYENDSESSION:
            saveSession(false);
            r=std::none_of(wins_.begin(),wins_.end(),[](auto& w){return w->busy();});
            return true;
        case WM_ENDSESSION:
            if(wp) {if(lp&ENDSESSION_CLOSEAPP) quitCode_=int(kExitCloseApp);requestQuit();}
            return true;
        case WM_FINDER_OPEN:dispatch();return true;
        case WM_APP_ICON_READY:thumbs_.deliver();return true;
        case WM_DEVICECHANGE:
            if(wp==DBT_DEVICEARRIVAL || wp==DBT_DEVICEREMOVECOMPLETE) for(auto& w:wins_) w->reloadPlaces();
            r=TRUE;return true;
        case WM_TIMER:
            if(wp==kTimerSave || wp==kTimerSettle) {
                KillTimer(host_.hwnd(),wp);
                if(wp==kTimerSave) saveSession(false);else checkSettled();
                return true;
            }
            break;
        }
        return false;
    }
    Options o_;
    Names names_;
    HANDLE ready_=nullptr;
    AppHost host_;
    FinderTheme theme_;
    ThumbService thumbs_;
    std::shared_ptr<FileSelection> transfer_=std::make_shared<FileSelection>();
    StaThread shell_{"finder-shell"};
    std::vector<std::unique_ptr<FinderWindow>> wins_;
    std::set<FinderWindow*> closing_;
    std::map<FinderWindow*,bool> metadata_;
    bool metadataPosted_=false,quitting_=false,sessionFinal_=false;
    int quitCode_=0;
    Requests requests_;
    std::wstring sessionPath_;
    struct Nav {ULONGLONG at;bool settled;};
    std::map<const FinderWindow*,Nav> navAt_;
    std::vector<std::pair<std::wstring,int>> strikes_;
};
} // namespace tahoe::finder
