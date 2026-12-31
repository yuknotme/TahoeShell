#include "finder/FinderWindow.h"
#include "finder/FileInternal.h"
#include "core/Lang.h"
#include "design/Design.h"
#include <shlwapi.h>

namespace tahoe::finder {
namespace {
std::wstring archiveName(const std::wstring& name) {
    const auto i=name.rfind(L'\\');
    return i==name.npos?name:name.substr(i+1);
}
std::wstring archiveParent(const std::wstring& name) {
    const auto i=name.rfind(L'\\');
    return i==name.npos?std::wstring{}:name.substr(0,i);
}
}
void FinderWindow::showCatalog(std::shared_ptr<const files::Catalog> book) {
    auto p=std::make_shared<FilePanel>();
    p->type=FilePanel::Type::Zip;
    p->catalog=std::move(book);
    catalogRows(*p,{});
    auto unpack=[this,p](bool selected) {
        auto r=job(files::Kind::Extract);
        r.inputs.push_back(p->catalog->archive);
        r.folder=parentOf(r.inputs.front().path);
        if(selected) {
            if(p->selected<0 || p->selected>=int(p->visible.size())) return;
            r.member=p->catalog->items[p->visible[p->selected]].path;
        }
        submit(std::move(r));
    };
    openPanel(p,lang::tr(L"Содержимое ZIP"),{},{{lang::tr(L"Готово"),{},false,true},
        {lang::tr(L"Извлечь выбранное"),[unpack]{unpack(true);}},
        {lang::tr(L"Извлечь всё"),[unpack]{unpack(false);},true}},552);
}
void FinderWindow::catalogRows(FilePanel& p,std::wstring dir) {
    p.branch=std::move(dir);
    p.visible.clear();
    auto& items=p.catalog->items;
    for(size_t i=0;i<items.size();++i) if(archiveParent(items[i].path)==p.branch) p.visible.push_back(i);
    std::sort(p.visible.begin(),p.visible.end(),[&](auto a,auto b){
        if(items[a].directory!=items[b].directory) return items[a].directory;
        return StrCmpLogicalW(items[a].path.c_str(),items[b].path.c_str())<0;
    });
    p.selected=p.visible.empty()?-1:0;p.first=p.wheel=0;
    invalidate();
}
void FinderWindow::catalogStep(FilePanel& p,int row) {
    if(row<0 || row>=int(p.visible.size())) return;
    p.selected=row;
    p.first=std::clamp(p.first,std::max(0,row-p.page+1),row);
    invalidate();
}
void FinderWindow::catalogUp(FilePanel& p) {
    if(p.branch.empty()) return;
    auto previous=p.branch;
    catalogRows(p,archiveParent(previous));
    for(int i=0;i<int(p.visible.size());++i)
        if(p.catalog->items[p.visible[i]].path==previous) {catalogStep(p,i);break;}
}
void FinderWindow::catalogEnter(FilePanel& p) {
    if(p.selected<0 || p.selected>=int(p.visible.size())) return;
    auto& item=p.catalog->items[p.visible[p.selected]];
    if(item.directory) catalogRows(p,item.path);
}
void FinderWindow::paintCatalog(ID2D1DeviceContext* d,const FilePanel& p,float alpha) {
    if(!p.catalog) return;
    auto color=[&](Color c,float amount=1.f){c.a*=alpha*amount;return c;};
    auto icon=[&](const char* sym,RectF r,Color c,float size) {
        design().drawSymbol(d,sym,D2D1::Point2F(r.cx(),r.cy()),pt(size),brush(c),DWRITE_FONT_WEIGHT_MEDIUM);
    };
    auto& c=C();
    auto r=p.rows;
    auto folder=leafOf(p.catalog->archive.path);
    if(!p.branch.empty()) folder+=L"  ›  "+p.branch;
    fillRound(d,p.up,pt(8),color(c.label,.06f));
    icon("chevron.up",p.up,color(c.label,p.branch.empty()?.26f:1.f),11);
    label(d,folder,{p.up.right()+pt(8),p.up.y,r.w-pt(38),p.up.h},13,color(c.label),TextAlign::Leading,true,1,true);
    fillRound(d,r,pt(10),color(c.groupBackground));
    if(p.visible.empty()) label(d,lang::tr(L"Папка пуста"),r,13,color(c.secondaryLabel),TextAlign::Center);
    for(int k=0;k<p.page && p.first+k<int(p.visible.size());++k) {
        int i=p.first+k;
        const auto& item=p.catalog->items[p.visible[i]];
        bool selected=i==p.selected;
        const auto margin=int(p.visible.size())>p.page?15.f:6.f;
        auto row=RectF{r.x+pt(3),r.y+k*p.step+pt(2),r.w-pt(margin),p.step-pt(4)};
        Color ink=color(selected?FC().selectionText:c.label);
        if(selected) fillRound(d,row,pt(7),color(FC().selection));
        else if(i%2) fillRound(d,row,pt(7),color(FC().stripe));
        icon(item.directory?"folder.fill":"doc",{row.x+pt(6),row.y,pt(24),row.h},
             selected?ink:color(item.directory?c.sidebarSelection:c.secondaryLabel),15);
        label(d,archiveName(item.path),{row.x+pt(34),row.y,row.w-pt(144),row.h},13,ink,TextAlign::Leading,false,1,true);
        if(item.directory) icon("chevron.right",{row.right()-pt(36),row.y,pt(22),row.h},selected?ink:color(c.secondaryLabel),10);
        else {
            Item data;data.size=item.size;
            label(d,sizeText(data),{row.right()-pt(108),row.y,pt(89),row.h},12,selected?ink:color(c.secondaryLabel),TextAlign::Trailing);
        }
    }
    if(int(p.visible.size())>p.page) {
        float h=std::max(pt(26),r.h*p.page/p.visible.size());
        float y=r.y+(r.h-h)*p.first/(p.visible.size()-p.page);
        fillRound(d,{r.right()-pt(8),y,pt(5),h},pt(2.5f),color(c.scrollKnob,.8f));
    }
    Item total;total.size=p.catalog->bytes;
    RectF summary{r.x,r.bottom()+pt(9),r.w,pt(19)};
    label(d,lang::trf(L"В архиве — {0}",{sizeText(total)}),summary,12,color(c.secondaryLabel));
    label(d,std::to_wstring(p.visible.size())+L" / "+std::to_wstring(p.catalog->items.size()),
          summary,12,color(c.secondaryLabel),TextAlign::Trailing);
}
} // namespace tahoe::finder
