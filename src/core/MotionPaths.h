#pragma once
#include "core/CloseMotion.h"

namespace tahoe::motion {

enum class Open { Classic, Soft, Rise, None };
enum class Resize { System, Smooth, Quick };
enum class Menu { Fade, Reveal, None };

inline Open opening(std::string_view id) {
    if (id=="soft") return Open::Soft;
    if (id=="rise") return Open::Rise;
    if (id=="none") return Open::None;
    return Open::Classic;
}
inline Resize sizing(std::string_view id) {
    if (id=="smooth") return Resize::Smooth;
    if (id=="quick") return Resize::Quick;
    return Resize::System;
}
inline Menu menu(std::string_view id) {
    if (id=="reveal") return Menu::Reveal;
    if (id=="none") return Menu::None;
    return Menu::Fade;
}
struct Tuning {
    double softDuration=.178, riseDuration=.214;
    double smoothDuration=.225, quickDuration=.145;
    float softScale=.966f, riseScale=.952f, maxInset=38, risePt=14;
    float menuScale=.975f, menuTravel=3;
    double themeDuration=.175;
    bool theme=true, notices=true;
    void sanitize() {
        auto bound=[](auto& v,auto lo,auto hi) { v=std::isfinite(v)?std::clamp(v,lo,hi):lo; };
        bound(softDuration,.06,.24);
        bound(riseDuration,.06,.24);
        bound(smoothDuration,.08,.275);
        bound(quickDuration,.06,smoothDuration);
        bound(softScale,.88f,1.f);
        bound(riseScale,.88f,1.f);
        bound(maxInset,0.f,64.f);
        bound(risePt,0.f,32.f);
        bound(menuScale,.92f,1.f);
        bound(menuTravel,0.f,10.f);
        bound(themeDuration,.05,.35);
    }
};
inline double unit(double t) { return std::isfinite(t)?std::clamp(t,0.,1.):0.; }
inline double smooth(double t) { t=unit(t);return t*t*(3.-2.*t); }
inline double ease(double t) {
    // Continuous velocity, no overshoot, long deceleration.
    t=unit(t);
    const double x=1.-t;
    return 1.-x*x*x*x*(1.+4.*t);
}

struct OpenPath {
    Open style=Open::Classic;
    double duration=.11;
    float start=.98f, travel=0;
    static OpenPath make(Open kind,double seconds,double classic,float w,float h,float dpi,const Tuning& k) {
        OpenPath path{kind};
        if (kind==Open::None) { path.duration=0;path.start=1;return path; }
        if (kind==Open::Classic) {
            path.duration=std::clamp(seconds,.01,.15);
            path.start=float(std::clamp(classic,.5,1.));
            return path;
        }
        const bool rise=kind==Open::Rise;
        dpi=std::clamp(dpi,.5f,6.f);
        path.duration=rise?k.riseDuration:k.softDuration;
        path.start=std::max(rise?k.riseScale:k.softScale,1.f-2*k.maxInset*dpi/std::max({1.f,w,h}));
        path.travel=rise?std::min(k.risePt*dpi,std::max(0.f,h)*.06f):0;
        return path;
    }
    WindowPose at(double age,float spring) const {
        if (style==Open::None || age>=duration || duration<=0) return {};
        if (style==Open::Classic) return {start+(1-start)*spring,1,0};
        const double t=unit(age/duration);
        const float k=float(ease(t));
        return {start+(1-start)*k,float(smooth(t/.79)),travel*(1-k)};
    }
};

struct ResizePath {
    RECT from{},to{};
    double duration=0;
    static ResizePath make(Resize kind,RECT a,RECT b,const Tuning& tuning) {
        const double seconds=kind==Resize::Smooth?tuning.smoothDuration:kind==Resize::Quick?tuning.quickDuration:0.;
        return {a,b,seconds};
    }
    RECT at(double time) const {
        if (time>=duration || duration<=0) return to;
        if (time<=0) return from;
        const double f=unit(time/duration);
        const double p=.68*ease(f)+.32*smooth(f);
        auto mix=[p](LONG a,LONG b) {return LONG(std::lround(a+(double(b)-a)*p));};
        return {mix(from.left,to.left),mix(from.top,to.top),mix(from.right,to.right),mix(from.bottom,to.bottom)};
    }
};

struct MenuPose {float scale=1,dx=0,dy=0;};
inline MenuPose menuPose(Menu kind,float amount,bool child,int side,float pivotX,float pivotY,
                         float w,float h,float dpi,const Tuning& tuning) {
    if (kind!=Menu::Reveal || w<=0 || h<=0) return {};
    const float left=1-std::clamp(amount,0.f,1.f);
    const float gap=std::min(1-tuning.menuScale,12.f*dpi/std::max(w,h))*left;
    const float slide=side*tuning.menuTravel*dpi*left;
    return {1-gap,(std::clamp(pivotX,0.f,w)-w*.5f)*gap+(child?slide:0.f),
                  (std::clamp(pivotY,0.f,h)-h*.5f)*gap+(child?0.f:slide)};
}
} // namespace tahoe::motion
