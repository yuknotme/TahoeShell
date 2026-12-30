#include "ui/MissionControl.h"
#include "core/Lang.h"
#include "design/Design.h"

namespace tahoe {
namespace {
using Ink=D2D1_COLOR_F;
using B=overview::Button;
using Z=overview::Zone;
RectF shrink(RectF r,float x,float y) {return {r.x+x,r.y+y,r.w-2*x,r.h-2*y};}
std::wstring zoneTitle(Z zone) {
    switch(zone) {
    case Z::Screen:return lang::tr(L"Перенести на экран");
    case Z::Left:return lang::tr(L"Левая половина");
    case Z::Right:return lang::tr(L"Правая половина");
    case Z::Fill:return lang::tr(L"Заполнить рабочую область");
    case Z::BottomLeft:case Z::TopLeft:case Z::TopRight:case Z::BottomRight:return lang::tr(L"Четверть экрана");
    default:return lang::tr(L"К краю, в угол или на другой экран");
    }
}
}
void MissionControl::paint(Page& p,ID2D1RenderTarget* d,float intro,bool snapshot) {
    const auto& m=monitors_[p.screen];
    const auto& a=p.layout;
    const float s=a.scale,w=float(m.rect.right-m.rect.left),h=float(m.rect.bottom-m.rect.top);
    const bool dark=env_.cfg->isDark();
    const auto color=[](UINT32 rgb,float alpha=1.f)->Ink{return D2D1::ColorF(rgb,alpha);};
    const auto fg=dark?0xffffff:0x142034;
    const auto base=dark?0x111827:0xd8e4f3;
    const auto active=dark?0x81bcff:0x006ace;
    const auto paper=dark?0xffffff:0x101d35;
    d->SetTransform(D2D1::Matrix3x2F::Identity());
    d->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
    d->Clear(color(base));
    ComPtr<ID2D1SolidColorBrush> br;
    if(!snapshot) br=p.brush;
    if(!br) d->CreateSolidColorBrush(color(fg),&br);
    if(!br) return;
    auto round=[&](RectF r,float radius,Ink c,float stroke=0.f) {
        if(r.w<=0 || r.h<=0) return;
        const float rad=std::min({radius*s,r.w*.5f,r.h*.5f});
        auto geom=D2D1::RoundedRect(toD2D(r),rad,rad);
        br->SetColor(c);
        if(stroke>0) d->DrawRoundedRectangle(geom,br.Get(),stroke*s);
        else d->FillRoundedRectangle(geom,br.Get());
    };
    auto line=[&](float x1,float y1,float x2,float y2,Ink c,float sw) {
        br->SetColor(c);d->DrawLine({x1,y1},{x2,y2},br.Get(),sw*s);
    };
    auto glow=[&](float cx,float cy,float radiusX,float radiusY,UINT32 hue,float strength) {
        D2D1_GRADIENT_STOP stops[]{{0,color(hue,strength)},{1,color(hue,0)}};
        ComPtr<ID2D1GradientStopCollection> gradients;
        ComPtr<ID2D1RadialGradientBrush> g;
        if(SUCCEEDED(d->CreateGradientStopCollection(stops,2,&gradients)) &&
            SUCCEEDED(d->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties({cx,cy},{0,0},radiusX,radiusY),gradients.Get(),&g)))
            d->FillRectangle({0,0,w,h},g.Get());
    };
    glow(.18f*w,-.1f*h,.85f*w,.96f*h,dark?0x395d87:0x83b7e3,.6f);
    glow(w,.72f*h,.59f*w,.91f*h,dark?0x554b84:0xb9b5ee,.44f);
    glow(.05f*w,h,.58f*w,.63f*h,dark?0x0a3948:0xa1d6d0,.5f);

