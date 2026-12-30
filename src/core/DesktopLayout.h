#pragma once
#include "common.h"
#include "core/Json.h"
#include "platform/Monitors.h"
#include <array>

namespace tahoe::board {
enum class Widget {Clock,Calendar,Media,System,Battery,Weather,Count};
constexpr size_t count=size_t(Widget::Count);
inline constexpr const char* ids[]={"clock","calendar","media","system","battery","weather"};
std::wstring title(Widget type);
struct Slot {
    std::wstring screen;
    double x=-1,y=-1;
    bool wide=false;
    bool operator==(const Slot&) const=default;
};
struct Options {
    bool stacks=false,widgets=false,groupDates=false,locked=false,right=false;
    bool forecast=false;
    std::array<bool,count> enabled{true,true,false,false,false,false};
    std::array<Slot,count> slots{};
    std::wstring city;
    std::string wall="system",look="auto";
    float size=1;
    bool operator==(const Options&) const=default;
    bool shows(Widget t) const { return widgets && size_t(t)<count && enabled[size_t(t)]; }
    bool anyWidgets() const {return widgets && std::any_of(enabled.begin(),enabled.end(),[](bool b){return b;});}
    bool useWeather() const {return shows(Widget::Weather) && forecast && !city.empty();}
    static Options parse(const Json& data);
    Json layout() const;
};
std::wstring cleanCity(std::wstring raw);
struct Tile {
    Widget type=Widget::Count;
    int screen=0;
    RECT bounds{};
    float scale=1;
    bool wide=false;
};
struct Zone {
    RECT safe{},widgets{},rail{};
    float scale=1;
};
Zone usable(const MonitorInfo& m,float scale,bool stacks,bool right,int widgetCount);
std::vector<Tile> place(const std::vector<MonitorInfo>& monitors,const Options& options,Widget preferred=Widget::Count);
Slot pin(const MonitorInfo& m,POINT center,bool wide);
int destination(const std::vector<MonitorInfo>& monitors,POINT p);
enum class Kind {Folders,Links,Photos,Movies,Audio,Documents,Archives,Programs,Other,Places,
                 Today,Yesterday,Week,Month,Older};
struct File {
    std::wstring name,path;
    int screen=0;
    int day=0;
    ULONGLONG write=0;
    bool folder=false,link=false,special=false,local=false;
    bool operator==(const File&) const=default;
};
int dayNumber(SYSTEMTIME local);
Kind kind(const File& file,bool dates,int today);
std::wstring title(Kind kind);
struct Stack {Kind type;std::vector<size_t> items;};
std::vector<Stack> collect(const std::vector<File>& files,int screen,bool dates,int day);
struct Layout {
    RectF panel,settings,back,previous,next,caption,openFolder,mode;
    std::vector<RectF> cells;
    int start=0,capacity=1,page=0,pages=1;
    float scale=1;
};
Layout arrange(RECT area,float scale,int items,int page,bool expanded);
struct Sky {unsigned top,horizon,sea,coast,sun; float sunX,sunY,light;};
Sky sky(float hour);
} // namespace tahoe::board
