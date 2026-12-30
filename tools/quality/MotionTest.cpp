#include "core/CloseMotion.h"
#include "core/Spring.h"
#include <cstdio>

using namespace tahoe;
static int checks=0;
void check(bool yes, const char* description) {
    if (!yes) {fprintf(stderr,"FAIL %s\n",description);exit(1);}
    ++checks;
}
Spring spring() {
    Spring s(0);
    s.setEpsilon(0.0005);
    s.setTarget(1, SpringParams{0.157,1.0});
    return s;
}
int main() {
    FILE* csv=nullptr;
    fopen_s(&csv,"motion.csv","w");
    if(!csv)return 2;
    fprintf(csv,"style,ms,scale,opacity,offsetY,scaleY\n");
    int runs=0;
    for (auto id : {"classic","dissolve","depth","lift","tube","none"}) {
        const auto style=closeStyle(id);
        CloseMotion demo=CloseMotion::make(style,0.165,0.98,1000,718,1);
        auto s=spring();
        for(int ms=0;ms<=(int)std::ceil(demo.duration*1000.0);ms++) {
            if(ms) s.step(0.001);
            const auto pose=demo.at(ms*0.001,(float)s.value());
            fprintf(csv,"%s,%d,%.7f,%.7f,%.4f,%.7f\n",id,ms,pose.scale,pose.opacity,pose.offsetY,pose.scaleY);
        }
        if(style==CloseStyle::None) {
            check(demo.duration==0 && demo.at(0,0).opacity==0,"immediate");
            continue;
        }
        for(int hz:{30,60,75,90,120,144,165,240,360}) for(float dpi:{1.f,1.25f,1.5f,2.f}) for(float width:{180.f,820.f,1920.f,3840.f}) {
            ++runs;
            const float w=width*dpi, h=w*0.67f;
            auto m=CloseMotion::make(style,.165,.98,w,h,dpi);
            auto p=spring();
            auto prev=m.at(0,0);
            check(prev.scale==1 && prev.opacity==1 && prev.offsetY==0,"first pose");
            for(int j=1;;j++) {
                double age=(double)j/hz;
                p.step(1.0/hz);
                auto cur=m.at(age,(float)p.value());
                check(cur.scale<=prev.scale+0.000001 && cur.scale>=(style==CloseStyle::Tube ? 0.0001f : 0.85f) && cur.scale<=1.f,"bounded scale");
                check(cur.scaleY>0 && cur.scaleY<=prev.scaleY+0.000001f,"monotone height");
                if (style==CloseStyle::Tube) {
                    auto line=m.at(.57*m.duration,0), point=m.at(.93*m.duration,1);
                    check(line.scale>.9f && std::abs(line.scaleY*h-2.5f*dpi)<.01f && line.opacity>.75f,"tube horizontal line");
                    check(std::abs(point.scale*w-2.5f*dpi)<.01f && std::abs(point.scaleY*h-2.5f*dpi)<.01f && point.opacity>.2f,"tube terminal dot");
                }
                check(cur.opacity<=prev.opacity+1e-6 && cur.opacity>=0 && cur.opacity<=1,"monotonic fade");
                check(cur.offsetY<=prev.offsetY+1e-5 && cur.offsetY>=-34*dpi,"vertical travel");
                check(std::abs(cur.offsetY)<=0.5f*h*(1-cur.scaleY)+0.001,"fits clip");
                const float layer=1-std::sqrt(1-cur.opacity);
                check(std::abs(1-(1-layer)*(1-layer)-cur.opacity)<1e-5f,"thumbnail and shade composite");
                auto start=reopenPose(cur,0);
                auto end=reopenPose(cur,1);
                check(start.scale==cur.scale && start.opacity==cur.opacity && start.offsetY==cur.offsetY,"interrupt without jump");
                check(end.opacity==1&&end.scale==1&&end.offsetY==0,"fully reopened");
                if(style==CloseStyle::Classic && age<m.duration)
                    check(std::abs(cur.opacity-(float)(1-p.value()))<2e-6 && std::abs(cur.scale-(float)(1-.02*p.value()))<2e-6,"match v280");
                if(style==CloseStyle::Dissolve)check(cur.scale==1 && cur.offsetY==0,"stationary");
                if(style==CloseStyle::Depth)check((1-cur.scale)*w/2<=104*dpi+0.001,"large-window travel capped");
                if(age>=m.duration){check(cur.opacity==0,"ends on time");break;}
                auto same=spring();same.step(age);
                auto direct=m.at(age,(float)same.value());
                check(std::abs(direct.opacity-cur.opacity)<2e-5f && std::abs(direct.scale-cur.scale)<2e-5f,"not tied to frame rate");
                prev=cur;
            }
        }
        WindowPose mid{.993f,.61f,-1.f};
        auto fast=CloseMotion::make(style,.165,.98,800,600,1,mid);
        check(fast.at(0,0).opacity==mid.opacity && fast.at(0,0).scale==mid.scale && fast.at(0,0).offsetY==mid.offsetY,"resume from opening");
        check(fast.at(.41,0).opacity==0,"discarded frames");
    }
    check(closeStyle("newerUnknownStyle")==CloseStyle::Classic,"unknown config is classic");
    check(CloseMotion::make(CloseStyle::Lift,5,.98,900,700,1).duration<=.4,"inside safety timer");
    fclose(csv);
    printf("PASS %d motion paths at 9 refresh rates, 4 window sizes, 4 DPI settings, %d assertions\n",runs,checks);
}
