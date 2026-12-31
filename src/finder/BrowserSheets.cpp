#include "finder/FinderWindow.h"
#include "finder/FileInternal.h"
#include "design/Design.h"
#include "render/Draw2D.h"
#include "core/Lang.h"

namespace tahoe::finder {
namespace {
using files::Kind;
std::wstring titleFor(Kind kind) {
    switch(kind) {
    case Kind::Folder:return lang::tr(L"Новая папка");
    case Kind::Rename:return lang::tr(L"Переименование");
    case Kind::Trash:return lang::tr(L"Перемещение в Корзину");
    case Kind::Duplicate:return lang::tr(L"Дублирование");
    case Kind::Move:return lang::tr(L"Перемещение");
    case Kind::Undo:return lang::tr(L"Отмена операции");
    case Kind::Compress:return lang::tr(L"Создание ZIP");
    case Kind::Extract:return lang::tr(L"Распаковка ZIP");
    case Kind::Inspect:return lang::tr(L"Содержимое ZIP");
    default:return lang::tr(L"Копирование");
    }
}
Color mixAlpha(Color color,float f) {color.a*=f;return color;}
std::wstring progressSize(uint64_t bytes) {Item item;item.size=bytes;return sizeText(item);}
}
FinderWindow::FilePanel* FinderWindow::panel() const {
    if(sheets_.empty() || sheets_.back()->closing) return nullptr;
    return static_cast<FilePanel*>(sheets_.back()->custom.get());
}
void FinderWindow::openPanel(const PanelPtr& p,std::wstring title,std::wstring message,
                             std::vector<Sheet::Button> buttons,float width) {
    Sheet model;
    model.title=std::move(title);
    model.message=std::move(message);
    model.width=std::min(width,std::max(220.f,width_/scale_-32.f));
    model.buttons=std::move(buttons);
    // A worker reply can replace a closing dialog in the same frame. Retire its controls
    // first and carry the veil opacity forward without rendering two labels over one another.
    double carry=0;
    while(!sheets_.empty() && sheets_.back()->custom && sheets_.back()->closing) {
        carry=std::max(carry,clamp01(sheets_.back()->appear.value()));
        sheets_.pop_back();
    }
    panelOpening_=p;pressSheetButton_=hoverSheetButton_=-1;
    showSheet(std::move(model));
    if(carry>0 && !sheets_.empty() && frameMotion().sheetOpen.response>.001) {
        auto& fade=sheets_.back()->appear;
        fade.snap(carry);fade.setTarget(1,frameMotion().sheetOpen);
    }
    panelOpening_.reset();
}
void FinderWindow::prompt(files::Request req) {
    const auto type=req.kind;
    const bool edit=type==Kind::Rename || type==Kind::Folder || type==Kind::Compress;
    auto p=std::make_shared<FilePanel>();
    p->request=std::move(req);
    auto& r=p->request;
    std::wstring title=titleFor(type),subtitle,go;
    if(edit) {
        p->type=FilePanel::Type::Name;
        p->name.reset(r.name);
        const bool folder=type==Kind::Folder || (type==Kind::Rename && !r.inputs.empty() && r.inputs[0].expected.folder());
        const auto dot=r.name.find_last_of(L'.');
        p->name.selectStem(!folder && dot && dot!=r.name.npos?dot:r.name.size());
        go=type==Kind::Rename?lang::tr(L"Переименовать"):type==Kind::Compress?lang::tr(L"Сжать"):lang::tr(L"Создать");
        p->note=type==Kind::Compress?lang::tr(L"Если имя уже занято, Finder добавит номер."):
            type==Kind::Folder?lang::tr(L"Введите имя папки."):lang::tr(L"Расширение определяет тип файла.");
        if(folder && type==Kind::Rename) p->note=lang::tr(L"Введите имя папки.");
    } else {
        const bool undo=type==Kind::Undo,move=type==Kind::Move;
        const size_t n=undo?r.undo->changes.size():r.inputs.size();
        auto name=undo?leafOf(r.undo->changes.front().after):leafOf(r.inputs.front().path);
        p->note=n==1?name:lang::trf(L"Выбрано объектов — {0}",{std::to_wstring(n)});
        if(type==Kind::Copy) {
            title=lang::tr(L"Скопировать на другой диск?");
            subtitle=lang::trf(L"Оригиналы останутся на месте. Папка назначения — {0}",{lang::quoted(r.folder.substr(0,64))});
            go=lang::tr(L"Копировать");
        } else if(move) {
            title=lang::tr(L"Переместить выбранное?");
            subtitle=lang::trf(L"Папка назначения — {0}",{lang::quoted((r.folder.size()==3?r.folder:leafOf(r.folder)).substr(0,64))});
            go=lang::tr(L"Переместить");
        } else {
            title=undo?lang::tr(L"Отменить создание?"):lang::tr(L"Переместить в Корзину?");
            subtitle=undo?lang::tr(L"Неизменённые копии попадут в Корзину Windows."):
                          lang::tr(L"Восстановить объекты можно из Корзины Windows.");
            go=lang::tr(L"В Корзину");
        }
    }
    auto submitPanel=[this,p] {
        auto task=std::move(p->request);
        if(p->type==FilePanel::Type::Name) {
            task.name=p->name.text();
            if(task.kind==Kind::Compress && (task.name.size()<4 || _wcsicmp(task.name.c_str()+task.name.size()-4,L".zip")))
                task.name+=L".zip";
            if(task.kind==Kind::Rename && task.name==leafOf(task.inputs.front().path)) return;
        }
        submit(std::move(task));
    };
    openPanel(p,title,subtitle,{{lang::tr(L"Отмена"),[this]{clearCut_=0;},false,true},
                               {go,submitPanel,true,false,type==Kind::Trash || type==Kind::Undo}},460);
}
void FinderWindow::fileError(const std::wstring& message) {
    lastWorkMessage_=message;
    auto p=std::make_shared<FilePanel>();
    p->type=FilePanel::Type::Error;
    openPanel(p,lang::tr(L"Не удалось завершить операцию"),message.substr(0,220),
              {{lang::tr(L"Готово"),{},true,true}},440);
}
void FinderWindow::showProgress(bool force) {
    if(!work_.active() || work_.ready() || panel()) return;
    if(!force && (minimizedWork_ || GetTickCount64()-startedAt_<190)) return;
    auto p=std::make_shared<FilePanel>();
    p->type=FilePanel::Type::Progress;
    p->request.kind=work_.kind();
    p->progress=work_.progress();p->pause=work_.paused();
    std::vector<Sheet::Button> buttons;
    const bool interruptible=work_.kind()!=Kind::Trash && work_.kind()!=Kind::Undo;
    if(interruptible) {
        buttons.push_back({lang::tr(L"Остановить"),{},false,true});
        buttons.push_back({lang::tr(p->pause?L"Продолжить":L"Пауза"),{}});
    }
    buttons.push_back({lang::tr(L"Скрыть"),[this]{minimizedWork_=true;},false,!interruptible});
    openPanel(p,titleFor(work_.kind()),{},std::move(buttons),464);
}
void FinderWindow::tickProgress() {
    if(!panel()) showProgress();
    if(auto p=panel();p && p->type==FilePanel::Type::Progress) {
        auto sample=work_.progress();
        const float old=p->fraction;
        float target=0;
        if(sample.total) target=float(double(sample.done)/double(sample.total));
        else if(sample.count) target=float(sample.files)/float(sample.count);
        target=std::clamp(target,0.f,1.f);
        p->fraction=target-old>.002f?old+(target-old)*.56f:target;
        p->progress=std::move(sample);
        if(!work_.paused() || std::abs(old-p->fraction)>.0001f) invalidate();
    }
}
void FinderWindow::layoutSheetBody(SheetState& s,float width,float pad,float& y) {
    if(!s.custom) s.custom=panelOpening_;
    auto p=static_cast<FilePanel*>(s.custom.get());
    if(!p) return;
    using Type=FilePanel::Type;
    y+=pt(3);
    auto w=width-2*pad;
    if(p->type==Type::Name) {
        y+=pt(4);
        p->edit={pad,y,w,pt(32)};
        p->body={pad,p->edit.bottom()+pt(7),w,pt(17)};
    } else if(p->type==Type::Ask) p->body={pad,y,w,pt(29)};
    else if(p->type==Type::Progress) p->body={pad,y,w,pt(61)};
    else if(p->type==Type::Zip) {
        p->step=pt(29);
        const auto capacity=std::clamp(int(p->catalog->items.size()),4,12);
        p->page=std::clamp(int((height_-y-pt(209))/p->step),2,capacity);
        p->body={pad,y,w,p->step*p->page+pt(65)};
        p->up={pad,y,pt(29),pt(27)};
        p->rows={pad,y+pt(34),w,p->step*p->page};
        p->first=std::clamp(p->first,0,std::max(0,int(p->visible.size())-p->page));
        if(p->selected>=0) p->first=std::clamp(p->first,std::max(0,p->selected+1-p->page),p->selected);
        p->track={p->rows.right()-pt(11),p->rows.y,pt(11),p->rows.h};
    } else return;
    y=p->body.bottom();
}

void FinderWindow::drawSheetBody(ID2D1DeviceContext* d,const SheetState& s,float a) {
    auto p=static_cast<FilePanel*>(s.custom.get());
    if(!p) return;
    auto r=p->body;
    auto& c=C();
    using Type=FilePanel::Type;
    if(p->type==Type::Zip) {paintCatalog(d,*p,a);return;}
    if(p->type==Type::Name) {
        const auto field=p->edit;
        fillRound(d,field,pt(8),mixAlpha(c.fieldFill,a));
        d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(field),pt(8),pt(8)),
            brush(p->validation.empty()?c.focusRing:c.statusWarn,a),pt(2));
        TextEdit::Style st;
        st.text=toD2D(mixAlpha(c.label,a));
        st.selection=toD2D(mixAlpha(env_.cfg->palette().textSelection,a));
        st.caret=toD2D(mixAlpha(c.sidebarSelection,a));
        st.caretWidth=std::max(1.f,pt(1.5f));
        st.caretTop=field.cy()-pt(8);
        st.caretBottom=field.cy()+pt(8);
        st.caretOn=active_ && !s.closing && blink_.on();
        st.endPad=pt(3);
        p->name.draw(d,brush(c.label,a),font(13),{field.x+pt(9),field.y,field.w-pt(18),field.h},st);
        label(d,p->validation.empty()?p->note:p->validation,r,11,mixAlpha(p->validation.empty()?c.secondaryLabel:c.statusWarn,a));
    } else if(p->type==Type::Ask) {
        fillRound(d,r,pt(8),mixAlpha(c.groupBackground,a));
        label(d,p->note,{r.x+pt(9),r.y,r.w-pt(18),r.h},13,mixAlpha(c.label,a),TextAlign::Leading,true,1,true);
    } else if(p->type==Type::Progress) {
        auto& v=p->progress;
        const auto title=v.name.empty()?lang::tr(L"Подготовка…"):v.name;
        label(d,title,{r.x,r.y,r.w,pt(20)},13,mixAlpha(c.label,a),TextAlign::Leading,false,1,true);
        RectF line{r.x,r.y+pt(27),r.w,pt(5)};
        fillRound(d,line,line.h*.5f,mixAlpha(c.label,a*.11f));
        if(p->fraction>0) {
            line.w=std::max(line.h,line.w*p->fraction);
            fillRound(d,line,line.h*.5f,mixAlpha(p->pause?c.secondaryLabel:c.sidebarSelection,a));
        }
        auto amount=v.total?progressSize(v.done)+L" / "+progressSize(v.total):
                    (v.count?std::to_wstring(v.files)+L" / "+std::to_wstring(v.count):L"");
        if(p->pause) amount=lang::tr(L"На паузе")+(amount.empty()?std::wstring{}:L"  ·  "+amount);
        if(!s.closing && work_.cancelling()) amount=lang::tr(L"Останавливаем…");
        const RectF detail{r.x,r.y+pt(40),r.w,pt(19)};
        label(d,amount,detail,12,mixAlpha(c.secondaryLabel,a));
        if(v.total || v.count)
            label(d,std::to_wstring(std::min(100,int(p->fraction*100)))+L" %",detail,12,
                  mixAlpha(c.secondaryLabel,a),TextAlign::Trailing,true);
    }
}
bool FinderWindow::textFieldFocused() const {
    auto p=panel();return p && p->type==FilePanel::Type::Name;
}
bool FinderWindow::sheetTextAt(const SheetState& s,float x,float y) const {
    return panel() && s.custom.get()==panel() && textFieldFocused() && panel()->edit.contains(x,y);
}
void FinderWindow::textDragContent(float x) {
    if(textFieldFocused()) {
        panel()->name.mouseDrag(x-sheets_.back()->rect.x);
        blink_.restart();invalidate();
    }
}
void FinderWindow::sheetBodyMouseDown(SheetState& s,float x,float y) {
    auto p=panel();
    if(!p || p!=s.custom.get()) return;
    if(sheetTextAt(s,x,y)) {
        p->name.mouseDown(x,shiftDown());textDragSearch_=false;drag_=Drag::Text;blink_.restart();invalidate();
    } else if(p->type==FilePanel::Type::Zip) {
        if(p->up.contains(x,y)) catalogUp(*p);
        else if(p->track.contains(x,y) && int(p->visible.size())>p->page) {
            auto fraction=std::clamp((y-p->track.y)/p->track.h,0.f,1.f);
            p->first=int(std::round(fraction*float(p->visible.size()-p->page)));
            invalidate();
        } else if(p->rows.contains(x,y)) catalogStep(*p,p->first+int((y-p->rows.y)/p->step));
    }
}
bool FinderWindow::sheetButtonEnabled(const SheetState& s,size_t index) const {
    auto p=static_cast<FilePanel*>(s.custom.get());
    if(!p) return true;
    if(p->type==FilePanel::Type::Zip) return index==0 || (index==1?p->selected>=0:!p->catalog->items.empty());
    if(p->type==FilePanel::Type::Progress && work_.cancelling() && index+1<s.sheet.buttons.size()) return false;
    return true;
}
bool FinderWindow::acceptSheetButton(SheetState& s,size_t index) {
    if(!sheetButtonEnabled(s,index)) return false;
    auto p=panel();
    if(!p || p!=s.custom.get() || index>=s.sheet.buttons.size()) return false;
    using Type=FilePanel::Type;
    if(p->type==Type::Name && index==1) {
        auto value=p->name.text();
        if(p->request.kind==Kind::Compress && (value.size()<4 || _wcsicmp(value.c_str()+value.size()-4,L".zip"))) value+=L".zip";
        if(!files::validName(p->name.text()) || !files::validName(value)) {
            p->validation=lang::tr(L"Недопустимое имя файла");invalidate();return false;
        }
    }
    if(p->type==Type::Progress && index+1<s.sheet.buttons.size()) {
        if(index==0) work_.cancel();
        else if(index==1 && !work_.cancelling()) {
            work_.setPause(!work_.paused());
            p->pause=work_.paused();
            s.sheet.buttons[index].title=lang::tr(p->pause?L"Продолжить":L"Пауза");
            layoutSheet(s);
        }
        invalidate();return false;
    }
    if(p->type==Type::Zip && index==1 && p->selected<0) return false;
    return true;
}
bool FinderWindow::filePanelKey(UINT msg,WPARAM key) {
    auto p=panel();
    if(!p) return false;
    using Type=FilePanel::Type;
    if(p->type==Type::Name) {
        if(key==VK_RETURN || key==VK_ESCAPE) return false;
        auto res=TextEdit::Result::Ignored;
        if(msg==WM_KEYDOWN) {
            if(fe_.test && ctrlDown() && (key=='C' || key=='V' || key=='X')) return true;
            res=p->name.keyDown(key,(shiftDown()?TextEdit::kShift:0)|(ctrlDown()?TextEdit::kCtrl:0));
        } else if(msg==WM_CHAR && !ctrlDown()) res=p->name.character(wchar_t(key));
        if(res!=TextEdit::Result::Ignored) {
            p->validation.clear();
            if(p->name.text().size()>255) p->validation=lang::tr(L"Недопустимое имя файла");
            blink_.restart();invalidate();
        }
        return msg==WM_KEYDOWN || msg==WM_CHAR;
    }
    if(msg!=WM_KEYDOWN) return false;
    if(p->type==Type::Progress && key==VK_SPACE && sheets_.back()->buttons.size()==3)
        {acceptSheetButton(*sheets_.back(),1);return true;}
    if(p->type!=Type::Zip) return false;
    switch(key) {
        case VK_RETURN:case VK_RIGHT:catalogEnter(*p);break;
        case VK_LEFT:case VK_BACK:catalogUp(*p);break;
        case VK_UP:catalogStep(*p,std::max(0,p->selected-1));break;
        case VK_DOWN:catalogStep(*p,std::min(int(p->visible.size())-1,p->selected+1));break;
        case VK_PRIOR:catalogStep(*p,std::max(0,p->selected-p->page));break;
        case VK_NEXT:catalogStep(*p,std::min(int(p->visible.size())-1,p->selected+p->page));break;
        case VK_HOME:catalogStep(*p,0);break;
        case VK_END:catalogStep(*p,int(p->visible.size())-1);break;
        default:return false;
    }
    return true;
}
} // namespace tahoe::finder
