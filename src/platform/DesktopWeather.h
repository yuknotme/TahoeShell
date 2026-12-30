#pragma once
#include "core/DesktopLayout.h"
namespace tahoe::board {
struct Weather {
    enum State {Unavailable,UnknownCity,Ready,Loading};
    State state=Unavailable;
    std::wstring city;
    int temperature=0,code=0;
    bool day=false;
};
using Fetch=std::function<std::string(const wchar_t* host,const std::wstring& path)>;
Weather fetchWeather(const std::wstring& city,bool english,const std::atomic<bool>& canceled,Fetch mock={});
std::wstring condition(int code);
} // namespace tahoe::board
