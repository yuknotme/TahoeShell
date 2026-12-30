#include "platform/DisplayPlacement.h"
#include "platform/Launcher.h"

namespace tahoe::placement {
std::vector<MonitorInfo> ordered(std::vector<MonitorInfo> list) {
    std::stable_sort(list.begin(),list.end(),[](const auto& x,const auto& y) {
        if(x.primary!=y.primary) return x.primary;
        if(x.rect.left!=y.rect.left) return x.rect.left<y.rect.left;
        if(x.rect.top!=y.rect.top) return x.rect.top<y.rect.top;
        return x.device<y.device;
    });
    return list;
}
uint64_t identity(const std::vector<MonitorInfo>& list) {
    uint64_t value=1469598103934665603ull;
    auto add=[&](uint64_t v){value=(value^v)*1099511628211ull;};
    for(const auto& m:list) {
        add(uintptr_t(m.handle));add(m.dpi);add(m.primary);
        for(auto c:m.device) add(c);
        for(auto r:{m.work,m.rect}) {add(r.left);add(r.right);add(r.top);add(r.bottom);}
    }
    return value;
}
RECT project(RECT old,const MonitorInfo& from,const MonitorInfo& dest,bool resizable) {
    const auto src=IsRectEmpty(&from.work)?from.rect:from.work;
    const auto out=IsRectEmpty(&dest.work)?dest.rect:dest.work;
    if(IsRectEmpty(&old) || IsRectEmpty(&src) || IsRectEmpty(&out)) return {};
    const auto factor=resizable?std::clamp(double(dest.dpi)/std::max(1u,from.dpi),.125,8.):1.;
    auto axis=[factor,resizable](LONG a,LONG b,LONG m,LONG n,LONG l,LONG r) {
        const double w=b-double(a),slack=n-double(m)-w;
        const double fraction=slack>0?std::clamp((a-double(m))/slack,0.,1.):.5;
        const auto size=resizable?std::lround(std::clamp(w*factor,1.,r-double(l))):b-a;
        const auto pos=l+std::lround(std::max(0.,r-double(l)-size)*fraction);
        return std::pair{pos,pos+size};
    };
    auto x=axis(old.left,old.right,src.left,src.right,out.left,out.right);
    auto y=axis(old.top,old.bottom,src.top,src.bottom,out.top,out.bottom);
    return {x.first,y.first,x.second,y.second};
}
bool movable(HWND w,bool allowMinimized) {
    DWORD pid=0;
    if(!w || !GetWindowThreadProcessId(w,&pid) || pid==GetCurrentProcessId() ||
       !IsWindowVisible(w) || (!allowMinimized && IsIconic(w)) || !IsWindowEnabled(w) ||
       GetAncestor(w,GA_ROOT)!=w || IsHungAppWindow(w) || isElevatedWindow(w)) return false;
    const auto style=GetWindowLongW(w,GWL_STYLE),ex=GetWindowLongW(w,GWL_EXSTYLE);
    return !(style&WS_CHILD) && !(ex&(WS_EX_NOACTIVATE|WS_EX_TRANSPARENT)) &&
           ((style&WS_CAPTION)==WS_CAPTION || (style&WS_THICKFRAME));
}
bool move(HWND w,const MonitorInfo& dest,bool allowMinimized) {
    if(!movable(w,allowMinimized)) return false;
    const auto origin=MonitorFromWindow(w,MONITOR_DEFAULTTONEAREST);
    MONITORINFO target{sizeof(target)};
    if(!origin || !dest.handle || !GetMonitorInfoW(dest.handle,&target) ||
       !EqualRect(&dest.rect,&target.rcMonitor) || !EqualRect(&dest.work,&target.rcWork)) return false;
    if(origin==dest.handle) return true;
    const auto live=enumerateMonitors();
    auto from=std::find_if(live.begin(),live.end(),[&](const auto& m){return m.handle==origin;});
    if(from==live.end() || std::none_of(live.begin(),live.end(),[&](const auto& m) {
        return m.handle==dest.handle && m.device==dest.device && m.dpi==dest.dpi;
    })) return false;
    const bool resize=GetWindowLongW(w,GWL_STYLE)&WS_THICKFRAME;
    const bool tool=GetWindowLongW(w,GWL_EXSTYLE)&WS_EX_TOOLWINDOW;
    if(IsZoomed(w) || IsIconic(w)) {
        WINDOWPLACEMENT wp{sizeof(wp)};
        if(!GetWindowPlacement(w,&wp)) return false;
        const auto normal=placementOnScreen(wp.rcNormalPosition,from->rect,from->work,tool);
        auto result=project(normal,*from,dest,resize);
        if(IsRectEmpty(&result)) return false;
        if(!tool) OffsetRect(&result,dest.rect.left-dest.work.left,dest.rect.top-dest.work.top);
        wp.rcNormalPosition=result;
        wp.ptMaxPosition={-1,-1};
        wp.flags|=WPF_ASYNCWINDOWPLACEMENT;
        return SetWindowPlacement(w,&wp)!=FALSE;
    }
    RECT r{};
    if(!GetWindowRect(w,&r)) return false;
    const auto result=project(r,*from,dest,resize);
    if(IsRectEmpty(&result)) return false;
    return SetWindowPos(w,nullptr,result.left,result.top,result.right-result.left,result.bottom-result.top,
                        SWP_NOACTIVATE|SWP_NOZORDER|SWP_NOOWNERZORDER|SWP_ASYNCWINDOWPOS|(resize?0:SWP_NOSIZE))!=FALSE;
}
} // namespace tahoe::placement
