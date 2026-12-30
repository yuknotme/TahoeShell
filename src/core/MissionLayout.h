#pragma once
#include "common.h"
#include "platform/Monitors.h"

namespace tahoe::overview {
using Key=uint64_t;
struct Source {
    Key id=0;
    HWND hwnd=nullptr;
    DWORD pid=0;
    int screen=0;
    std::wstring app,group,title,icon;
    float aspect=1.5f;
    bool minimized=false,active=false,hidden=false,movable=true,closable=true;
};
struct Group {
    std::vector<size_t> indices;
};
struct Filter {
    bool grouped=false,minimized=true,unified=false;
    std::wstring query,application;
};
std::vector<Group> collect(const std::vector<Source>& sources,const Filter& filter,int display);
struct Cell {
    RectF panel,preview,close,label;
};
enum class Button {None,All,Apps,Back,Desktop,Previous,Next,NewDesktop,Store,Recall,Undo,PageUp,PageDown,
                   Screen,Search,Clear,Exit,Card,Close};
struct Hit {
    Button button=Button::None;
    int display=-1,index=-1;
    Key id=0;
    bool operator==(const Hit&) const=default;
};
struct Action {Button button;RectF box;int index=-1;};
struct Layout {
    float scale=1;
    int cols=1,capacity=1,pages=1,page=0,start=0;
    RectF top,header,content,footer,search,pager;
    std::vector<Cell> cells;
    std::vector<Action> buttons;
};
Layout arrange(float width,float height,float scale,int count,int requestedPage,int screens,bool back,bool clear);
RectF fit(RectF area,float aspect);
enum class Zone {None,Screen,Left,Right,Fill,TopLeft,TopRight,BottomLeft,BottomRight};
Zone dropZone(POINT p,RECT area,bool different);
RECT tile(RECT area,Zone zone);
int neighbor(const Layout& layout,int current,int dx,int dy);
float smooth(double t);
} // namespace tahoe::overview
