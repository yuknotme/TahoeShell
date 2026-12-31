#include "finder/FinderWindow.h"
#include "finder/FileInternal.h"
#include "finder/FinderLink.h"
#include "platform/ShellOps.h"
#include "core/Lang.h"

namespace tahoe::finder {
std::wstring FinderWindow::dropAt(POINT screen) const {
    if(destroyed_ || work_.active() || sheetOpen() || !hwnd_ || !ScreenToClient(hwnd_,&screen)) return {};
    const float x=float(screen.x),y=float(screen.y),local=x-offsetX();
    if(x<0 || y<0 || x>=width_ || y>=height_) return {};
    auto valid=[&](const std::wstring& path) {
        return path.size()>=3 && path[1]==L':' && validAddress(path) &&
            (!fe_.test || (!fe_.sandbox.empty() && files::containsPath(fe_.sandbox,path)))?path:std::wstring{};
    };
    if(local<0) {
        auto i=placeAt(x,y);
        return i>=0?valid(places_[i].path):std::wstring{};
    }
    const auto l=browserLayout();
    if(y<l.body.y) {
        if(auto index=tabAt(x,y);index>=0) return valid(size_t(index)==activeTab_?folder_:tabs_[index].folder);
        for(auto& b:buttons_) if(b.box.contains(local,y)) {
            if(b.type==Tool::Step) return valid(b.path);
            if(b.type==Tool::Parent) return valid(parentOf(folder_));
        }
        return {};
    }
    if(!currentFolder()) return {};
    if(l.style==ViewStyle::Columns) {
        for(auto side:{-1,1}) {
            auto& n=side<0?before_:after_;
            auto box=side<0?l.before:l.after;
            if(!box.w || !box.contains(local,y)) continue;
            if(n.view && l.step>0.f) {
                int i=int((y-box.y+n.scroll)/l.step);
                if(i>=0 && i<int(n.view->order.size())) {
                    auto& item=n.view->list->items[n.view->order[i]];
                    if(item.folder) return valid(item.path);
                }
            }
            return valid(n.folder);
        }
    }
    if(auto it=itemAt(browserRow(x,y));it && it->folder) return valid(it->path);
    return canWriteFolder()?valid(folder_):std::wstring{};
}
void FinderWindow::highlightDrop(std::wstring path) {
    if(dropHint_==path) return;
    dropHint_=std::move(path);
    ++rowsVersion_;invalidate();
}
void FinderWindow::registerDrops() {
    drops_.hover=[this](POINT pt,bool supported){
        highlightDrop(supported?dropAt(pt):std::wstring{});
        return !dropHint_.empty();
    };
    drops_.leave=[this]{highlightDrop({});};
    drops_.receive=[this](POINT pt,std::vector<files::Source> group,DWORD keys) {
        auto destination=dropAt(pt);
        if(destination.empty() || group.empty() || !samePath(destination,dropHint_)) return false;
        for(auto& src:group) {
            if((fe_.test && !files::containsPath(fe_.sandbox,src.path)) || files::containsPath(src.path,destination) ||
               (!(keys&MK_CONTROL) && samePath(destination,parentOf(src.path)))) return false;
        }
        auto req=job(files::Kind::Copy);
        req.inputs=std::move(group);req.folder=destination;
        submit(std::move(req));
        return work_.active();
    };
    drops_.attach(hwnd_);
}

int FinderWindow::tabAt(float x,float y) const {
    if(tabs_.size()<2 || !browserLayout().tabs.contains(x-offsetX(),y)) return -1;
    for(auto& b:buttons_) if(b.type==Tool::Tab && b.box.contains(x-offsetX(),y) && size_t(b.index)<tabs_.size())
        return b.index;
    return -1;
}
void FinderWindow::beginPull(int tab,float x,float y) {
    pull_={};
    pull_.tab=tab;pull_.startX=x;pull_.startY=y;
    pull_.version=generation_;
    if(tab<0) pull_.key=cursor_;
    drag_=Drag::Content;
}
void FinderWindow::contentDragMove(float x,float y) {
    if(pull_.version!=generation_) {contentCaptureLost();return;}
    if(!pull_.moved && std::max(std::abs(x-pull_.startX),std::abs(y-pull_.startY))<pt(5)) return;
    pull_.moved=true;
    if(pull_.tab>=0) {
        auto target=tabAt(x,y);
        if(target!=pull_.target) {pull_.target=target;invalidate();}
        return;
    }
    auto inputs=sources();
    const bool same=!pull_.key.empty() && pull_.key==cursor_ && selected_.contains(cursor_);
    drag_=Drag::None;cancelContentPress();
    if(!same || inputs.empty() || nativeDrag_) return;
    if(!fe_.test && GetCapture()==hwnd_) ReleaseCapture();
    std::vector<std::wstring> selected;
    for(auto& src:inputs) selected.push_back(src.path);
    nativeDrag_=true;
    auto data=shellops::fileData(selected,false);
    if(fe_.test) testOutgoing_=data;
    else if(data) {
        DWORD effect=0;
        SHDoDragDrop(hwnd_,data.Get(),nullptr,DROPEFFECT_COPY,&effect);
    }
    nativeDrag_=false;
    highlightDrop({});
    invalidate();
}
void FinderWindow::contentDragEnd(float x,float y) {
    auto pull=std::exchange(pull_,{});
    invalidate();
    if(pull.version!=generation_) {cancelContentPress();return;}
    if(pull.tab<0) {releaseContent(x,y);return;}
    if(!pull.moved) {
        if(tabAt(x,y)==pull.tab) setTab(pull.tab);
        return;
    }
    if(int target=tabAt(x,y);target>=0) {moveTab(pull.tab,target);return;}
    if(std::abs(y-pull.startY)<pt(42) && x>=0 && x<width_) return;
    POINT pt{LONG(x),LONG(y)};ClientToScreen(hwnd_,&pt);
    splitTab(pull.tab,pt,false);
}
void FinderWindow::contentCaptureLost() {
    drag_=Drag::None;
    cancelContentPress();
    invalidate();
}
void FinderWindow::moveTab(int from,int to) {
    if(from==to || size_t(from)>=tabs_.size() || size_t(to)>=tabs_.size()) return;
    saveTab();
    Tab moved=std::move(tabs_[from]);
    tabs_.erase(tabs_.begin()+from);
    tabs_.insert(tabs_.begin()+to,std::move(moved));
    const bool current=activeTab_==size_t(from);
    activeTab_=size_t(to);
    if(!current) loadTab();else invalidate();
}
bool FinderWindow::splitTab(int tab,POINT point,bool forceNew) {
    if(tabs_.size()<2 || size_t(tab)>=tabs_.size() || !fe_.destination || busy() || sheetOpen()) return false;
    saveTab();
    const auto snapshot=tabs_[tab];
    if(snapshot.folder.empty()) return false;
    FinderWindow* target=forceNew?nullptr:fe_.destination(point,{});
    if(target==this) return false;
    if(!forceNew && !target && PtInRect(&rect_,point)) return false;
    const bool separate=!target;
    if(!target) target=fe_.destination(point,snapshot.folder);
    if(!target || target==this || target->busy() || target->sheetOpen() ||
       target->tabs_.size()>=maxTabs || (separate && target->tabs_.size()!=1)) {
        status(lang::tr(L"Вкладка осталась в этом окне"));return false;
    }
    if(separate) target->tabs_[0]=snapshot;
    else {
        target->saveTab();
        auto local=point;ScreenToClient(target->hwnd_,&local);
        int hit=target->tabAt(float(local.x),float(local.y));
        const auto at=hit<0?target->activeTab_+1:size_t(hit);
        target->tabs_.insert(target->tabs_.begin()+at,snapshot);target->activeTab_=at;
    }
    target->loadTab();
    if(!fe_.test) target->activate();
    tabs_.erase(tabs_.begin()+tab);
    if(size_t(tab)==activeTab_) {activeTab_=std::min(activeTab_,tabs_.size()-1);loadTab();}
    else {
        if(size_t(tab)<activeTab_) --activeTab_;
        layoutContent();invalidate();
    }
    return true;
}
void FinderWindow::tabMenu(int i,float x,float y) {
    if(size_t(i)>=tabs_.size()) return;
    auto count=tabs_.size();
    std::vector<MenuItem> menu;
    auto add=[&](const wchar_t* title,std::string icon,std::function<void()> action) {
        MenuItem m;m.title=title;m.icon=std::move(icon);
        m.action=[this,i,count,action] {
            if(tabs_.size()==count && size_t(i)<tabs_.size() && !sheetOpen()) action();
        };
        menu.push_back(std::move(m));
    };
    add(L"Дублировать вкладку","doc.on.doc",[this,i] {
        if(tabs_.size()>=maxTabs) {status(lang::tr(L"В окне уже 24 вкладки"));return;}
        saveTab();
        auto copy=tabs_[i];
        tabs_.insert(tabs_.begin()+i+1,std::move(copy));activeTab_=size_t(i)+1;loadTab();
    });
    if(fe_.destination && count>1) add(L"Перенести в новое окно","macwindow",[this,i] {splitTab(i,{},true);});
    menu.push_back(MenuItem::sep());
    add(L"Закрыть вкладку","xmark",[this,i]{closeTab(i);});
    add(L"Закрыть остальные вкладки","xmark.circle",[this,i]{
        setTab(i);
        while(tabs_.size()>1) closeTab(activeTab_==0?1:0);
    });
    present(std::move(menu),x,y);
}
} // namespace tahoe::finder
