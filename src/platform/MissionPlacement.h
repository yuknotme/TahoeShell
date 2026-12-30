#pragma once
#include "core/MissionLayout.h"
#include "platform/DisplayPlacement.h"

namespace tahoe::placement {
// Callers revalidate the tracker generation, PID, window permissions and desktop before moving.
inline bool restoreWindow(HWND h,WINDOWPLACEMENT saved) {
    if(!IsWindow(h) || saved.length!=sizeof(saved) || IsRectEmpty(&saved.rcNormalPosition)) return false;
    if(saved.showCmd==SW_SHOWNORMAL) saved.showCmd=SW_SHOWNOACTIVATE;
    if(saved.showCmd==SW_SHOWMINIMIZED) saved.showCmd=SW_SHOWMINNOACTIVE;
    saved.flags|=WPF_ASYNCWINDOWPLACEMENT;
    return SetWindowPlacement(h,&saved)!=FALSE;
}
inline bool tileWindow(HWND h,const MonitorInfo& dest,overview::Zone zone,const WINDOWPLACEMENT& before) {
    if(!IsWindow(h) || before.length!=sizeof(before)) return false;
    auto area=overview::tile(dest.work,zone);
    if(IsRectEmpty(&area)) return false;
    if(IsZoomed(h) || IsIconic(h)) {
        auto after=before;
        after.flags=WPF_ASYNCWINDOWPLACEMENT;
        after.showCmd=IsIconic(h)?SW_SHOWMINNOACTIVE:SW_SHOWNOACTIVATE;
        if(!(GetWindowLongW(h,GWL_EXSTYLE)&WS_EX_TOOLWINDOW))
            OffsetRect(&area,dest.rect.left-dest.work.left,dest.rect.top-dest.work.top);
        after.rcNormalPosition=area;after.ptMaxPosition={-1,-1};
        return SetWindowPlacement(h,&after)!=FALSE;
    }
    return SetWindowPos(h,nullptr,area.left,area.top,area.right-area.left,area.bottom-area.top,
                        SWP_ASYNCWINDOWPOS|SWP_NOACTIVATE|SWP_NOZORDER|SWP_NOOWNERZORDER)!=FALSE;
}
} // namespace tahoe::placement
