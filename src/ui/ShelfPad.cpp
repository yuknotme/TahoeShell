#include "ui/ShelfPad.h"
#include "core/Lang.h"
#include "design/Design.h"
#include "ui/IslandIcons.h"

namespace tahoe {
void ShelfPad::present(POINT cursor,const MonitorInfo& monitor,unsigned active,std::array<unsigned,shelf::boards> counts) {
    counts_=counts;
    active_=std::min(shelf::boards-1,active);
    hot_=-1;
    for(auto& e:emphasis_) {e.setEpsilon(.003);e.snap(0);}
    const auto rect=shelf::nearCursor(cursor,monitor.work,env_.cfg->scaleFor(monitor.scale));
    show(rect,monitor,nullptr);
    invalidate();
}
RectF ShelfPad::segment(unsigned i) const {
    const auto rect=contentRect();
    const float space=pt(5),marginX=pt(10);
    const float w=(float(rect.right-rect.left)-2*marginX-2*space)/3;
    return {marginX+(space+w)*i,pt(36),w,float(rect.bottom-rect.top)-pt(46)};
}
unsigned ShelfPad::at(POINT screen) const {
    const auto rect=contentRect();
    if(screen.y<rect.top+pt(34) || !PtInRect(&rect,screen)) return active_;
    for(unsigned i=0;i<shelf::boards;++i)
        if(screen.x-rect.left<segment(i).right()+pt(2.5f)) return i;
    return shelf::boards-1;
}
void ShelfPad::hover(POINT screen) {
    const int n=int(at(screen));
    if(hot_==n) return;
    hot_=n;
    for(int i=0;i<int(shelf::boards);++i) emphasis_[i].setTarget(hot_==i?1.:0.,env_.cfg->motion().island.hover);
    invalidate();
}
void ShelfPad::resetHover() {
    hot_=-1;
    for(auto& e:emphasis_) e.setTarget(0,env_.cfg->motion().island.hover);
    invalidate();
}
bool ShelfPad::tickContent(double dt) {
    bool moving=false;
    for(auto& e:emphasis_) moving|=e.step(dt);
    return moving;
}
std::vector<RECT> ShelfPad::hitRects() {
    auto r=contentRect();
    return {{0,0,r.right-r.left,r.bottom-r.top}};
}
void ShelfPad::drawContent(ID2D1DeviceContext* d,float a) {
    auto r=contentRect();
    const float w=float(r.right-r.left),h=float(r.bottom-r.top);
    const auto fill=[&](RectF box,float radius,D2D1_COLOR_F c,bool outline=false){
        c.a*=a;
        brush_->SetColor(c);
        auto rr=D2D1::RoundedRect(D2D1::RectF(box.x,box.y,box.right(),box.bottom()),pt(radius),pt(radius));
        if(outline) d->DrawRoundedRectangle(rr,brush_.Get(),std::max(1.f,pt(.85f)));
        else d->FillRoundedRectangle(rr,brush_.Get());
    };
    auto text=[&](const std::wstring& str,float x,float y,float width,float size,float opacity) {
        const auto font=design().font(size,scale(),DWRITE_FONT_WEIGHT_SEMI_BOLD);
        if(auto layout=design().layoutRaw(font,str,width,font.lineHeight*1.35f)) {
            layout->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            layout->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
            layout->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            brush_->SetColor(D2D1::ColorF(1.f,1.f,1.f,a*opacity));
            d->DrawTextLayout(D2D1::Point2F(x-width*.5f,y-font.lineHeight*.675f),layout.Get(),brush_.Get(),D2D1_DRAW_TEXT_OPTIONS_CLIP);
        }
    };
    RectF panel{1.f,1.f,w-2,h-2};
    fill(panel,24,D2D1::ColorF(.052f,.056f,.069f,.985f));
    fill(panel,24,D2D1::ColorF(1.f,1.f,1.f,.19f),true);
    text(lang::tr(hot_>=0?L"Отпустите, чтобы добавить":L"Перетащите на полку"),w*.5f,pt(19),w-pt(22),13,.96f);
    for(unsigned i=0;i<shelf::boards;++i) {
        const auto s=segment(i);
        const float k=std::clamp(float(emphasis_[i].value()),0.f,1.f);
        fill(s,16,D2D1::ColorF(1.f,1.f,1.f,.075f));
        if(k>.001f) fill(s,16,D2D1::ColorF(.02f,.5f,1.f,.74f*k));
        if(i==active_ && k<.9f) fill(s,16,D2D1::ColorF(.35f,.68f,1.f,.78f*(1-k)),true);
        brush_->SetColor(D2D1::ColorF(1.f,1.f,1.f,a*(.74f+.26f*k)));
        drawIslandIcon(d,env_.dev->d2dFactory.Get(),IslandIcon::Inbox,D2D1::Point2F(s.cx(),s.y+pt(23-2*k)),pt(24+2*k),brush_.Get());
        if(counts_[i]) text(std::to_wstring(counts_[i]),s.right()-pt(16),s.y+pt(13),pt(28),10,.8f);
        text(lang::tr(shelf::title(i)),s.cx(),s.bottom()-pt(18),s.w-pt(6),12,.97f);
    }
}
} // namespace tahoe
