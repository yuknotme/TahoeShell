#pragma once
#include "common.h"

namespace tahoe::finder {
enum class ViewStyle {Icons,List,Columns,Gallery};
inline bool picture(const std::wstring& ext) {
    static constexpr std::wstring_view formats=L" .png .jpg .jpeg .heic .heif .gif .bmp .webp .avif .tiff .tif .ico .jpe .jfif .dng ";
    return ext.size()>1 && ext.size()<=9 && formats.find(L" "+ext+L" ")!=formats.npos;
}
inline bool readable(const std::wstring& ext) {
    static constexpr std::wstring_view formats=L" .txt .md .csv .tsv .log .ini .json .cpp .h .py .css .html .xml .yaml .toml .js .ts .yml .rs .cs .java .sql .toml .tsx .jsx ";
    return ext.size()>1 && ext.size()<=9 && formats.find(L" "+ext+L" ")!=formats.npos;
}

// Coordinates in the content pane, excluding the sidebar. All cells are
// implicit, so the number of files cannot inflate layout or hit-test storage.
struct BrowserLayout {
    ViewStyle style=ViewStyle::List;
    RectF tabs{},bar{},body{},before{},main{},after{},art{},strip{},details{};
    float scale=1,step=1,cellW=1,docHeight=0,limit=0;
    int count=0,columns=1,rows=0,film=1,first=0,selected=0;
    static BrowserLayout make(ViewStyle mode,float width,float height,float s,float toolbar,float header,
                              int count,int current,bool manyTabs,bool parent,bool inspect) {
        BrowserLayout a;
        a.scale=s=std::max(.1f,s);
        a.count=std::max(0,count);
        a.selected=std::clamp(current,0,std::max(0,count-1));
        a.style=mode=inspect?ViewStyle::Gallery:mode;
        width=std::max(1.f,width);
        a.tabs={0,toolbar,width,manyTabs?std::round(32*s):0.f};
        a.bar={0,a.tabs.bottom(),width,std::round(35*s)};
        const float top=a.bar.bottom()+(mode==ViewStyle::List?header:0);
        a.body={0,top,width,std::max(1.f,height-top)};
        float pad=std::min(width*.035f,s*13);
        a.main={pad,top,width-pad*2,a.body.h};
        if(mode==ViewStyle::Icons) {
            a.columns=std::max(1,int(a.main.w/(123*s)));
            a.step=std::round(126*s);
            a.cellW=a.main.w/a.columns;
            a.rows=(a.count+a.columns-1)/a.columns;
            a.docHeight=a.rows*a.step+pad;
            a.main.y+=pad*.5f;a.main.h-=pad*.5f;
        } else if(mode==ViewStyle::Columns) {
            a.step=std::round(28*s);
            a.rows=a.count;
            a.docHeight=a.rows*a.step+pad;
            const bool left=parent && width>=660*s;
            const float side=left?std::min(width*.29f,272*s):0;
            const float middle=left?std::min(width*.315f,306*s):width*.48f;
            const float room=std::max(1.f,a.body.h-2*s);
            if(left) a.before={0,top,side,room};
            a.main={side,top,middle,room};
            a.after={side+middle,top,width-side-middle,room};
            a.cellW=middle;
        } else if(mode==ViewStyle::Gallery) {
            const bool info=!inspect && width>=720*s && a.body.h>=342*s;
            const float aside=info?std::min(238*s,width*.26f):0.f;
            const float filmH=inspect?0.f:std::min(105*s,a.body.h*.31f);
            a.strip={pad,top+a.body.h-filmH,width-2*pad,filmH};
            a.film=std::max(1,int(a.strip.w/(90*s)));
            if(a.film>1 && a.film%2==0) --a.film;
            a.first=std::clamp(a.selected-a.film/2,0,std::max(0,a.count-a.film));
            a.cellW=a.strip.w/a.film;
            a.step=std::max(1.f,filmH);
            a.art={0,top,width-aside,a.body.h-filmH};
            if(info) a.details={a.art.right(),top,aside,a.art.h};
            a.docHeight=0;
            a.rows=1;
        }
        a.limit=std::max(0.f,a.docHeight-a.body.h);
        return a;
    }
    RectF cell(int index,float scroll=0) const {
        if(index<0 || index>=count) return {};
        if(style==ViewStyle::Gallery) {
            if(index<first || index>=first+film || !strip.h) return {};
            return {strip.x+(index-first)*cellW,strip.y,cellW,strip.h};
        }
        return {main.x+(index%columns)*cellW,float(main.y+double(index/columns)*step-scroll),cellW,step};
    }
    int hit(float x,float y,float scroll=0) const {
        const bool gallery=style==ViewStyle::Gallery;
        auto bounds=gallery?strip:main;
        if(!bounds.contains(x,y) || bounds.h<=0 || cellW<=0 || step<=0) return -1;
        int col=int((x-bounds.x)/cellW);
        if(col<0 || col>=(gallery?film:columns)) return -1;
        int index=gallery?first+col:int((double(y)-bounds.y+scroll)/step)*columns+col;
        return index>=0 && index<count && cell(index,scroll).contains(x,y)?index:-1;
    }
    float reveal(int i,float current) const {
        if(i<0 || i>=count || style==ViewStyle::Gallery) return 0;
        // The document can exceed the exact integer range of a float. Form
        // coordinates relative to the viewport, rounding towards visibility.
        double top=double(i/columns)*step;
        double bottom=top+main.y+step-body.bottom();
        float s=std::clamp(current,0.f,limit);
        if(top<s) {
            s=float(top);
            if(s>top) s=std::nextafter(s,0.f);
        } else if(bottom>s) {
            s=float(bottom);
            if(s<bottom) s=std::nextafter(s,limit);
        }
        return std::clamp(s,0.f,limit);
    }
};
} // namespace tahoe::finder
