#pragma once
#include "common.h"

namespace tahoe::appframe {
inline float scale(RECT work,float requested,float minWidth,float minHeight) {
    float w=float(std::max(1L,work.right-work.left)),h=float(std::max(1L,work.bottom-work.top));
    return std::max(.1f,std::min({requested,w/std::max(1.f,minWidth),h/std::max(1.f,minHeight)}));
}
inline RECT fit(RECT r,RECT work,float scale,float minWidth,float minHeight,bool keepInside=true) {
    auto axis=[&](LONG& from,LONG& to,LONG start,LONG end,float minimum) {
        LONG available=std::max(1L,end-start);
        LONG limit=std::min(available,std::max(1L,LONG(std::ceil(minimum*scale))));
        LONG size=std::clamp(to-from,limit,available);
        if(keepInside) from=std::clamp(from,start,std::max(start,end-size));
        to=from+size;
    };
    axis(r.left,r.right,work.left,work.right,minWidth);
    axis(r.top,r.bottom,work.top,work.bottom,minHeight);
    return r;
}
} // namespace tahoe::appframe
