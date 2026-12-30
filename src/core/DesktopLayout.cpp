#include "core/DesktopLayout.h"
#include "core/Lang.h"
#include <map>

namespace tahoe::board {
std::wstring title(Widget t) {
    constexpr const wchar_t* names[]={L"Часы",L"Календарь",L"Сейчас играет",L"Система",L"Аккумулятор",L"Погода"};
    return size_t(t)<count?lang::tr(names[size_t(t)]):std::wstring{};
}
std::wstring cleanCity(std::wstring raw) {
    std::wstring out;
    if(raw.size()>80) return {};
    bool gap=false;
    for(wchar_t c:raw) {
        if(c==L' ') {gap=!out.empty();continue;}
        if(!IsCharAlphaNumericW(c) && c!=L'-' && c!=L'\'' && c!=L'.' && c!=L',' && c!=L'’') return {};
        if(gap) {out.push_back(L' ');gap=false;}
        out.push_back(c);
    }
    return out.size()>=2 && std::any_of(out.begin(),out.end(),[](wchar_t c){return IsCharAlphaW(c);})?out:std::wstring{};
}
Options Options::parse(const Json& j) {
    Options o;
    auto flag=[](const Json& v,bool fallback=false){return v.type()==Json::Type::Bool?v.boolean():fallback;};
    o.stacks=flag(j["stacks"]);o.widgets=flag(j["widgets"]);
    o.groupDates=j["group"].str()=="date";
    o.right=j["anchor"].str()=="right";
    o.locked=flag(j["locked"]);
    o.forecast=flag(j["forecast"]);
    o.city=cleanCity(widen(j["city"].str()));
    if(auto v=j["wall"].str();v=="sky" || v=="dawn" || v=="night") o.wall=v;
    if(auto v=j["look"].str();v=="light" || v=="dark" || v=="color") o.look=v;
    auto size=j["size"].str();
    o.size=size=="small"?.83f:size=="large"?1.22f:1;
    for(size_t i=0;i<count;++i) {
        o.enabled[i]=flag(j[ids[i]],o.enabled[i]);
        const auto& entry=j["layout"][i];
        auto& slot=o.slots[i];
        slot.wide=flag(entry["wide"],i==size_t(Widget::Media));
        if(!entry["screen"].isString() || entry["screen"].str().size()>256 || !entry["x"].isNumber() || !entry["y"].isNumber()) continue;
        const auto x=entry["x"].num(),y=entry["y"].num();
        if(x>=0 && x<=1 && y>=0 && y<=1) {
            slot.screen=widen(entry["screen"].str());
            slot.x=x;slot.y=y;
        }
    }
    return o;
}
Json Options::layout() const {
    Json a=Json::array();
    for(auto& s:slots) {
        Json row=Json::object();
        row.set("wide",Json(s.wide));
        if(!s.screen.empty() && s.x>=0 && s.y>=0) {
            row.set("screen",Json(narrow(s.screen)));row.set("x",Json(s.x));row.set("y",Json(s.y));
        }
        a.push(std::move(row));
    }
    return a;
}
namespace {
float width(RECT r) {return float(r.right-r.left);}
float height(RECT r) {return float(r.bottom-r.top);}
float distance(RECT r,float x,float y) {
    return std::hypot(x-(r.left+width(r)/2),y-(r.top+height(r)/2));
}
}
int destination(const std::vector<MonitorInfo>& monitors,POINT p) {
    int index=-1;
    float best=FLT_MAX;
    for(int i=0;i<int(monitors.size());++i) {
        const auto& r=monitors[i].rect;
        if(IsRectEmpty(&r)) continue;
        if(PtInRect(&r,p)) return i;
        auto d=std::hypot(float(std::clamp(p.x,r.left,r.right)-p.x),float(std::clamp(p.y,r.top,r.bottom)-p.y));
        if(d<best) {best=d;index=i;}
    }
    return index;
}
Slot pin(const MonitorInfo& m,POINT center,bool wide) {
    const auto& r=IsRectEmpty(&m.work)?m.rect:m.work;
    return {m.device,std::clamp((center.x-r.left)/std::max(1.,double(width(r))),0.,1.),
        std::clamp((center.y-r.top)/std::max(1.,double(height(r))),0.,1.),wide};
}
Zone usable(const MonitorInfo& m,float scale,bool stacks,bool right,int) {
    Zone z;
    if(IsRectEmpty(&m.rect) || width(m.rect)<160 || height(m.rect)<128) return z;
    RECT r{};if(!IntersectRect(&r,&m.rect,&m.work)) r=m.rect;
    const float s=z.scale=std::min({std::clamp(std::isfinite(scale)?scale:1.f,.5f,4.f),width(r)/630.f,height(r)/458.f});
    if(s<=0) return {};
    const auto side=std::lround(21*s);
    r.left+=side;r.right-=side;
    r.top=std::max(r.top+side,m.rect.top+std::lround(52*s));
    r.bottom=std::min(r.bottom-side,m.rect.bottom-std::lround(111*s));
    z.safe=z.widgets=r;
    if(stacks) {
        z.rail=r;
        if(right) {z.rail.right=r.left+std::lround(145*s);z.widgets.left=z.rail.right+side;}
        else {z.rail.left=r.right-std::lround(145*s);z.widgets.right=z.rail.left-side;}
    }
    return z;
}
std::vector<Tile> place(const std::vector<MonitorInfo>& monitors,const Options& o,Widget preferred) {
    std::vector<Tile> out;
    if(!o.anyWidgets() || monitors.empty()) return out;
    int primary=0;
    for(int i=0;i<int(monitors.size());++i) if(monitors[i].primary) {primary=i;break;}
    for(int display=0;display<int(monitors.size());++display) {
        auto& m=monitors[display];
        std::vector<int> want;
        int doubles=0;
        for(int id=0;id<int(count);++id) if(o.enabled[id]) {
            const auto& s=o.slots[id];
            int on=primary;
            if(!s.screen.empty()) for(int k=0;k<int(monitors.size());++k)
                if(monitors[k].device==s.screen) {on=k;break;}
            if(on==display) {want.push_back(id);doubles+=int(s.wide);}
        }
        if(want.empty()) continue;
        const int n=int(want.size());
        const auto z=usable(m,m.scale,o.stacks,o.right,n);
        const auto& work=IsRectEmpty(&m.work)?m.rect:m.work;
        auto r=z.widgets;
        if(IsRectEmpty(&r)) continue;
        float step=0;
        const auto pitch=179.f*z.scale*o.size;
        int cols=1,rows=1;
        for(int c=1;c<=n+doubles;++c) {
            if(doubles && c<2) continue;
            const int lines=std::max((n+doubles+c-1)/c,(doubles+std::max(1,c/2)-1)/std::max(1,c/2));
            const float a=std::min({width(r)/c,height(r)/lines,pitch});
            if(a>step) {step=a;cols=c;rows=lines;}
        }
        if(step<4) continue;
        cols=std::max(cols,int(width(r)/step));
        rows=std::max(rows,int(height(r)/step));
        const float gx=cols>1?(width(r)-step)/(cols-1):0.f;
        const float gy=rows>1?(height(r)-step)/(rows-1):0.f;
        const auto gap=step*.044f;
        std::stable_sort(want.begin(),want.end(),[&](int a,int b){
            auto rank=[&](int i) {return 4*o.slots[i].wide+2*(i==int(preferred))+(o.slots[i].x>=0);};
            return rank(a)>rank(b);
        });
        std::vector<bool> used(size_t(cols)*rows);
        for(int id:want) {
            auto& cfg=o.slots[id];
            int picked=-1;
            float best=FLT_MAX;
            RECT winner{};
            for(int y=0;y<rows;++y) for(int x=0;x<cols;++x) {
                int i=y*cols+x;
                const int col=o.right?cols-1-x:x;
                if(used[i] || (cfg.wide && (x+1==cols || used[i+1] || col%2!=(o.right?1:0)))) continue;
                RECT b{r.left+std::lround(gx*x+gap),r.top+std::lround(gy*y+gap),
                    r.left+std::lround(gx*(x+int(cfg.wide))+step-gap),r.top+std::lround(gy*y+step-gap)};
                const float score=cfg.x>=0?distance(b,work.left+float(cfg.x)*width(work),work.top+float(cfg.y)*height(work)):
                    float(col*(rows+1)+y);
                if(score<best) {best=score;picked=i;winner=b;}
            }
            if(picked<0) continue;
            used[picked]=true;
            if(cfg.wide) used[picked+1]=true;
            out.push_back({Widget(id),display,winner,height(winner)/164.f,cfg.wide});
        }
    }
    return out;
}
int dayNumber(SYSTEMTIME local) {
    local.wHour=local.wMinute=local.wSecond=local.wMilliseconds=0;
    FILETIME t{};
    if(!SystemTimeToFileTime(&local,&t)) return 0;
    return int(((uint64_t(t.dwHighDateTime)<<32)|t.dwLowDateTime)/864000000000ull);
}
Kind kind(const File& f,bool dates,int today) {
    if(f.special) return Kind::Places;
    if(dates) {
        if(!f.day || !today) return Kind::Older;
        int age=today-f.day;
        if(age<=0) return Kind::Today;
        return age==1?Kind::Yesterday:age<7?Kind::Week:age<30?Kind::Month:Kind::Older;
    }
    if(f.link) return Kind::Links;
    if(f.folder) return Kind::Folders;
    auto at=f.path.find_last_of(L'.');
    if(at==f.path.npos || f.path.size()-at>16) return Kind::Other;
    const auto ext=toLower(f.path.substr(at));
    auto in=[&](std::wstring_view all){return all.find(L" "+ext+L" ")!=all.npos;};
    if(in(L" .lnk .url .website .appref-ms ")) return Kind::Links;
    if(in(L" .jpg .jpeg .png .webp .heic .avif .bmp .ico .tiff .tif .gif .svg .dng .raw .psd ")) return Kind::Photos;
    if(in(L" .mp4 .webm .mov .m4v .avi .mkv .mpg .wmv ")) return Kind::Movies;
    if(in(L" .wav .mp3 .aac .flac .m4a .opus .ogg .wma .aif ")) return Kind::Audio;
    if(in(L" .txt .md .doc .docx .rtf .ppt .pptx .xls .xlsx .pdf .odt .ods .odp .csv .epub .pages .numbers ")) return Kind::Documents;
    if(in(L" .zip .rar .7z .tar .gz .bz2 .cab .xz .iso ")) return Kind::Archives;
    if(in(L" .exe .msi .msix .appx .msixbundle ")) return Kind::Programs;
    return Kind::Other;
}
std::wstring title(Kind k) {
    constexpr const wchar_t* labels[]={L"Папки",L"Ярлыки",L"Изображения",L"Видео",L"Аудио",L"Документы",L"Архивы",L"Программы",L"Прочее",L"Места",
                                       L"Сегодня",L"Вчера",L"За неделю",L"За месяц",L"Раньше"};
    return size_t(k)<std::size(labels)?lang::tr(labels[int(k)]):std::wstring{};
}
std::vector<Stack> collect(const std::vector<File>& files,int screen,bool dates,int day) {
    std::map<Kind,std::vector<size_t>> by;
    for(size_t i=0;i<files.size();++i) {
        auto& f=files[i];
        if(f.screen!=screen || f.name.empty() || f.path.empty()) continue;
        by[kind(f,dates,day)].push_back(i);
    }
    std::vector<Stack> out;
    for(auto& [type,idsInGroup]:by) {
        std::stable_sort(idsInGroup.begin(),idsInGroup.end(),[&](size_t l,size_t r) {
            auto& a=files[l];auto& b=files[r];
            if(a.write!=b.write) return a.write>b.write;
            return CompareStringOrdinal(a.name.c_str(),-1,b.name.c_str(),-1,TRUE)==CSTR_LESS_THAN;
        });
        out.push_back({type,std::move(idsInGroup)});
    }
    return out;
}
Layout arrange(RECT area,float scale,int items,int page,bool expanded) {
    Layout l;
    if(IsRectEmpty(&area)) return l;
    auto w=width(area),h=height(area);
    const auto s=l.scale=std::min({std::clamp(std::isfinite(scale)?scale:1.f,.1f,6.f),w/(expanded?460.f:144.f),h/260.f});
    const float ww=w/s,hh=h/s;
    auto box=[&](float x,float y,float a,float b) {return RectF{area.left+x*s,area.top+y*s,a*s,b*s};};
    const float pad=expanded?20.f:2.f;
    const float top=expanded?76.f:48.f;
    const float bottom=expanded?65.f:43.f;
    const float usableX=ww-2*pad,usableY=hh-top-bottom;
    const int cols=expanded?std::clamp(int(usableX/144),1,10):1;
    const int rows=std::clamp(int(usableY/(expanded?126:103)),1,expanded?6:12);
    const float cw=usableX/cols,ch=usableY/rows;
    l.capacity=cols*rows;
    items=std::max(0,items);
    l.pages=items?1+(items-1)/l.capacity:1;
    l.page=std::clamp(page,0,l.pages-1);
    l.start=l.page*l.capacity;
    l.panel=box(0,0,ww,hh);
    if(expanded) {
        l.back=box(18,16,42,42);
        l.caption=box(78,16,ww-258,42);
        l.openFolder=box(ww-174,17,155,40);
    } else {
        l.mode=box(3,2,ww-51,40);
        l.settings=box(ww-43,2,40,40);
    }
    for(int i=0;i<std::min(items-l.start,l.capacity);++i) {
        l.cells.push_back(box(pad+cw*(i%cols)+3,top+ch*(i/cols)+3,cw-6,ch-6));
    }
    if(l.pages>1) {
        auto cy=hh-bottom*.5f;
        l.previous=box(ww*.5f-69,cy-18,36,36);
        l.next=box(ww*.5f+33,cy-18,36,36);
    }
    return l;
}
Sky sky(float hour) {
    const float h=std::isfinite(hour)?std::fmod(std::max(hour,0.f),24.f):12;
    const float elevation=-std::cos(h*3.14159265f/12);
    const float t=std::clamp((elevation+.23f)/.72f,0.f,1.f);
    const float dawn=std::clamp(1-std::abs(elevation-.09f)*2.55f,0.f,1.f);
    auto mix=[](unsigned a,unsigned b,float f) {
        unsigned rgb=0;
        for(int i=0;i<24;i+=8) rgb|=unsigned(std::lround(float(a>>i&255)*(1-f)+float(b>>i&255)*f))<<i;
        return rgb;
    };
    auto tone=[&](unsigned night,unsigned day,unsigned sunset){return mix(mix(night,day,t),sunset,dawn);};
    return {tone(0x0d1532,0x3c89c8,0x6e6eb8),tone(0x42486c,0xd3f1f5,0xffbc8b),tone(0x263458,0x629eb9,0xa5798e),
            tone(0x10192c,0x174b64,0x382d55),tone(0xc1d1ff,0xfffced,0xffdfae),
            std::clamp((h-3.f)/18.f,.12f,.88f),.54f-.32f*elevation,t};
}
} // namespace tahoe::board
