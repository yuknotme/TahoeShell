#include "finder/FinderWindow.h"
#include "finder/FileInternal.h"
#include "platform/ShellOps.h"
#include "finder/FinderLink.h"

namespace tahoe::finder {
namespace {
using files::Kind;
bool drivePath(const std::wstring& p) {
    return p.size()>=3 && ((p.front()>=L'A' && p.front()<=L'Z') || (p.front()>=L'a' && p.front()<=L'z')) &&
           p[1]==L':' && p[2]==L'\\';
}
}
bool FinderWindow::canWriteFolder() const {
    return currentFolder() && drivePath(folder_) && !FAILED(view_->list->error);
}
std::vector<files::Source> FinderWindow::sources() const {
    if(!currentFolder() || selected_.empty() || selected_.size()>files::maxSelection) return {};
    std::vector<int> rows;
    for(const auto& key:selected_) {
        const auto i=indexOf(key);
        if(i<0) return {};
        rows.push_back(i);
    }
    std::sort(rows.begin(),rows.end());
    std::vector<files::Source> inputs;
    for(int row:rows) {
        auto it=itemAt(row);
        if(!it || !drivePath(it->path) || it->path.size()<=3) return {};
        files::Stamp expected;
        expected.attrs=it->attrs;
        expected.created=(uint64_t(it->created.dwHighDateTime)<<32)|it->created.dwLowDateTime;
        expected.written=(uint64_t(it->modified.dwHighDateTime)<<32)|it->modified.dwLowDateTime;
        expected.bytes=it->size;
        inputs.push_back({it->path,expected});
    }
    return inputs;
}
files::Request FinderWindow::job(Kind kind) const {
    files::Request r;
    r.kind=kind;
    r.storage=fe_.storage;
    r.folder=folder_;
    r.owner=hwnd_;
    if(fe_.test) {r.sandbox=fe_.sandbox;r.testBin=fe_.testBin;}
    return r;
}
bool FinderWindow::fileKey(WPARAM key,bool ctrl,bool shift) {
    using A=FileAction;
    if(ctrl) {
        if(shift && key=='N') return fileAction(A::NewFolder);
        if(shift && key=='C') return fileAction(A::Path);
        if(key=='C') return fileAction(A::Copy);
        if(key=='X') return fileAction(A::Cut);
        if(key=='V') return fileAction(A::Paste);
        if(key=='Z') return fileAction(A::Undo);
        if(key=='D') return fileAction(A::Duplicate);
        if(key=='I') return fileAction(A::Properties);
        if(key=='K') return fileAction(A::Zip);
    } else {
        if(key==VK_F2) return fileAction(A::Rename);
        if(key==VK_DELETE) return fileAction(A::Trash);
        if(key==VK_F3 || key==VK_SPACE) {
            auto it=itemAt(currentRow());
            if(it && !it->folder && it->ext==L".zip" && selected_.size()==1 && !inspecting_)
                return fileAction(A::Inspect);
        }
    }
    return false;
}
bool FinderWindow::fileAction(FileAction action) {
    using A=FileAction;
    if(sheetOpen() || (fe_.test && fe_.sandbox.empty())) return true;
    if(action==A::Transfer || work_.active()) {showProgress(true);return true;}
    if(action==A::Undo) {
        if(history_.empty()) {status(lang::tr(L"Отменять нечего"));return true;}
        auto r=job(Kind::Undo);
        r.undo=history_.back();
        if(r.undo->relocating()) submit(std::move(r));else prompt(std::move(r));
        return true;
    }
    if(action==A::Paste || action==A::NewFolder) {
        if(!canWriteFolder()) {status(lang::tr(L"Укажите папку на локальном диске"));return true;}
        if(action==A::Paste) pasteSelection();
        else {
            auto task=job(Kind::Folder);
            task.name=lang::tr(L"Новая папка");
            prompt(std::move(task));
        }
        return true;
    }
    auto req=job(Kind::Copy);
    req.inputs=sources();
    if(req.inputs.empty()) {
        status(lang::tr(selected_.empty() || selected_.size()>files::maxSelection?
            L"Выберите от 1 до 1024 объектов":L"Для этого объекта используйте Проводник"));
        return true;
    }
    const auto& first=req.inputs.front().path;
    const bool one=req.inputs.size()==1;
    switch(action) {
        case A::Rename:
            if(!one) {status(lang::tr(L"Выберите один объект"));break;}
            req.kind=Kind::Rename;req.name=leafOf(first);prompt(std::move(req));break;
        case A::Trash:req.kind=Kind::Trash;prompt(std::move(req));break;
        case A::Duplicate:req.kind=Kind::Duplicate;submit(std::move(req));break;
        case A::Copy:case A::Cut:case A::Path:
            if(!copySelection(action==A::Cut,action==A::Path)) status(lang::tr(L"Буфер обмена недоступен"));
            break;
        case A::Properties:
            if(one && fe_.test) lastOpened_=first;
            else if(one && fe_.shell) fe_.shell->post([path=first]{shellops::properties(path,nullptr);},"finder properties");
            break;
        case A::Zip:{
            req.kind=Kind::Compress;
            if(!canWriteFolder()) req.folder=parentOf(first);
            auto name=one?leafOf(first):lang::tr(L"Архив");
            auto ext=name.find_last_of(L'.');
            if(one && !req.inputs.front().expected.folder() && ext && ext!=name.npos) name.resize(ext);
            if(name.size()>241) name=lang::tr(L"Архив");
            req.name=name+L".zip";
            prompt(std::move(req));break;
        }
        case A::Inspect:case A::Extract:
            req.kind=action==A::Inspect?Kind::Inspect:Kind::Extract;
            req.folder=parentOf(first);
            submit(std::move(req));break;
        default:break;
    }
    return true;
}
void FinderWindow::fileMenu(std::vector<MenuItem>& menu,bool selection) {
    using A=FileAction;
    const bool folder=canWriteFolder();
    const bool one=selected_.size()==1;
    auto it=itemAt(currentRow());
    if(!work_.active() && !folder && (!selection || !it || !drivePath(it->path)) && history_.empty()) return;
    const auto snapshot=std::make_shared<std::vector<files::Source>>(selection?sources():std::vector<files::Source>{});
    auto add=[&](A a,const wchar_t* title,const char* icon,const wchar_t* shortcut=L"") {
        MenuItem item;item.title=title;item.icon=icon;item.shortcut=shortcut;
        item.action=[this,a,snapshot,folder=folder_] {
            if(!samePath(folder,folder_)) return;
            if(!snapshot->empty()) {
                auto now=sources();
                if(!std::equal(now.begin(),now.end(),snapshot->begin(),snapshot->end(),[](auto& left,auto& right){
                    return left.path==right.path && left.expected==right.expected;
                })) {status(lang::tr(L"Выделение изменилось"));return;}
            }
            fileAction(a);
        };
        menu.push_back(std::move(item));
    };
    if(!menu.empty() && !menu.back().separator) menu.push_back(MenuItem::sep());
    if(work_.active()) {add(A::Transfer,L"Ход операции…","clock");return;}
    if(selection && !snapshot->empty()) {
        if(one && it && !it->folder && it->ext==L".zip") {
            add(A::Inspect,L"Посмотреть содержимое ZIP","eye",L"Space");
            add(A::Extract,L"Распаковать в новую папку","archivebox");
            menu.push_back(MenuItem::sep());
        }
        if(one) add(A::Rename,L"Переименовать…","pencil",L"F2");
        add(A::Duplicate,L"Дублировать","plus.square.on.square",L"Ctrl+D");
        add(A::Zip,L"Сжать в ZIP…","archivebox",L"Ctrl+K");
        menu.push_back(MenuItem::sep());
        add(A::Cut,L"Вырезать","scissors",L"Ctrl+X");
        add(A::Copy,L"Копировать","doc.on.doc",L"Ctrl+C");
        add(A::Path,L"Скопировать путь","link",L"Ctrl+Shift+C");
    } else if(folder) add(A::NewFolder,L"Новая папка…","folder.badge.plus",L"Ctrl+Shift+N");
    if(folder) add(A::Paste,L"Вставить","doc.on.clipboard",L"Ctrl+V");
    if(!history_.empty()) add(A::Undo,L"Отменить операцию","arrow.uturn.backward",L"Ctrl+Z");
    if(selection && !snapshot->empty()) {
        menu.push_back(MenuItem::sep());
        if(one) add(A::Properties,L"Свойства","info.circle",L"Ctrl+I");
        add(A::Trash,L"Переместить в Корзину…","trash",L"Del");
    }
}

void FinderWindow::submit(files::Request r,bool startPaused) {
    if(work_.active() || (fe_.test && (r.sandbox.empty() || r.sandbox!=fe_.sandbox))) return;
    minimizedWork_=false;
    feedback_.clear();KillTimer(hwnd_,kFeedback);
    startedAt_=GetTickCount64();
    if(!SetTimer(hwnd_,kFileClock,50,nullptr) || !work_.start(std::move(r),hwnd_,kWorkFinished,startPaused && fe_.test)) {
        clearCut_=0;
        KillTimer(hwnd_,kFileClock);
        fileError(lang::tr(L"Дождитесь завершения других операций"));
        return;
    }
    invalidate();
}
void FinderWindow::cleanHistory() {
    size_t bytes=0;
    for(size_t n=0;n<history_.size();++n) {
        bytes+=history_[history_.size()-1-n]->cost();
        if(n==files::maxHistory || bytes>files::maxHistoryBytes) {
            history_.erase(history_.begin(),history_.end()-n);
            break;
        }
    }
}
void FinderWindow::finishTask() {
    if(!work_.active() || !work_.ready()) return;
    const auto type=work_.kind();
    auto res=work_.take();
    KillTimer(hwnd_,kFileClock);
    if(auto p=panel();p && p->type==FilePanel::Type::Progress) closeSheet();
    if(type==Kind::Move && res.ok) clearMoved();
    clearCut_=0;
    if(type==Kind::Undo && !history_.empty() && (res.ok || res.partial)) history_.pop_back();
    if(res.undo) {history_.push_back(res.undo);cleanHistory();}
    if(!res.changes.empty()) {
        pickFolder_=folder_;pickNames_.clear();
        for(auto& change:res.changes) {
            if(!change.after.empty() && samePath(parentOf(change.after),folder_)) pickNames_.push_back(leafOf(change.after));
        }
        if(!pickNames_.empty() && !query_.empty() && !address_) setQuery(L"");
        refresh();
        if(fe_.updated) fe_.updated(true);
    }
    invalidate();
    if(res.catalog) {showCatalog(std::move(res.catalog));return;}
    if(res.partial) {
        auto note=lang::trf(L"Готово объектов — {0}. Остальные изменения остановлены.",{std::to_wstring(res.changes.size())});
        fileError(res.error.empty()?note:note+L" "+res.error);
    } else if(res.cancelled) status(lang::tr(L"Операция остановлена"));
    else if(!res.ok) fileError(res.error.empty()?lang::tr(L"Операция с файлом не удалась"):res.error);
    else if(res.refreshTags) status(lang::tr(L"Не удалось обновить теги"));
    else if(type==Kind::Trash) status(lang::tr(L"Перемещено в Корзину"));
    else if(type==Kind::Undo) status(lang::tr(L"Изменения отменены"));
    else status(lang::tr(L"Готово"));
}
void FinderWindow::applyFileSelection() {
    if(!view_ || pickNames_.empty() || !samePath(pickFolder_,folder_)) return;
    auto names=std::exchange(pickNames_,{});
    selected_.clear();
    anchor_.clear();cursor_.clear();
    for(auto& n:names) {
        auto key=keyOf(n);
        const int row=indexOf(key);
        if(row<0 || !itemAt(row) || !samePath(itemAt(row)->path,files::join(pickFolder_,n))) continue;
        selected_.insert(key);
        if(cursor_.empty()) {anchor_=cursor_=key;ensureVisible(row);}
    }
    ++rowsVersion_;
}
bool FinderWindow::fileMessage(UINT msg,WPARAM wp,LPARAM lp,LRESULT& result) {
    if(msg==kWorkFinished || (msg==WM_TIMER && wp==kFileClock)) {
        if(work_.ready()) finishTask();
        else if(work_.active()) tickProgress();
        return true;
    }
    if(msg==WM_CLOSE && busy()) {
        if(work_.active()) showProgress(true);
        return true;
    }
    if(msg==WM_QUERYENDSESSION && busy()) {result=FALSE;return true;}
    if(msg==WM_DESTROY) drops_.detach();
    if(msg==WM_NCDESTROY) {
        KillTimer(hwnd_,kFileClock);
        work_.cancel();
    }
    if(auto* p=panel()) {
        if(msg==WM_SYSKEYDOWN && (wp==VK_UP || wp==VK_LEFT || wp==VK_RIGHT)) return true;
        if(msg==WM_MOUSEWHEEL && p->type==FilePanel::Type::Zip) {
            p->wheel+=GET_WHEEL_DELTA_WPARAM(wp);
            auto delta=std::exchange(p->wheel,p->wheel%WHEEL_DELTA)/WHEEL_DELTA;
            p->first=std::clamp(p->first-delta*3,0,std::max(0,int(p->visible.size())-p->page));
            invalidate();
            return true;
        }
        if(msg==WM_LBUTTONDBLCLK && p->type==FilePanel::Type::Zip) {
            auto& s=*sheets_.back();
            float x=float(GET_X_LPARAM(lp))-s.rect.x,y=float(GET_Y_LPARAM(lp))-s.rect.y;
            if(p->rows.contains(x,y) && p->step>0) {
                catalogStep(*p,p->first+int((y-p->rows.y)/p->step));
                catalogEnter(*p);
            }
            return true;
        }
    }
    return false;
}
} // namespace tahoe::finder
