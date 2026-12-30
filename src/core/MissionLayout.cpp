#include "core/MissionLayout.h"

namespace tahoe::overview {
std::vector<Group> collect(const std::vector<Source>& sources,const Filter& f,int screen) {
    std::vector<Group> out;
    std::unordered_map<std::wstring,size_t> byApp;
    const auto query=toLower(f.query);
    for(size_t n=0;n<sources.size();++n) {
        const auto& s=sources[n];
        if(!s.id || (!f.unified && s.screen!=screen) || (!f.minimized && s.minimized) ||
           (!f.application.empty() && s.group!=f.application)) continue;
        if(!query.empty() && toLower(s.app).find(query)==query.npos &&
            (s.hidden || toLower(s.title).find(query)==query.npos)) continue;
        if(f.grouped && f.application.empty() && !s.group.empty()) {
            auto [it,first]=byApp.emplace(s.group,out.size());
            if(!first) {
                auto& group=out[it->second].indices;
                if(s.active || (sources[group[0]].minimized && !s.minimized)) group.insert(group.begin(),n);
                else group.push_back(n);
                continue;
            }
        }
        out.push_back({{n}});
    }
    return out;
}
RectF fit(RectF box,float aspect) {
    if(box.w<=0 || box.h<=0) return {};
    aspect=std::isfinite(aspect)?std::clamp(aspect,.05f,20.f):1.f;
    const float w=std::min(box.w,box.h*aspect),h=w/aspect;
    return {box.cx()-w*.5f,box.cy()-h*.5f,w,h};
}
Layout arrange(float width,float height,float scale,int count,int requestedPage,int screens,bool back,bool clear) {
    Layout o;
    if(!std::isfinite(width) || !std::isfinite(height) || width<10 || height<10) return o;
    const auto s=o.scale=std::min({std::clamp(std::isfinite(scale)?scale:1.f,.5f,5.f),width/760.f,height/510.f});
    const float w=width/s,h=height/s,m=std::clamp(w*.036f,24.f,82.f);
    auto box=[&](float x,float y,float a,float b){return RectF{x*s,y*s,a*s,b*s};};
    auto button=[&](Button type,float x,float y,float a,float b,int id=-1) {
        o.buttons.push_back({type,box(x,y,a,b),id});
    };
    const auto right=w-m;
    o.top=box(m,18,w-2*m,40);
    o.header=box(m,74,w-2*m,36);
    o.content=box(m,131,w-2*m,h-207);
    o.footer=box(m,h-55,w-2*m,36);
    button(Button::Exit,right-36,20,36,36);
    button(Button::NewDesktop,right-86,20,36,36);
    button(Button::Next,right-130,20,36,36);
    button(Button::Desktop,right-285,20,151,36);
    button(Button::Previous,right-325,20,36,36);
    float left=m;
    if(back) {button(Button::Back,m,74,150,36);left+=166;}
    else {
        button(Button::All,m,74,107,36);
        button(Button::Apps,m+111,74,143,36);
        left+=270;
    }
    const float searchWidth=std::clamp((right-left)*.49f,200.f,325.f);
    o.search=box(right-searchWidth,74,searchWidth,36);
    if(clear) button(Button::Clear,right-33,77,30,30);
    button(Button::Search,right-searchWidth,74,searchWidth-(clear?34:0),36);
    const float free=right-searchWidth-left-14;
    if(screens>1) {
        const int visible=std::min(screens,std::max(0,int(free/43)));
        float position=left+(free-visible*43)*.5f;
        for(int i=0;i<visible;++i) button(Button::Screen,position+i*43,74,39,36,i);
    }
    button(Button::Store,m,h-55,128,36);
    button(Button::Recall,m+134,h-55,130,36);
    button(Button::Undo,m+270,h-55,40,36);
    const float cw=w-2*m,ch=h-207;
    const int maxCols=std::clamp(int((cw+18)/245),2,5);
    const int maxRows=std::clamp(int((ch+18)/195),1,4);
    o.capacity=std::min(15,maxCols*maxRows);
    count=std::max(0,count);
    o.pages=count?1+(count-1)/o.capacity:1;
    o.page=std::clamp(requestedPage,0,o.pages-1);
    o.start=o.page*o.capacity;
    if(o.pages>1) {
        button(Button::PageUp,right-152,h-55,36,36);
        button(Button::PageDown,right-36,h-55,36,36);
        o.pager=box(right-116,h-55,80,36);
    }
    const auto shown=std::min(count-o.start,o.capacity);
    if(!shown) return o;
    const auto gap=std::clamp(w*.015f,15.f,28.f);
    float best=0,bw=0,bh=0;
    int rows=1;
    for(int cols=1;cols<=std::min(maxCols,shown);++cols) {
        const int r=(shown+cols-1)/cols;
        if(r>maxRows) continue;
        const float a=(cw-(cols-1)*gap)/cols;
        const float b=(ch-(r-1)*gap)/r;
        const auto thumb=fit({0,0,a-16,b-57},1.57f);
        const float score=thumb.w*thumb.h*(1-.035f*(r*cols-shown));
        if(score>best) {best=score;o.cols=cols;rows=r;bw=a;bh=b;}
    }
    bw=std::min({bw,930.f,std::max(240.f,(bh-53.f)*2.1f+16.f)});
    bh=std::min({bh,630.f,bw*.82f+56});
    const float top=131+(ch-(rows*bh+(rows-1)*gap))*.5f;
    for(int i=0;i<shown;++i) {
        const int row=i/o.cols,col=i%o.cols;
        const int n=std::min(o.cols,shown-row*o.cols);
        const auto x=(w-n*bw-(n-1)*gap)*.5f+col*(bw+gap);
        const auto y=top+row*(bh+gap);
        o.cells.push_back({box(x,y,bw,bh),box(x+8,y+8,bw-16,bh-58),
            box(x+bw-40,y+bh-42,32,32),box(x+47,y+bh-48,bw-93,44)});
    }
    return o;
}
int neighbor(const Layout& layout,int now,int dx,int dy) {
    if(layout.cells.empty()) return -1;
    if(now<0 || now>=int(layout.cells.size())) return 0;
    const auto& r=layout.cells[now].panel;
    int target=now;
    float best=FLT_MAX;
    for(int i=0;i<int(layout.cells.size());++i) {
        const auto& c=layout.cells[i].panel;
        const auto x=c.cx()-r.cx(),y=c.cy()-r.cy();
        const auto advance=x*dx+y*dy,cross=std::abs(x*dy-y*dx);
        if(advance<1 || (dx && cross>r.h*.5f)) continue;
        const auto score=advance+2*cross;
        if(score<best) {best=score;target=i;}
    }
    return target;
}
Zone dropZone(POINT p,RECT area,bool different) {
    if(IsRectEmpty(&area) || !PtInRect(&area,p)) return Zone::None;
    float x=(p.x-area.left)/float(area.right-area.left),y=(p.y-area.top)/float(area.bottom-area.top);
    if(x<.18f) return y<.24f?Zone::TopLeft:y>.76f?Zone::BottomLeft:Zone::Left;
    if(x>.82f) return y<.24f?Zone::TopRight:y>.76f?Zone::BottomRight:Zone::Right;
    if(y<.16f) return Zone::Fill;
    return different?Zone::Screen:Zone::None;
}
RECT tile(RECT area,Zone zone) {
    if(IsRectEmpty(&area)) return {};
    const LONG x=area.left+(area.right-area.left)/2,y=area.top+(area.bottom-area.top)/2;
    switch(zone) {
    case Zone::TopLeft:return {area.left,area.top,x,y};
    case Zone::TopRight:return {x,area.top,area.right,y};
    case Zone::BottomLeft:return {area.left,y,x,area.bottom};
    case Zone::BottomRight:return {x,y,area.right,area.bottom};
    case Zone::Left:return {area.left,area.top,x,area.bottom};
    case Zone::Right:return {x,area.top,area.right,area.bottom};
    case Zone::Fill:return area;
    default:return {};
    }
}
float smooth(double t) {
    const float a=std::clamp(float(t),0.f,1.f);
    return a*a*a*(a*(a*6-15)+10);
}
} // namespace tahoe::overview
