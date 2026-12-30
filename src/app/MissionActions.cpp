#include "app/App.h"
#include "core/Lang.h"
#include "platform/MissionPlacement.h"
#include "platform/Launcher.h"
#include <shobjidl.h>

namespace tahoe {
namespace {
using B=overview::Button;
using Z=overview::Zone;
std::wstring appLabel(const AppIdentity& app) {
    auto name=app.exePath;
    if(name.empty() || name.ends_with(L"\\applicationframehost.exe")) {
        name=app.aumid;
        if(auto end=name.find_first_of(L"_!");end!=name.npos) name.resize(end);
        auto start=name.find_last_of(L".");
        if(start!=name.npos) name.erase(0,start+1);
    } else {
        const auto slash=name.find_last_of(L"\\/");
        if(slash!=name.npos) name.erase(0,slash+1);
        if(name.ends_with(L".exe")) name.resize(name.size()-4);
    }
    if(name==L"explorer") return lang::tr(L"Проводник");
    if(name==L"steamwebhelper" || name==L"steam") return L"Steam";
    if(name==L"msedge") return L"Microsoft Edge";
    if(name==L"chrome") return L"Chrome";
    if(name==L"tahoeshell") return L"TahoeShell";
    if(name.empty()) return lang::tr(L"Приложение");
    CharUpperBuffW(name.data(),1);
    return name;
}
bool onDesktop(HWND h,IVirtualDesktopManager* desktop) {
    if(!h || !IsWindowVisible(h) || WindowTracker::isInvisible(h)) return false;
    DWORD cloaked=0;
    if(SUCCEEDED(DwmGetWindowAttribute(h,DWMWA_CLOAKED,&cloaked,sizeof(cloaked))) && cloaked) return false;
    BOOL here=TRUE;
    return !desktop || FAILED(desktop->IsWindowOnCurrentVirtualDesktop(h,&here)) || here!=FALSE;
}
bool freeToArrange(HWND h) {
    return placement::movable(h,true) && (GetWindowLongW(h,GWL_STYLE)&WS_THICKFRAME);
}
}
void App::bindMission() {
    MissionControl::Env env;
    env.dev=&dev_;env.cfg=&cfg_;env.icons=&icons_;
    env.request=[this]{requestFrame();};
    env.list=[this]{return missionList();};
    env.perform=[this](const auto& cmd){return missionCommand(cmd);};
    env.available=[this](B id) {
        if(id==B::Undo) return !missionUndo_.empty();
        if(id==B::Recall) return !missionSave_.empty();
        return true;
    };
    env.onOpen=[this](bool) {
        if(!quitting_ && !sessionLocked_ && ready_ && !displayUpdating_) updateLayers();
    };
    mission_.init(std::move(env));
}
void App::toggleMission() {
    if(mission_.isOpen()) {mission_.cancel();return;}
    if(!ready_ || quitting_ || sessionLocked_ || displayUpdating_ || !systemTouchAllowed() ||
       captureSessionOn_ || editingControls_ || captureState_!=CaptureState::Idle) return;
    if(expose_.isOpen()) {expose_.cancel();return;}
    missionFront_=activeAppWindow();
    menus_.closeAll(false);
    cc_.hide(false);stack_.hide(false);preview_.hide(false);
    if(trayPopup_.isOpen()) trayPopup_.hide();
    if(spotlight_.isOpen()) spotlight_.hide(false);
    if(!cfg_.theme().mission.enabled) {desktopKey(B::Desktop);return;}
    auto displays=placement::ordered(monitors_);
    auto stamp=placement::identity(displays);
    if(missionDisplays_!=stamp) {missionSave_.clear();missionUndo_.clear();}
    missionDisplays_=stamp;
    POINT cursor{};GetCursorPos(&cursor);
    HMONITOR handle=MonitorFromPoint(cursor,MONITOR_DEFAULTTOPRIMARY);
    int active=0;
    for(int i=0;i<int(displays.size());++i) if(displays[i].handle==handle) active=i;
    if(!mission_.open(std::move(displays),active,missionFront_) && !displayUpdating_ && !sessionLocked_ && ready_)
        desktopKey(B::Desktop);
}
std::vector<overview::Source> App::missionList() const {
    std::vector<overview::Source> result;
    if(!ready_ || sessionLocked_ || quitting_ || displayUpdating_ || !systemTouchAllowed()) return result;
    const auto displays=placement::ordered(monitors_);
    if(displays.empty()) return result;
    ComPtr<IVirtualDesktopManager> desktop;
    CoCreateInstance(CLSID_VirtualDesktopManager,nullptr,CLSCTX_ALL,IID_PPV_ARGS(&desktop));
    const auto tracked=tracker_.windows(); // out-of-proc COM may deliver other messages
    result.reserve(tracked.size());
    for(const auto& entry:tracked) {
        const auto w=entry.hwnd;
        DWORD pid=0;
        if(!w || !entry.created || GetWindowThreadProcessId(w,&pid)!=entry.ownerTid || pid!=entry.ownerPid || !pid || pid==GetCurrentProcessId() ||
           isConsentExe(entry.app.exePath) || !onDesktop(w,desktop.Get())) continue;
        overview::Source s;
        s.hwnd=w;s.id=entry.created;s.pid=pid;
        s.minimized=IsIconic(w)!=FALSE;
        s.active=w==missionFront_;
        auto monitor=MonitorFromWindow(w,MONITOR_DEFAULTTONEAREST);
        for(int i=0;i<int(displays.size());++i) if(displays[i].handle==monitor) s.screen=i;
        s.app=appLabel(entry.app);
        s.icon=entry.app.aumid.empty()?entry.app.exePath:L"aumid:"+entry.app.aumid;
        s.group=entry.app.aumid.empty()?stableExeKey(entry.app.exePath):entry.app.key();
        DWORD privacy=0;
        s.hidden=GetWindowDisplayAffinity(w,&privacy) && privacy!=WDA_NONE;
        if(!s.hidden) {
            wchar_t title[384]{};
            GetWindowTextW(w,title,int(std::size(title)));
            s.title=title;
            for(auto& c:s.title) if(c<32) c=L' ';
        }
        auto rect=windowVisibleRect(w,s.minimized);
        if(!IsRectEmpty(&rect)) s.aspect=float(rect.right-rect.left)/(rect.bottom-rect.top);
        s.closable=IsWindowEnabled(w) && !IsHungAppWindow(w) && !isElevatedWindow(w) &&
            !(GetClassLongPtrW(w,GCL_STYLE)&CS_NOCLOSE);
        s.movable=s.closable && (GetWindowLongW(w,GWL_STYLE)&WS_THICKFRAME);
        if(tracker_.createdOrder(w)==s.id) result.push_back(std::move(s));
    }
    return result;
}
bool App::validMissionWindow(const overview::Source& entry) const {
    auto w=entry.hwnd;
    DWORD pid=0;
    if(!w || !entry.id || !GetWindowThreadProcessId(w,&pid) || pid!=entry.pid || pid==GetCurrentProcessId() ||
       tracker_.createdOrder(w)!=entry.id || !onDesktop(w,nullptr)) return false;
    return true;
}
bool App::recallMission(std::vector<MissionPosition>& saved,bool undo) {
    if(saved.empty()) return false;
    std::vector<MissionPosition> first;
    auto copy=saved;
    for(auto& pos:copy) {
        overview::Source entry;
        entry.id=pos.id;entry.hwnd=pos.hwnd;entry.pid=pos.pid;
        if(!validMissionWindow(entry) || !freeToArrange(pos.hwnd)) continue;
        MissionPosition current{pos.hwnd,pos.pid,pos.id};
        if(!GetWindowPlacement(pos.hwnd,&current.placement)) continue;
        if(placement::restoreWindow(pos.hwnd,pos.placement)) first.push_back(current);
    }
    if(first.empty()) return false;
    if(undo) saved.clear();
    else missionUndo_=std::move(first);
    return true;
}
bool App::missionCommand(const MissionControl::Command& cmd) {
    if(!ready_ || quitting_ || sessionLocked_ || !systemTouchAllowed() || displayUpdating_ || captureSessionOn_) return false;
    const auto action=cmd.action;
    if(action==B::Desktop || action==B::NewDesktop || action==B::Next || action==B::Previous) {
        desktopKey(action);return true;
    }
    if(action==B::Card || action==B::Close || action==B::Screen) {
        if(!validMissionWindow(cmd.source)) return false;
        const HWND h=cmd.source.hwnd;
        if(action==B::Card) {activateWindow(h);return true;}
        if(action==B::Close) {
            if(!cfg_.theme().mission.close || !cmd.source.closable || !IsWindowEnabled(h) || IsHungAppWindow(h) ||
               isElevatedWindow(h) || (GetClassLongPtrW(h,GCL_STYLE)&CS_NOCLOSE)) return false;
            return PostMessageW(h,WM_CLOSE,0,0)!=FALSE;
        }
    }
    const auto displays=placement::ordered(enumerateMonitors());
    if(placement::identity(displays)!=missionDisplays_) {
        missionUndo_.clear();missionSave_.clear();
        return false;
    }
    if(action==B::Store) {
        std::vector<MissionPosition> current;
        auto list=missionList();
        for(const auto& w:list) {
            if(!w.movable || (!cfg_.theme().mission.minimized && w.minimized) || !validMissionWindow(w)) continue;
            MissionPosition item{w.hwnd,w.pid,w.id};
            if(GetWindowPlacement(w.hwnd,&item.placement)) current.push_back(item);
        }
        if(current.empty()) return false;
        missionSave_=std::move(current);return true;
    }
    if(action==B::Recall) return recallMission(missionSave_,false);
    if(action==B::Undo) return recallMission(missionUndo_,true);
    if(action!=B::Screen || cmd.screen<0 || cmd.screen>=int(displays.size()) || !cmd.source.movable ||
       !freeToArrange(cmd.source.hwnd)) return false;
    auto h=cmd.source.hwnd;
    auto& dest=displays[cmd.screen];
    MissionPosition before{h,cmd.source.pid,cmd.source.id};
    if(!GetWindowPlacement(h,&before.placement)) return false;
    if(cmd.zone==Z::Screen) {
        if(!placement::move(h,dest,true)) return false;
    } else if(!placement::tileWindow(h,dest,cmd.zone,before.placement)) return false;
    missionUndo_={before};
    return true;
}
} // namespace tahoe
