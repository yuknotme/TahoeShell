#pragma once
#include "common.h"
#include <chrono>

namespace tahoe::shelf {
constexpr unsigned boards=3;
constexpr size_t capacity=200;
constexpr size_t undoLimit=24;
inline const wchar_t* title(unsigned index) {return index==1?L"Работа":index==2?L"Личное":L"Основная";}
inline int64_t now() {return std::chrono::duration_cast<std::chrono::seconds>(std::chrono::system_clock::now().time_since_epoch()).count();}
inline int64_t life(std::string_view value) {return value=="hour"?3600:value=="day"?86400:value=="week"?604800:0;}
inline bool expired(int64_t created,int64_t age,int64_t time,bool pinned) {
    return !pinned && age>0 && created>0 && time>=created && time-created>=age;
}

// Наблюдатель движения уже есть в InputHooks. Никаких таймеров в ожидании,
// сообщений на каждое движение, хранения трасс или подавления ввода.
class Shake {
    struct Axis {
        int sign=0;
        LONG edge=0,base=0;
        unsigned turns=0;
        DWORD first=0,last=0;
        void reset(LONG position,DWORD t){sign=0;edge=base=position;turns=0;first=last=t;}
        bool push(LONG pos,DWORD time,int step) {
            if(time-last>240 || time-first>760 || std::abs(double(pos)-edge)>step*9) {
                reset(pos,time);return false;
            }
            if(!sign) {
                if(std::abs(double(pos)-base)<step) return false;
                sign=pos>base?1:-1;edge=pos;last=time;return false;
            }
            if((double(pos)-edge)*sign>0) {
                edge=pos;
                if(std::abs(double(edge)-base)>step*6) {turns=0;base=edge;first=time;}
                return false;
            }
            if((double(edge)-pos)*sign<step || time-last<25) return false;
            sign=-sign;edge=pos;last=time;
            return ++turns>=3 && time-first>=125 && std::abs(double(pos)-base)<=step*5;
        }
    } x_,y_;
    bool held_=false;
    int step_=42;
public:
    void begin(POINT p,DWORD time,UINT dpi=96) {
        step_=int(std::clamp(dpi,96u,240u)*38/96);
        held_=true;x_.reset(p.x,time);y_.reset(p.y,time);
    }
    bool update(POINT p,DWORD time) {
        if(!held_) return false;
        if(!x_.push(p.x,time,step_) && !y_.push(p.y,time,step_)) return false;
        held_=false;return true;
    }
    void end() {held_=false;}
};

inline RECT nearCursor(POINT p,RECT work,float scale) {
    const int m=std::max(4,int(std::round(10*scale))),gap=int(14*scale);
    const int w=std::clamp(int(314*scale),1,std::max(1,int(work.right-work.left)-2*m));
    const int h=std::clamp(int(116*scale),1,std::max(1,int(work.bottom-work.top)-2*m));
    const int x=p.x+gap+w<=work.right-m?p.x+gap:p.x-gap-w;
    const int y=p.y-h/2;
    const int left=std::clamp(x,int(work.left+m),std::max(int(work.left)+m,int(work.right)-m-w));
    const int top=std::clamp(y,int(work.top+m),std::max(int(work.top)+m,int(work.bottom)-m-h));
    return {left,top,left+w,top+h};
}
} // namespace tahoe::shelf