    auto label=[&](std::wstring value,RectF box,float size,Ink ink,DWRITE_FONT_WEIGHT weight=DWRITE_FONT_WEIGHT_MEDIUM,
                   TextAlign align=TextAlign::Center) {
        if(box.w<1 || box.h<1 || value.empty()) return;
        auto key=std::to_wstring(int(box.w*8))+L"/"+std::to_wstring(int(box.h*8))+L"/"+std::to_wstring(int(size*10))+
            L"/"+std::to_wstring(int(weight))+L"/"+std::to_wstring(int(align))+L"/"+value;
        if(p.text.size()>240) p.text.clear();
        auto& layout=p.text[key];
        if(!layout) {
            auto font=design().font(size,s,weight,align);
            layout=design().layoutRaw(font,value,box.w,box.h);
            if(!layout) return;
            layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            ComPtr<IDWriteInlineObject> ellipsis;
            env_.dev->dwrite->CreateEllipsisTrimmingSign(font.format.Get(),&ellipsis);
            DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER};
            layout->SetTrimming(&trim,ellipsis.Get());
        }
        br->SetColor(ink);
        d->DrawTextLayout({box.x,box.y},layout.Get(),br.Get(),D2D1_DRAW_TEXT_OPTIONS_CLIP);
    };
    auto arrow=[&](RectF r,float dir,Ink ink) {
        const float cx=r.cx()+dir*.6f*s,cy=r.cy();
        line(cx-dir*3*s,cy-6*s,cx+dir*3*s,cy,ink,1.8f);
        line(cx-dir*3*s,cy+6*s,cx+dir*3*s,cy,ink,1.8f);
    };
    auto cross=[&](RectF r,Ink c,bool plus=false) {
        const float q=(plus?6.5f:4.3f)*s;
        if(plus) {line(r.cx()-q,r.cy(),r.cx()+q,r.cy(),c,1.8f);line(r.cx(),r.cy()-q,r.cx(),r.cy()+q,c,1.8f);}
        else {line(r.cx()-q,r.cy()-q,r.cx()+q,r.cy()+q,c,1.7f);line(r.cx()-q,r.cy()+q,r.cx()+q,r.cy()-q,c,1.7f);}
    };
    auto icon=[&](const Source& src,RectF box) {
        const auto it=p.icons.find(src.icon);
        if(!snapshot && it!=p.icons.end() && it->second.bitmap) {
            d->DrawBitmap(it->second.bitmap.Get(),toD2D(box));return;
        }
        constexpr unsigned accents[]={0x2d80c9,0x9674d8,0x179179,0xca6958,0x3974b6,0xb45383};
        unsigned sum=0;
        for(auto c:src.group) sum=sum*31+c;
        round(box,box.w/s*.25f,color(accents[sum%std::size(accents)]));
        auto c=src.app.empty()?L"•":src.app.substr(0,1);
        label(c,box,box.h*.5f/s,color(0xffffff),DWRITE_FONT_WEIGHT_SEMI_BOLD);
    };
    const float left=a.top.x;
    const float mid=a.top.cy();
    const auto titleColor=color(fg,.97f);
    round({left,mid-s*12,12*s,24*s},3,color(fg,.86f));
    round({left+15*s,mid-s*12,13*s,10*s},3,color(fg,.86f));
    round({left+15*s,mid+1*s,13*s,11*s},3,color(fg,.53f));
    label(L"Mission Control",{left+40*s,a.top.y,204*s,a.top.h},23,titleColor,DWRITE_FONT_WEIGHT_SEMI_BOLD,TextAlign::Leading);
    auto displayName=lang::trf(L"Экран {0}",{std::to_wstring(p.screen+1)});
    if(filter_.unified) displayName=lang::tr(L"Все экраны");
    const float subtitleWidth=a.top.w-565*s;
    if(subtitleWidth>0) {
        auto subtitle=displayName;
        if(subtitleWidth>=225*s) subtitle+=L"   ·   "+std::to_wstring(m.rect.right-m.rect.left)+L" × "+std::to_wstring(m.rect.bottom-m.rect.top);
        label(subtitle,{left+226*s,a.top.y,subtitleWidth,a.top.h},14,color(fg,.7f),DWRITE_FONT_WEIGHT_MEDIUM,TextAlign::Leading);
    }
    auto hovered=[&](B type,int index=-1){return hover_.display==p.slot && hover_.button==type && hover_.index==index;};
    auto field=a.search;
    round(field,18,color(paper,.095f));
    if(searchFocus_ || !filter_.query.empty()) round(field,18,color(active,.83f),1.4f);
    float glassX=field.x+18*s,glassY=field.cy()-s;
    br->SetColor(color(fg,.76f));d->DrawEllipse(D2D1::Ellipse({glassX,glassY},5.6f*s,5.6f*s),br.Get(),1.55f*s);
    line(glassX+3.8f*s,glassY+3.8f*s,glassX+8*s,glassY+8*s,color(fg,.76f),1.8f);
    label(filter_.query.empty()?lang::tr(L"Поиск окон"):filter_.query,{field.x+34*s,field.y,field.w-66*s,field.h},14,
          color(fg,filter_.query.empty()?.64f:1.f),DWRITE_FONT_WEIGHT_MEDIUM,TextAlign::Leading);
    for(auto& b:a.buttons) {
        const auto type=b.button;
        if(type==B::Search) continue;
        const bool hover=hovered(type,b.index);
        const bool down=hover && pressed_==hover_;
        const bool selected=(type==B::All && !filter_.grouped) || (type==B::Apps && filter_.grouped) ||
            (type==B::Screen && (drag_.id?drag_.target==b.index:!filter_.unified && p.screen==b.index));
        const bool enabled=type==B::PageUp?a.page>0:type==B::PageDown?a.page+1<a.pages:
             (type!=B::Recall && type!=B::Undo) || !env_.available || env_.available(type);
        auto rect=b.box;
        const float alpha=enabled?1.f:.34f;
        auto ink=color(selected?0xffffff:fg,alpha);
        if(type!=B::Clear) {
            const float radius=(type==B::Screen?11.f:18.f);
            round(rect,radius,selected?color(0x166ed4,down?.77f:.98f):
                  color(paper,alpha*(down?.3f:hover?.2f:.105f)));
            round(shrink(rect,.5f*s,.5f*s),radius,color(fg,alpha*.08f),1.f);
        }
        std::wstring name;
        switch(type) {
        case B::All:name=lang::tr(L"Все окна");break;
        case B::Apps:name=lang::tr(L"По приложениям");break;
        case B::Back:name=lang::tr(L"‹  К группам");break;
        case B::Store:name=lang::tr(L"Запомнить");break;
        case B::Recall:name=lang::tr(L"Вернуть окна");break;
        case B::Desktop:name=lang::tr(L"Рабочие столы");break;
        case B::Previous:case B::PageUp:arrow(rect,-1,ink);break;
        case B::Next:case B::PageDown:arrow(rect,1,ink);break;
        case B::Exit:case B::Clear:cross(rect,ink);break;
        case B::NewDesktop:cross(rect,ink,true);break;
        case B::Screen:name=std::to_wstring(b.index+1);break;
        case B::Undo: {
            auto x=rect.cx(),y=rect.cy();
            line(x-8*s,y-3*s,x-3*s,y-8*s,ink,1.65f);line(x-8*s,y-3*s,x-3*s,y+2*s,ink,1.65f);
            line(x-8*s,y-3*s,x+4*s,y-3*s,ink,1.65f);line(x+4*s,y-3*s,x+8*s,y,ink,1.65f);
            line(x+8*s,y,x+8*s,y+4*s,ink,1.65f);line(x+8*s,y+4*s,x+4*s,y+7*s,ink,1.65f);
            line(x+4*s,y+7*s,x-3*s,y+7*s,ink,1.65f);break;
        }
        default:break;
        }
        if(!name.empty()) label(name,shrink(rect,6*s,0),13.5f,ink,DWRITE_FONT_WEIGHT_SEMI_BOLD);
    }
    if(a.pages>1) label(std::to_wstring(a.page+1)+L" / "+std::to_wstring(a.pages),a.pager,14,titleColor);
    if(a.cells.empty()) {
        label(lang::tr(filter_.query.empty()?L"Здесь нет окон":L"Ничего не найдено"),
               {a.content.x,a.content.cy()-40*s,a.content.w,39*s},22,titleColor,DWRITE_FONT_WEIGHT_SEMI_BOLD);
        label(lang::tr(!filter_.query.empty()?L"Esc — очистить поиск":
              monitors_.size()>1 && !filter_.unified?L"Сюда можно перетащить окно с другого экрана":L"Esc — выйти из обзора"),
              {a.content.x,a.content.cy()+3*s,a.content.w,28*s},15,color(fg,.66f));
    }
    for(int i=0;i<int(a.cells.size());++i) {
        const auto& c=a.cells[i];
        const auto& g=p.groups[a.start+i].indices;
        const auto& item=windows_[g.front()];
        const auto tile=cellAt(p.slot,i);
        const bool group=g.size()>1,selected=selection_.id==item.id;
        const bool focus=selected && !drag_.id;
        const float k=1-intro;
        const auto panel=shrink(c.panel,c.preview.w*.027f*k,c.preview.h*.027f*k);
        const auto frame=shrink(c.preview,c.preview.w*.027f*k,c.preview.h*.027f*k);
        for(int j=3;j>0;--j) {
            auto shadow=shrink(panel,-s*j,-s*j);
            shadow.y+=s*j*1.35f;
            round(shadow,20.f+j,color(0x020918,(dark?.05f:.028f)*(4-j)));
        }
        if(group) {
            for(int j=2;j>=1;--j) {
                RectF stack{panel.x+j*13*s,panel.y-j*3.6f*s,panel.w-26*j*s,24*s};
                round(stack,14,color(dark?0x8391aa:0xffffff,.27f*j));
            }
        }
        round(panel,19,color(dark?0x263347:0xf7faff,.975f));
        round(panel,19,focus?color(active):color(fg,.13f),focus?2.6f:1.f);
        round(frame,12,color(dark?0x0e1623:0xe0e7f1));
        if(!p.thumbs.contains(item.id) || snapshot || drag_.id) {
            const float side=std::min({frame.w*.38f,frame.h*.45f,66*s});
            auto logo=RectF{frame.cx()-side/2,frame.cy()-side/2-10*s,side,side};
            icon(item,logo);
            std::wstring why=item.hidden?lang::tr(L"Предпросмотр скрыт"):item.app;
            label(why,{frame.x+8*s,logo.bottom()+4*s,frame.w-16*s,22*s},13,color(fg,.68f));
        }
        icon(item,{panel.x+12*s,panel.bottom()-41*s,30*s,30*s});
        auto ident=group||item.title.empty()||item.hidden?item.app:item.title;
        auto detail=group?std::to_wstring(g.size())+L" "+lang::plural(int(g.size()),L"окно",L"окна",L"окон",L"window",L"windows"):
            item.app==ident?lang::tr(L"Окно"):item.app;
        if(item.minimized && !group) detail+=L"  ·  "+lang::tr(L"Свёрнуто");
        if(filter_.unified && !group && monitors_.size()>1) detail+=L"  ·  "+lang::trf(L"Экран {0}",{std::to_wstring(item.screen+1)});
        label(ident,{c.label.x,panel.bottom()-45*s,c.label.w,22*s},14,color(fg),DWRITE_FONT_WEIGHT_SEMI_BOLD,TextAlign::Leading);
        label(detail,{c.label.x,panel.bottom()-25*s,c.label.w,17*s},12.2f,color(fg,.68f),DWRITE_FONT_WEIGHT_MEDIUM,TextAlign::Leading);
        if(group) {
            round(c.close,16,color(paper,.12f));arrow(c.close,1,titleColor);
        } else if(canClose(tile)) {
            const bool hover=hovered(B::Close,i);
            round(shrink(c.close,3*s,3*s),16,hover?color(0xe44a42):color(paper,focus?.14f:.07f));
            cross(c.close,hover?color(0xffffff):color(fg,focus?.86f:.63f));
        }
    }

    auto hint=status_;
    if(hint.empty()) {
        const auto control=hover_.display==p.slot?hover_.button:B::None;
        switch(control) {
        case B::Previous:hint=lang::tr(L"Предыдущий рабочий стол");break;
        case B::Next:hint=lang::tr(L"Следующий рабочий стол");break;
        case B::NewDesktop:hint=lang::tr(L"Создать рабочий стол");break;
        case B::Desktop:hint=lang::tr(L"Открыть представление задач Windows");break;
        case B::Store:hint=lang::tr(L"Запомнить расположение открытых окон");break;
        case B::Recall:hint=lang::tr(L"Восстановить расположение открытых окон");break;
        case B::Undo:hint=lang::tr(L"Отменить перемещение · Ctrl+Z");break;
        case B::Close:hint=lang::tr(L"Закрыть окно · Ctrl+W");break;
        case B::Screen:hint=lang::tr(filter_.unified?L"Переместить выбранное окно":L"Перейти на экран или перетащить сюда окно");break;
        default:hint=lang::tr(L"Tab — выбрать    Enter — открыть    Esc — назад");break;
        }
    }
    auto footer=a.footer;
    footer.x+=322*s;footer.w-=(a.pages>1?494:322)*s;
    label(hint,footer,13.3f,color(fg,.78f),DWRITE_FONT_WEIGHT_MEDIUM,a.pages>1?TextAlign::Center:TextAlign::Trailing);
    if(drag_.id) {
        auto rect=overview::tile(m.work,drag_.zone);
        if(drag_.zone==Z::Screen) rect=m.work;
        if(p.screen==drag_.target && !IsRectEmpty(&rect)) {
            RectF target{float(rect.left-m.rect.left),float(rect.top-m.rect.top),float(rect.right-rect.left),float(rect.bottom-rect.top)};
            target=shrink(target,9*s,9*s);
            round(target,22,color(0x197ef6,.2f));round(target,22,color(active,.96f),3.f);
        }
        if(PtInRect(&m.rect,drag_.screen)) {
            auto msg=zoneTitle(drag_.zone);
            if(drag_.zone==Z::Screen) msg+=L" "+std::to_wstring(drag_.target+1);
            RectF bubble{std::clamp(float(drag_.screen.x-m.rect.left)-154*s,10*s,w-318*s),
                         std::clamp(float(drag_.screen.y-m.rect.top)+18*s,10*s,h-52*s),308*s,42*s};
            round(bubble,19,color(0x0b203d,.96f));round(bubble,19,color(0xffffff,.22f),1);
            label(msg,bubble,14,color(0xffffff),DWRITE_FONT_WEIGHT_SEMI_BOLD);
        }
    }
}
} // namespace tahoe
