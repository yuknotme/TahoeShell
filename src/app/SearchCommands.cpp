#include "app/App.h"
#include "core/Focus.h"
#include "core/Lang.h"
#include "core/Paths.h"
#include "platform/DisplayPlacement.h"
#include "platform/ShelfExport.h"
#include "ui/MenuActions.h"

namespace tahoe {
void App::bindSearchTools() {
    if(!systemTouchAllowed() || opts_.noUser) return;
    spotlight_.context=[this]{return searchContext();};
    spotlight_.perform=[this](const auto& command,const auto& snapshot){return performSearchCommand(command,snapshot);};
    spotlight_.onShelf=[this](const std::wstring& path) {
        if(!ready_ || quitting_ || sessionLocked_) return;
        if(!island_.acceptSearchFile(path)) searchFeedback(lang::tr(L"Не удалось добавить на полку"));
    };
    spotlight_.onPreview=[this](const std::wstring& path) {
        if(!ready_ || quitting_ || sessionLocked_) return;
        POINT c{};
        GetCursorPos(&c);
        if(auto* bar=barAt(c)) quickLook_.openFor({path},bar->monitor(),shelfops::convertible(path)?&icons_:nullptr);
    };
    spotlight_.feedback=[this](std::wstring text){searchFeedback(std::move(text));};
    spotlight_.startTools(appDataDir());
}
void App::searchFeedback(std::wstring text) {
    if(!ready_ || quitting_ || sessionLocked_ || !systemTouchAllowed() || text.empty()) return;
    if(cfg_.theme().island.enabled) island_.showHud(Island::Hud::Info,0,false,text,IslandIcon::Inbox);
    else tray_.notice(text);
}
spot::Snapshot App::searchContext() const {
    spot::Snapshot s;
    if(sessionLocked_ || quitting_ || !systemTouchAllowed()) return s;
    const auto& t=cfg_.theme().island;
    s.timer=t.enabled && t.timer;
    s.shelf=t.enabled && t.shelf;
    s.usingTimer=island_.hasTimer();
    s.busy=island_.busyForUpdate();
    s.shelfToken=island_.shelfToken();
    s.shelfName=island_.shelfTitle();
    s.unpinned=unsigned(island_.removableItems());
    s.sound=audio_.supported();
    s.volume=int(std::lround(100*audio_.volume()));
    s.brightness=brightness_.supported();
    s.light=int(std::lround(100*brightness_.brightness()));
    const auto displays=placement::ordered(monitors_);
    s.displayToken=placement::identity(displays);
    for(const auto& m:displays) {
        auto label=std::to_wstring(m.rect.right-m.rect.left)+L" × "+std::to_wstring(m.rect.bottom-m.rect.top);
        if(m.primary) label+=L"  ·  "+lang::tr(L"Основной экран");
        s.displays.push_back(std::move(label));
    }
    DWORD pid=0;
    s.canMove=!displayUpdating_ && searchPid_ && searchOrder_ && searchTarget_ &&
        GetWindowThreadProcessId(searchTarget_,&pid) && pid==searchPid_ &&
        tracker_.createdOrder(searchTarget_)==searchOrder_ && placement::movable(searchTarget_);
    if(s.canMove) s.windowToken=searchOrder_;
    s.powerLeft=searchPower_.remaining(GetTickCount64());
    return s;
}
bool App::performSearchCommand(const spot::Plan& p,const spot::Snapshot& shown) {
    using Op=spot::Op;
    if(!ready_ || quitting_ || sessionLocked_ || !systemTouchAllowed() || opts_.noUser) return false;
    if(p.op!=Op::CancelPower && (!cfg_.theme().spotlight.commands || !cfg_.theme().spotlightResults.actions)) return false;
    if(!spot::sameTargets(p,shown,searchContext())) return false;
    const auto screens=placement::ordered(monitors_);
    for(auto& step:p.steps) if(step.op==Op::Move) {
        // Detect a hotplug even before WM_DISPLAYCHANGE's debounce has elapsed.
        auto live=placement::ordered(enumerateMonitors());
        if(placement::identity(live)!=shown.displayToken) return false;
    }
    bool focusChanged=false;
    auto apply=[&](const spot::Step& step) {
        const auto n=step.amount;
        switch(step.op) {
        case Op::Volume:
            audio_.setVolume(std::clamp(n+(step.relative?shown.volume:0),0,100)/100.f);break;
        case Op::Brightness:
            brightness_.setBrightness(std::clamp(n+(step.relative?shown.light:0),0,100)/100.f);break;
        case Op::Mute:case Op::Unmute:
            audio_.setMuted(step.op==Op::Mute);break;
        case Op::Focus:
            cfg_.setUser(focus::key,Json(n?double(focus::now()+n):0.));
            focusChanged=true;break;
        case Op::Timer:return island_.startSearchTimer(n);
        case Op::Watch:island_.openStopwatch();break;
        case Op::ClearShelf:return island_.clearCurrentShelf(shown.shelfToken);
        case Op::Move:
            return n>0 && n<=int(screens.size()) && tracker_.createdOrder(searchTarget_)==shown.windowToken &&
                   placement::move(searchTarget_,screens[n-1]);
        case Op::Power:
            if(!searchPower_.start(n,GetTickCount64())) return false;
            if(!SetTimer(wnd_,kTimerSearchPower,UINT(n*1000),nullptr)) {searchPower_.cancel();return false;}
            searchFeedback(lang::trf(L"Выключение через {0}",{spot::duration(n)}));break;
        case Op::CancelPower:
            KillTimer(wnd_,kTimerSearchPower);searchPower_.cancel();
            searchFeedback(lang::tr(L"Выключение отменено"));break;
        default:return false;
        }
        return true;
    };
    size_t done=0;
    for(auto& step:p.steps) {
        if(!apply(step)) break;
        ++done;
    }
    if(focusChanged) reloadConfig();
    if(done!=p.steps.size()) {
        if(!done) return false;
        searchFeedback(lang::trf(L"Выполнено действий {0} из {1}",{std::to_wstring(done),std::to_wstring(p.steps.size())}));
    } else if(p.op==Op::Recipe || p.op==Op::Focus || p.op==Op::ClearShelf) {
        if(std::none_of(p.steps.begin(),p.steps.end(),[](const auto& s){return s.op==Op::Timer || s.op==Op::Watch;}))
            searchFeedback(lang::tr(L"Готово"));
    } else if(p.op==Op::Brightness && cfg_.theme().island.enabled) {
        island_.showHud(Island::Hud::Brightness,brightness_.brightness(),false,L"");
    } else if((p.op==Op::Volume || p.op==Op::Mute || p.op==Op::Unmute) && cfg_.theme().island.enabled) {
        island_.showHud(Island::Hud::Volume,audio_.volume(),audio_.muted(),audio_.deviceName());
    }
    return true;
}
void App::searchPowerDue() {
    const uint64_t now=GetTickCount64(),due=searchPower_.due;
    KillTimer(wnd_,kTimerSearchPower);
    if(!due) return;
    if(now<due) {
        if(!SetTimer(wnd_,kTimerSearchPower,UINT(due-now),nullptr)) searchPower_.cancel();
        return;
    }
    if(!searchPower_.consume(now) || !ready_ || quitting_ || sessionLocked_ || !systemTouchAllowed() || opts_.noUser) return;
    const bool busy=spotlight_.toolsBusy();
    spotlight_.syncTools();
    if(now-due>30000 || captureState_!=CaptureState::Idle || recorder_.busy() || island_.busyForUpdate() ||
       busy || !cfg_.theme().spotlight.commands || !cfg_.theme().spotlightResults.actions) {
        searchFeedback(lang::tr(L"Выключение отменено"));return;
    }
    if(!requestPowerOff()) searchFeedback(lang::tr(L"Windows отклонила выключение"));
}
} // namespace tahoe
