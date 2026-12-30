#pragma once
#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <string_view>

namespace tahoe::watch {
// Each frame is a pure function of the monotonic clock. No queued tweens, no
// drift when a frame is skipped. Carry only after the actual boundary.
struct Digits {
    std::array<wchar_t,24> buffer{};
    unsigned first=unsigned(buffer.size());
    void put(wchar_t c) {buffer[--first]=c;}
    void pair(uint64_t v) {put(wchar_t(L'0'+v%10));put(wchar_t(L'0'+v/10%10));}
    explicit Digits(uint64_t tenths) {
        put(wchar_t(L'0'+tenths%10));put(L',');
        const auto sec=tenths/10;
        pair(sec%60);put(L':');pair(sec/60%60);
        if(auto hours=sec/3600) {
            put(L':');
            do {put(wchar_t(L'0'+hours%10));hours/=10;} while(hours);
        }
    }
    std::wstring_view text() const {return {buffer.data()+first,buffer.size()-first};}
    wchar_t column(size_t fromRight) const {
        return fromRight<buffer.size()-first?buffer[buffer.size()-1-fromRight]:L' ';
    }
};
inline uint64_t milliseconds(double elapsed) {
    return uint64_t(std::clamp(std::isfinite(elapsed)?elapsed:0.,0.,1e11)*1000.+1e-6);
}
struct Frame {
    Digits previous,current;
    float progress,carry;
    uint64_t millis;
    static float ease(float t) {
        t=std::clamp(t,0.f,1.f);
        return t*t*(3.f-2.f*t)+.85f*t*t*(1.f-t)*(1.f-t);
    }
    Frame(double elapsed,bool moving):Frame(milliseconds(elapsed),moving,0){}
private:
    Frame(uint64_t ms,bool moving,int)
        :previous(ms>=1000?ms/1000*10-1:0),current(ms/100),progress(1),carry(1),millis(ms) {
        if(moving && ms>=100) {
            // Never cross the next boundary. Whole seconds get their own gentler curve.
            progress=ease(float(ms%100)/92.f);
            if(ms>=1000) carry=ease(float(ms%1000)/186.f);
        }
    }
public:
    wchar_t oldDigit(size_t i) const {
        if (i) return previous.column(i);
        return wchar_t(L'0'+(millis/100+9)%10);
    }
    float phase(size_t i) const {return i?carry:progress;}
};
} // namespace tahoe::watch
