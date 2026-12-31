#include "finder/FinderWindow.h"
#include "finder/BrowserCommands.h"
#include "core/Lang.h"
#include "platform/FileTags.h"
#include "platform/LocalPreview.h"
#include "design/Design.h"
#include "render/Draw2D.h"

namespace tahoe::finder {
namespace {
struct Clip {
    ID2D1DeviceContext* dc;
    Clip(ID2D1DeviceContext* d,RectF r):dc(d) {
        dc->PushAxisAlignedClip(D2D1::RectF(r.x,r.y,r.right(),r.bottom()),D2D1_ANTIALIAS_MODE_ALIASED);
    }
    ~Clip() {dc->PopAxisAlignedClip();}
};
Color fade(Color c,float f) {c.a*=f;return c;}
}

void FinderWindow::label(ID2D1DeviceContext* d,const std::wstring& value,RectF r,float size,Color color,
                         TextAlign align,bool strong,int lines,bool extension) {
    if(value.empty() || r.w<=1 || r.h<=1) return;
    const auto f=font(size,strong?DWRITE_FONT_WEIGHT_SEMI_BOLD:DWRITE_FONT_WEIGHT_REGULAR,align);
    if(lines==1 && !extension) {
        design().drawTextRaw(d,f,value,D2D1::RectF(r.x,r.y,r.right(),r.bottom()),brush(color));
        return;
    }
    auto text=design().layoutRaw(f,value,r.w,r.h);
    if(!text) return;
    if(lines>1) text->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    text->SetParagraphAlignment(lines>1?DWRITE_PARAGRAPH_ALIGNMENT_NEAR:DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER,extension?UINT32('.'):0u,extension?1u:0u};
    text->SetTrimming(&trim,ellipsisFor(f));
    d->DrawTextLayout(D2D1::Point2F(r.x,r.y),text.Get(),brush(color),D2D1_DRAW_TEXT_OPTIONS_CLIP);
}

void FinderWindow::badges(ID2D1DeviceContext* d,unsigned tags,float x,float y,float radius) {
    unsigned drawn=0;
    for(auto tag:filetags::palette) {
        if(tags&1u) {
            auto c=tag.color;
            auto center=D2D1::Point2F(x,y);
            if(drawn) d->FillEllipse(D2D1::Ellipse(center,radius*1.14f,radius*1.14f),brush(FC().stripe));
            d->FillEllipse(D2D1::Ellipse(center,radius,radius),brush({float(c>>16)/255.f,float((c>>8)&255)/255.f,float(c&255)/255.f,1}));
            x-=radius*1.42f;if(++drawn>=3) break;
        }
        tags>>=1;if(!tags) break;
    }
}

void FinderWindow::drawItemImage(ID2D1DeviceContext* d,const Item& it,RectF box,bool large) {
    auto px=std::min(box.w,box.h);
    if(px<1) return;
    auto* image=picture(it.ext) && px>pt(24) && preview::present(it.attrs)?
        fe_.thumbs->imageFor(it,large?std::clamp(int(std::max(box.w,box.h)+127)/128*128,128,1280):int(pt(112)),this,generation_):nullptr;
    auto icon=std::min(px,pt(large?156.f:88.f));
    int size=int(icon<pt(28)?pt(18):std::min(256.f,pt(96)));
    auto* bmp=image?image:fe_.thumbs->iconFor(it,size,this,generation_);
    if(!bmp) {
        design().drawSymbol(d,it.folder?"folder.fill":"doc",D2D1::Point2F(box.cx(),box.cy()),
            icon*.8f,brush(it.folder?C().sidebarSelection:FC().secondaryText));return;
    }
    const auto s=bmp->GetPixelSize();
    if(!s.width || !s.height) return;
    const float ratio=std::min((image?box.w:icon)/s.width,(image?box.h:icon)/s.height);
    float width=std::round(s.width*ratio),height=std::round(s.height*ratio);
    float x=std::round(box.cx()-width*.5f),y=std::round(box.cy()-height*.5f);
    if(image) fillRound(d,{x-1,y,width+2,height+2},pt(2),{0,0,0,.12f});
    d->DrawBitmap(bmp,D2D1::RectF(x,y,x+width,y+height),1.f,D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC,nullptr,nullptr);
}

void FinderWindow::drawNavigation(ID2D1DeviceContext* d,const BrowserLayout& l) {
    buttons_.clear();
    const auto& c=C();
    if(l.tabs.h>0) {
        auto r=l.tabs;
        fillRound(d,r,0,fade(c.label,.028f));
        float avail=r.w-pt(50);
        int n=int(tabs_.size());
        int slots=std::clamp(int(avail/pt(127)),1,n);
        if(slots<n) avail-=pt(33);
        int first=std::clamp(int(activeTab_)-(slots-1)/2,0,n-slots);
        float width=std::min(pt(246),std::max(1.f,avail/slots));
        for(int i=first;i<first+slots;++i) {
            bool on=i==int(activeTab_);
            float x=pt(8)+(i-first)*width;
            RectF item{x,r.y+pt(2),width-pt(3),r.h-pt(4)};
            RectF close{item.right()-pt(24),item.y,pt(21),item.h};
            const bool drop=!dropHint_.empty() && samePath(dropHint_,on?folder_:tabs_[i].folder);
            if(drop || (pull_.moved && pull_.tab>=0 && pull_.target==i))
                fillRound(d,item,pt(8),fade(c.sidebarSelection,.24f));
            else if(on) fillRound(d,item,pt(8),fade(c.label,.09f));
            else if(i>first && i-1!=int(activeTab_))
                fillRound(d,{x-1,r.cy()-pt(7),1,pt(14)},.5f,FC().columnSeparator);
            label(d,on?title_:tabs_[i].title,{x+pt(9),item.y,item.w-pt(34),item.h},12,on?c.label:FC().secondaryText,
                TextAlign::Center,on);
            design().drawSymbol(d,"xmark",D2D1::Point2F(close.cx(),close.cy()),pt(9),brush(FC().secondaryText),DWRITE_FONT_WEIGHT_MEDIUM);
            buttons_.push_back({Tool::Close,close,i});
            buttons_.push_back({Tool::Tab,item,i});
        }
        if(slots<n) {
            RectF list{r.right()-pt(69),r.y,pt(30),r.h};
            design().drawSymbol(d,"chevron.down",D2D1::Point2F(list.cx(),list.cy()),pt(11),brush(c.label));
            buttons_.push_back({Tool::MoreTabs,list});
        }
        RectF add{r.right()-pt(36),r.y,pt(30),r.h};
        design().drawSymbol(d,"plus",D2D1::Point2F(add.cx(),add.cy()),pt(13),brush(c.label),DWRITE_FONT_WEIGHT_MEDIUM);
        buttons_.push_back({Tool::Add,add});
    }
    drawPathBar(d,l);
}

void FinderWindow::drawPathBar(ID2D1DeviceContext* d,const BrowserLayout& l) {
    const auto r=l.bar;
    auto x=r.right()-pt(10);
    auto symbol=[&](Tool type,const char* sym,float size,bool on=false) {
        x-=pt(31);
        RectF btn{x,r.cy()-pt(12),pt(28),pt(24)};
        if(on) fillRound(d,btn,pt(8),fade(C().sidebarSelection,.16f));
        design().drawSymbol(d,sym,D2D1::Point2F(btn.cx(),btn.cy()),pt(size),
            brush(on?C().sidebarSelection:FC().secondaryText),DWRITE_FONT_WEIGHT_MEDIUM);
        buttons_.push_back({type,btn});
    };
    symbol(Tool::Actions,"ellipsis.circle",16);
    if(work_.active()) symbol(Tool::Work,work_.paused()?"pause.circle":"clock",16,true);
    else if(canWriteFolder() && r.w>pt(325)) symbol(Tool::Folder,"folder.badge.plus",15);
    if(!l.tabs.h) symbol(Tool::Add,"plus",13);
    if(l.count>0 && currentRow()>=0) symbol(Tool::Preview,inspecting_?"xmark":"eye",15,inspecting_);
    if(!query_.empty() && !address_) symbol(Tool::Clear,"xmark.circle.fill",14);
    std::wstring counter;
    if(!feedback_.empty()) counter=feedback_;
    else if(!currentFolder()) counter=lang::tr(L"Загрузка…");
    else {
        if(!selected_.empty()) counter=std::to_wstring(selected_.size())+L" / ";
        counter+=std::to_wstring(l.count);
        if(view_->list->truncated) counter+=L"+  "+lang::tr(L"Показана часть папки");
    }
    if(!counter.empty()) {
        float w=std::min(std::max(0.f,x-pt(100))*.6f,design().measureRaw(font(11),counter)+pt(6));
        x-=w+pt(7);
        if(dropHint_.empty()) label(d,counter,{x,r.y,w,r.h},11,FC().secondaryText,TextAlign::Trailing);
    }
    float start=pt(12);
    if(!parentOf(folder_).empty() && (fe_.sandbox.empty() || !samePath(folder_,fe_.sandbox))) {
        RectF up{start,r.y,pt(23),r.h};
        design().drawSymbol(d,"chevron.up",D2D1::Point2F(up.cx(),r.cy()),pt(11),brush(FC().secondaryText),DWRITE_FONT_WEIGHT_SEMI_BOLD);
        buttons_.push_back({Tool::Parent,up});start+=pt(28);
    }
    float end=std::max(start,x-pt(10));
    std::vector<std::pair<std::wstring,std::wstring>> paths;
    auto p=folder_;
    float used=0;
    for(int i=0;i<8 && !p.empty();i++) {
        auto name=i==0?title_:leafOf(p);
        float w=std::min(pt(i?122.f:196.f),design().measureRaw(font(12,DWRITE_FONT_WEIGHT_SEMI_BOLD),name)+pt(4));
        if(i && used+w+pt(16)>end-start) break;
        paths.emplace_back(p,name);used+=w+pt(16);
        if(!fe_.sandbox.empty() && samePath(p,fe_.sandbox)) break;
        auto parent=parentOf(p);if(parent==p) break;
        p=parent;
    }
    for(auto it=paths.rbegin();it!=paths.rend();++it) {
        bool last=it->first==folder_;
        float w=std::min({end-start,pt(last?196.f:122.f),design().measureRaw(font(12,DWRITE_FONT_WEIGHT_SEMI_BOLD),it->second)+pt(4)});
        if(w<1) break;
        RectF area{start,r.y,w,r.h};
        if(!dropHint_.empty() && samePath(dropHint_,it->first))
            fillRound(d,{area.x-pt(4),area.y+pt(5),area.w+pt(8),area.h-pt(10)},pt(8),fade(C().sidebarSelection,.2f));
        label(d,it->second,area,12,last?C().label:FC().secondaryText,TextAlign::Leading,last);
        if(!last) {
            buttons_.push_back({Tool::Step,area,-1,it->first});
            design().drawSymbol(d,"chevron.right",D2D1::Point2F(area.right()+pt(7),area.cy()),pt(9),brush(FC().secondaryText,.65f));
        }
        start=area.right()+pt(16);
    }
    if(!dropHint_.empty() && start+pt(68)<x) {
        auto text=lang::trf(L"Скопировать в {0}",{lang::quoted(leafOf(dropHint_))});
        float w=std::min(x-start,design().measureRaw(font(12,DWRITE_FONT_WEIGHT_SEMI_BOLD),text)+pt(25));
        RectF target{x-w,r.y+pt(5),w,r.h-pt(10)};
        fillRound(d,target,pt(10),fade(C().sidebarSelection,.16f));
        label(d,text,target,12,C().label,TextAlign::Center,true);
    }
    fillRound(d,{pt(13),r.bottom()-1,r.w-pt(26),1},0,FC().columnSeparator);
}

void FinderWindow::drawGrid(ID2D1DeviceContext* d,const BrowserLayout& l) {
    auto top=std::max(0,int(drawScroll()/l.step))*l.columns;
    auto end=std::min(l.count,top+l.columns*(int(l.main.h/l.step)+2));
    for(int i=top;i<end;++i) {
        auto& it=*itemAt(i);
        auto r=l.cell(i,drawScroll());
        const bool sel=dropHint_.empty()?selected_.contains(view_->keys[i]):samePath(it.path,dropHint_);
        RectF img{r.x+pt(11),r.y+pt(7),r.w-pt(22),pt(73)};
        if(sel) fillRound(d,{img.x-pt(4),img.y-pt(3),img.w+pt(8),img.h+pt(7)},pt(10),fade(C().label,.075f));
        drawItemImage(d,it,img);
        if(it.tags) badges(d,it.tags,img.right()-pt(6),img.bottom()-pt(4),pt(5));
        const auto& name=it.display.empty()?it.name:it.display;
        float width=std::min(r.w-pt(16),design().measureRaw(font(12),name)+pt(4));
        RectF text{r.cx()-width*.5f,r.y+pt(88),width,pt(31)};
        bool multi=width>=r.w-pt(16);
        if(!multi) text.h=pt(16);
        if(sel) fillRound(d,{text.x-pt(3),text.y-pt(2),width+pt(6),text.h+pt(4)},pt(5),
            contentFocused()?FC().selection:FC().selectionInactive);
        label(d,name,text,12,sel && contentFocused()?FC().selectionText:C().label,TextAlign::Center,false,multi?2:1,!it.folder);
    }
}

void FinderWindow::drawColumns(ID2D1DeviceContext* d,const BrowserLayout& l) {
    auto draw=[&](RectF r,const std::shared_ptr<const View>& view,int side,float scroll) {
        if(r.w<=0) return;
        Clip clip(d,r);
        if(side>=0) fillRound(d,{r.x,r.y,1,r.h},0,FC().columnSeparator);
        if(!view || !view->list) {
            label(d,lang::tr(L"Загрузка…"),{r.x,r.y,r.w,pt(62)},12,FC().secondaryText,TextAlign::Center);
            return;
        }
        if(view->order.empty()) {
            label(d,FAILED(view->list->error)?lang::tr(L"Папка недоступна"):lang::tr(L"Папка пуста"),
                {r.x,r.y,r.w,pt(62)},12,FC().secondaryText,TextAlign::Center);
        }
        int first=std::max(0,int(scroll/l.step)),end=std::min(int(view->order.size()),first+int(r.h/l.step)+2);
        for(int i=first;i<end;++i) {
            auto& it=view->list->items[view->order[i]];
            RectF row{r.x+pt(7),float(r.y+double(i)*l.step-scroll)+pt(1),r.w-pt(14),l.step-pt(2)};
            bool sel=side==0?selected_.contains(view->keys[i]):side<0 && samePath(it.path,folder_);
            if(!dropHint_.empty()) sel=samePath(it.path,dropHint_);
            bool accent=sel && ((side==0 && contentFocused()) || !dropHint_.empty());
            if(sel) fillRound(d,row,pt(6),accent?FC().selection:FC().selectionInactive);
            drawItemImage(d,it,{row.x+pt(6),row.cy()-pt(9),pt(18),pt(18)});
            float right=row.right()-pt(7);
            if(it.folder) {
                design().drawSymbol(d,"chevron.right",D2D1::Point2F(right-pt(3),row.cy()),pt(10),
                    brush(accent?FC().selectionText:FC().secondaryText),DWRITE_FONT_WEIGHT_MEDIUM);
                right-=pt(14);
            }
            if(it.tags) {
                badges(d,it.tags,right-pt(6),row.cy(),pt(4));
                right-=pt(25);
            }
            label(d,it.display.empty()?it.name:it.display,{row.x+pt(30),row.y,right-row.x-pt(30),row.h},12.5f,
                accent?FC().selectionText:C().label,TextAlign::Leading,false,1,!it.folder);
        }
        const float height=l.step*view->order.size();
        if(side && height>r.h) {
            float h=std::max(pt(22),r.h*r.h/height);
            fillRound(d,{r.right()-pt(5),r.y+scroll*(r.h-h)/(height-r.h),pt(3),h},pt(1.5f),fade(C().label,.21f));
        }
    };
    draw(l.before,before_.view,-1,before_.scroll);
    draw(l.main,view_,0,drawScroll());
    if(!after_.folder.empty()) draw(l.after,after_.view,1,after_.scroll);
    else {
        const auto r=l.after;
        fillRound(d,{r.x,r.y,1,r.h},0,FC().columnSeparator);
        if(const auto* it=itemAt(currentRow())) {
            const float h=std::max(1.f,r.h-std::min(pt(215),r.h*.36f));
            drawPreview(d,*it,{r.x,r.y,r.w,h},{r.x,r.y+h,r.w,r.h-h});
        }
    }
}

void FinderWindow::drawPreview(ID2D1DeviceContext* d,const Item& it,RectF box,RectF facts) {
    const bool wide=facts.w>0 && facts.x>box.x;
    const std::wstring& name=it.display.empty()?it.name:it.display;
    const auto& c=C();
    const auto& fc=FC();
    float pad=std::min(pt(22),std::min(box.w,box.h)*.08f);
    if(box.w>pt(10) && box.h>pt(10)) {
        Clip clip(d,box);
        const float caption=facts.w>0?0:std::min(pt(42),box.h*.15f);
        RectF frame{box.x+pad,box.y+pad,box.w-2*pad,box.h-2*pad-caption};
        if(!textPreview_.empty() && textPath_==it.path) {
            float w=std::min(frame.w,frame.h*1.23f);
            RectF page{frame.cx()-w*.5f,frame.y,w,frame.h};
            fillRound(d,{page.x,page.y+pt(2),w,page.h},pt(10),{0,0,0,.1f});
            fillRound(d,page,pt(10),env_.cfg->isDark()?Color{.19f,.19f,.2f,1}:Color{1,1,1,1});
            float m=std::min(pt(wide?23.f:16.f),w*.06f);
            label(d,textPreview_,{page.x+m,page.y+m,w-2*m,page.h-2*m},frame.w>pt(430)?14.f:12.f,c.label,TextAlign::Leading,false,60);
        } else drawItemImage(d,it,frame,true);
        if(caption>0) {
            label(d,name,{box.x+pad,box.bottom()-caption-pad,box.w-2*pad,caption},14,c.label,TextAlign::Center,true,1,!it.folder);
            if(it.tags) badges(d,it.tags,box.right()-pt(16),box.bottom()-pt(15),pt(5));
        }
    }
    if(facts.w<pt(70) || facts.h<pt(44)) return;
    Clip clip(d,facts);
    if(wide) fillRound(d,{facts.x,facts.y+pt(13),1,facts.h-pt(26)},0,fc.columnSeparator);
    float x=facts.x+pt(18),w=facts.w-pt(36);
    float y=facts.y+pt(wide?26.f:4.f);
    auto align=wide?TextAlign::Leading:TextAlign::Center;
    float h=design().measureRaw(font(15,DWRITE_FONT_WEIGHT_SEMI_BOLD),name)>w?pt(40):pt(20);
    label(d,name,{x,y,w,h},15,c.label,align,true,h>pt(24)?2:1,!it.folder);y+=h+pt(3);
    label(d,it.kind,{x,y,w,pt(18)},12,fc.secondaryText,align);y+=pt(24);
    if(it.tags) {badges(d,it.tags,wide?x+pt(18):facts.cx()+pt(4),y+pt(6),pt(5));y+=pt(20);}
    if(y+pt(30)>facts.bottom()) return;
    fillRound(d,{x,y+pt(4),w,1},0,fc.columnSeparator);y+=pt(16);
    auto line=[&](std::wstring title,std::wstring value) {
        if(value.empty() || y+pt(18)>facts.bottom()) return;
        float width=std::min(w*.43f,design().measureRaw(font(11),title)+pt(10));
        label(d,title,{x,y,width,pt(20)},11,fc.secondaryText);
        label(d,value,{x+width,y,w-width,pt(20)},11,c.label,TextAlign::Trailing);
        y+=pt(23);
    };
    if(!it.folder) line(lang::tr(L"Размер"),sizeText(it));
    if(it.modified.dwHighDateTime) line(lang::tr(L"Изменён"),dateText(it.modified));
    if(isFileSystemPath(it.path)) {
        if(wide) {
            y+=pt(12);
            label(d,lang::tr(L"Расположение"),{x,y,w,pt(22)},12,c.label,TextAlign::Leading,true);
            y+=pt(25);
            auto location=parentOf(it.path);
            if(!fe_.sandbox.empty() && location.starts_with(fe_.sandbox))
                location=leafOf(fe_.sandbox)+location.substr(fe_.sandbox.size());
            label(d,location,{x,y,w,std::min(pt(96),facts.bottom()-y-pt(15))},12,fc.secondaryText,TextAlign::Leading,false,6);
        } else line(lang::tr(L"Папка"),leafOf(parentOf(it.path)));
    }
}

void FinderWindow::drawGallery(ID2D1DeviceContext* d,const BrowserLayout& l) {
    if(auto it=itemAt(l.selected)) drawPreview(d,*it,l.art,l.details);
    if(!l.strip.h) return;
    fillRound(d,{l.strip.x,l.strip.y,l.strip.w,1},0,FC().columnSeparator);
    for(int i=l.first;i<l.first+l.film && i<l.count;++i) {
        RectF r=l.cell(i);
        float margin=std::min(pt(11),r.h*.16f);
        RectF tile{r.x+pt(3),r.y+margin,r.w-pt(6),r.h-2*margin};
        if(i==l.selected || selected_.contains(view_->keys[i])) {
            fillRound(d,tile,pt(9),fade(C().sidebarSelection,.14f));
            d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(tile),pt(9),pt(9)),brush(C().sidebarSelection),pt(1.7f));
        }
        RectF photo{tile.x+pt(7),tile.y+pt(7),tile.w-pt(14),tile.h-pt(14)};
        drawItemImage(d,*itemAt(i),photo);
    }
}
void FinderWindow::drawBrowser(ID2D1DeviceContext* d) {
    auto flags=menuFlags();
    if(hwnd_ && publishedFlags_!=flags && SetPropW(hwnd_,kBrowserFlags,HANDLE(ULONG_PTR(flags)))) publishedFlags_=flags;
    const auto l=browserLayout();
    drawNavigation(d,l);
    Clip clip(d,l.body);
    if(!currentFolder() && spec_.layeredContent && view_ && !view_->order.empty()) return;
    if(!currentFolder() || !l.count) {
        std::wstring text;
        if(!currentFolder()) text=lang::tr(L"Загрузка…");
        else if(FAILED(view_->list->error)) text=view_->list->error==HRESULT_FROM_WIN32(ERROR_ACCESS_DENIED)?
            lang::tr(L"Нет доступа к этой папке"):lang::tr(L"Папка недоступна");
        else if(!query_.empty() && !address_) text=lang::tr(L"Ничего не найдено");
        else if(folder_==L"tahoe:recent") text=lang::tr(L"Здесь появятся недавно открытые файлы и папки");
        else if(folder_.starts_with(L"tahoe:tag:")) text=lang::tr(L"Нет объектов с этим тегом");
        else text=lang::tr(L"Папка пуста");
        if(currentFolder() && l.style==ViewStyle::Columns && l.before.w>0) drawColumns(d,l);
        else label(d,text,{pt(18),l.body.cy()-pt(33),l.body.w-pt(36),pt(54)},14,FC().emptyText,TextAlign::Center);
        return;
    }
    if(l.style==ViewStyle::Icons) drawGrid(d,l);
    if(l.style==ViewStyle::Columns) drawColumns(d,l);
    if(l.style==ViewStyle::Gallery) drawGallery(d,l);
}

} // namespace tahoe::finder
