#include "finder/FinderWindow.h"
#include "finder/FinderLink.h"
#include "finder/BrowserCommands.h"
#include "platform/ExplorerSelection.h"
#include "platform/FileTags.h"
#include "platform/LocalPreview.h"
#include "platform/Launcher.h"
#include "core/Lang.h"
#include "core/Paths.h"
#include <shellapi.h>
#include <shlwapi.h>

namespace tahoe::finder {
namespace {
std::wstring readStart(const std::wstring& path) {
    if(!preview::accessible(path)) return {};
    HANDLE file=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,
                            OPEN_EXISTING,FILE_FLAG_SEQUENTIAL_SCAN|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if(file==INVALID_HANDLE_VALUE) return {};
    char b[8192]{};DWORD n=0;
    const bool ok=GetFileType(file)==FILE_TYPE_DISK && ReadFile(file,b,sizeof(b),&n,nullptr);
    CloseHandle(file);
    if(!ok || !n) return {};
    std::wstring value;
    if(n>=2 && uint8_t(b[0])==0xff && uint8_t(b[1])==0xfe) {
        value.resize((n-2)/2);std::memcpy(value.data(),b+2,value.size()*2);
    } else {
        if(std::find(b,b+n,'\0')!=b+n) return {};
        int offset=n>=3 && !std::memcmp(b,"\xef\xbb\xbf",3)?3:0;
        for(int trim=0;trim<4 && int(n)>offset+trim;++trim) {
            int len=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,b+offset,int(n)-offset-trim,nullptr,0);
            if(len<=0) continue;
            value.resize(len);
            MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,b+offset,int(n)-offset-trim,value.data(),len);
            break;
        }
    }
    for(auto& c:value) if(c<' ' && c!=L'\n' && c!=L'\r' && c!=L'\t') c=L' ';
    return value;
}

}

int FinderWindow::currentRow() const {
    if(!view_ || view_->order.empty() || !currentFolder()) return -1;
    auto pos=indexOf(cursor_);
    if(pos<0 && !selected_.empty()) pos=indexOf(*selected_.begin());
    if(pos<0 && (inspecting_ || mode_==ViewStyle::Gallery)) pos=0;
    return pos;
}
bool FinderWindow::currentFolder() const {
    return view_ && view_->list && samePath(view_->list->folder,folder_) && (!restoring_ || view_->list->generation==generation_);
}
BrowserLayout FinderWindow::browserLayout() const {
    return BrowserLayout::make(mode_,width_-offsetX(),height_,scale_,pt(T().toolbarHeight),pt(FT().listHeaderHeight),
        int(testRows()),currentRow(),tabs_.size()>1,!parentOf(folder_).empty() && (fe_.sandbox.empty() || !samePath(fe_.sandbox,folder_)),inspecting_);
}
float FinderWindow::listTop() const {return browserLayout().bar.bottom();}
void FinderWindow::setMode(ViewStyle mode) {
    if(unsigned(mode)>unsigned(ViewStyle::Gallery)) return;
    inspecting_=false;mode_=mode;
    setToolSelected("view",int(mode_));
    spec_.layeredContent=mode_==ViewStyle::List;
    scroll_.jumpTo(0);++rowsVersion_;
    layoutContent();
    if(mode_==ViewStyle::Gallery && selected_.empty() && currentFolder() && testRows()) selectOnly(0);
    if(auto i=currentRow();i>=0) ensureVisible(i);
    selectionChanged();invalidate();
}
void FinderWindow::showPreview(bool on) {
    if(on && (currentRow()<0 || !itemAt(currentRow()))) return;
    if(!on && !inspecting_) return;
    if(!on) {setMode(mode_);return;}
    inspecting_=true;spec_.layeredContent=false;layoutContent();selectionChanged();invalidate();
}
void FinderWindow::remember(const std::wstring& path) {
    if(path.empty() || !isFileSystemPath(path) || path.starts_with(L"\\\\")) return;
    std::erase_if(visited_,[&](auto& other){return samePath(other,path);});
    visited_.insert(visited_.begin(),path);
    if(visited_.size()>40) visited_.resize(40);
}
void FinderWindow::windowLimitReached() {status(lang::tr(L"Закройте лишние окна Finder"));}
void FinderWindow::status(std::wstring message) {
    feedback_=std::move(message);
    SetTimer(hwnd_,kFeedback,2600,nullptr);invalidate();
}
void FinderWindow::beginAddress() {
    if(address_) return;
    filterBeforeAddress_=query_;address_=true;searchFocused_=true;
    setQuery(isFileSystemPath(folder_)?folder_:L"");
    searchEdit_.selectAll();updateBlink();invalidate();
}
void FinderWindow::endAddress(bool submit) {
    if(!address_) return;
    auto value=query_;
    address_=false;searchFocused_=false;
    setQuery(filterBeforeAddress_);filterBeforeAddress_.clear();
    if(submit) {
        if(value.size()>=2 && value.front()==L'"' && value.back()==L'"') value=value.substr(1,value.size()-2);
        std::replace(value.begin(),value.end(),L'/',L'\\');
        value=normalizeFolder(value);
        if(validAddress(value)) navigate(value);
        else status(lang::tr(L"Введите полный путь к папке"));
    }
    updateBlink();invalidate();
}
void FinderWindow::onSearchSubmit() {
    if(address_) {endAddress(true);return;}
    if(currentFolder() && testRows()) moveCursor(0,false);
}

void FinderWindow::saveTab() {
    if(tabs_.empty() || activeTab_>=tabs_.size()) return;
    auto& t=tabs_[activeTab_];
    if(restoring_) {t=*restoring_;return;}
    t.folder=folder_;t.title=title_;t.scroll=contentScroll();t.mode=mode_;
    t.sort=sortKey_;t.ascending=sortAsc_;t.hidden=hidden_;
    t.back=back_;t.forward=forward_;
    t.query=address_?filterBeforeAddress_:query_;
    t.cursor=cursor_;t.anchor=anchor_;t.selected.clear();
    if(selected_.size()<=1024) t.selected=selected_;
    else if(!cursor_.empty()) t.selected.insert(cursor_);
}
void FinderWindow::loadTab() {
    const auto& t=tabs_[activeTab_];
    if(t.folder.empty()) return;
    endAddress(false);
    switching_=true;inspecting_=false;
    restoring_=t;
    back_=t.back;forward_=t.forward;sortKey_=t.sort;sortAsc_=t.ascending;hidden_=t.hidden;
    mode_=t.mode;spec_.layeredContent=mode_==ViewStyle::List;setToolSelected("view",int(mode_));
    view_.reset();listing_.reset();cursor_.clear();anchor_.clear();selected_.clear();
    searchFocused_=false;
    setFolder(t.folder,L"");
    setQuery(t.query);
    scroll_.jumpTo(0);layoutContent();
    switching_=false;invalidate();
}
void FinderWindow::restoreTabSelection() {
    if(!restoring_ || !view_ || !samePath(folder_,restoring_->folder)) return;
    auto t=std::move(*restoring_);restoring_.reset();
    selected_.clear();
    for(auto& k:t.selected) if(view_->rowOfKey.contains(k)) selected_.insert(k);
    cursor_=indexOf(t.cursor)>=0?t.cursor:L"";anchor_=indexOf(t.anchor)>=0?t.anchor:cursor_;
    scroll_.jumpTo(std::clamp(t.scroll,0.f,scroll_.max()));
}
void FinderWindow::setTab(size_t at) {
    if(at>=tabs_.size() || at==activeTab_) return;
    saveTab();activeTab_=at;loadTab();
}
void FinderWindow::newTab(std::wstring path,bool restore) {
    if(tabs_.size()>=maxTabs) {status(lang::tr(L"В окне уже 24 вкладки"));return;}
    if(restore && closedTabs_.empty()) return;
    saveTab();Tab next;
    if(restore) {next=std::move(closedTabs_.back());closedTabs_.pop_back();}
    else {
        next.folder=path.empty()?folder_:normalizeFolder(path);
        next.title=path.empty()?title_:leafOf(next.folder);
        next.mode=mode_;next.sort=sortKey_;next.ascending=sortAsc_;next.hidden=hidden_;
    }
    if(next.folder.empty()) return;
    tabs_.insert(tabs_.begin()+activeTab_+1,std::move(next));++activeTab_;loadTab();
}
void FinderWindow::closeTab(size_t at) {
    if(at>=tabs_.size()) return;
    if(tabs_.size()==1) {PostMessageW(hwnd_,WM_CLOSE,0,0);return;}
    saveTab();
    closedTabs_.push_back(std::move(tabs_[at]));
    if(closedTabs_.size()>8) closedTabs_.erase(closedTabs_.begin());
    tabs_.erase(tabs_.begin()+at);
    if(at==activeTab_) {activeTab_=std::min(activeTab_,tabs_.size()-1);loadTab();}
    else {if(at<activeTab_) --activeTab_;layoutContent();invalidate();}
}

void FinderWindow::loadNeighbour(Neighbour& n,std::wstring path,int side) {
    if(n.folder==path) return;
    n.files.cancel();n.sorted.cancel();n.worker.cancelPending();n.folder=std::move(path);
    n.view.reset();n.scroll=0;n.wheel=0;
    if(n.folder.empty()) return;
    auto options=enumOptions();options.lightweight=true;
    enumerateAsync(n.worker,n.files.begin(hwnd_,side<0?WM_FINDER_PARENT:WM_FINDER_CHILD),generation_,n.folder,options);
}
void FinderWindow::updateNeighbours() {
    const auto l=browserLayout();
    const bool active=mode_==ViewStyle::Columns && !inspecting_ && currentFolder() && view_->list->fileSystem;
    const auto* it=active?itemAt(currentRow()):nullptr;
    loadNeighbour(before_,active && l.before.w>0?parentOf(folder_):L"",-1);
    // Only enumerate a local, resident subfolder on selection. Other paths
    // require the user's explicit open.
    loadNeighbour(after_,it && it->folder && preview::present(it->attrs) &&
        !it->path.starts_with(L"\\\\") && preview::fixedDisk(it->path)?it->path:L"",1);
}
void FinderWindow::loadExcerpt(const Item* it) {
    std::wstring path;
    if(it && !it->folder && !it->link && readable(it->ext) && preview::present(it->attrs)) path=it->path;
    if(path==textPath_) return;
    textJobs_.cancelPending();textInbox_.cancel();textPreview_.clear();textPath_=path;
    if(path.empty()) return;
    auto ticket=textInbox_.begin(hwnd_,WM_FINDER_TEXT);
    textJobs_.submit([ticket,path]{if(ticket.current()) ticket.send(readStart(path));});
}
void FinderWindow::selectionChanged() {
    updateNeighbours();
    if(inspecting_ || mode_==ViewStyle::Gallery || mode_==ViewStyle::Columns) loadExcerpt(itemAt(currentRow()));
    else loadExcerpt(nullptr);
}
void FinderWindow::readFavorites() {
    favorites_.clear();
    if(fe_.storage.empty()) return;
    const auto path=fe_.storage+L"\\finder-favorites.json";
    WIN32_FILE_ATTRIBUTE_DATA data{};
    if(!GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&data) || data.nFileSizeHigh ||
       data.nFileSizeLow>1024*1024 || !preview::present(data.dwFileAttributes)) return;
    bool ok=false;
    auto values=Json::parse(readFileUtf8(path,&ok));
    if(ok && values.isArray()) for(auto& row:values.items()) {
        if(favorites_.size()>=40) break;
        auto folder=widen(row.str(""));
        if(validAddress(folder)) favorites_.push_back(folder);
    }
}
void FinderWindow::refreshSidebar() {
    places_.clear();
    places_.push_back({L"Недавние",true,L"tahoe:recent","clock",{},0});
    for(auto& p:systemPlaces_) if(p.section==0) places_.push_back(p);
    for(auto& path:favorites_) {
        if(std::none_of(places_.begin(),places_.end(),[&](auto& p){return samePath(path,p.path);}))
            places_.push_back({leafOf(path),false,path,"folder",{},0});
    }
    for(auto& p:systemPlaces_) if(p.section!=0) places_.push_back(p);
    places_.push_back({L"Сеть",true,L"tahoe:network","network",{},1});
    for(size_t i=0;i<std::size(filetags::palette);++i)
        places_.push_back({filetags::palette[i].label,true,L"tahoe:tag:"+std::to_wstring(i),"circle.fill",{},2});
    layoutContent();updateTitle();invalidate();
}
void FinderWindow::toggleFavorite(const std::wstring& path) {
    if(!validAddress(path) || fe_.storage.empty()) return;
    auto next=favorites_;
    auto existing=std::find_if(next.begin(),next.end(),[&](auto& p){return samePath(p,path);});
    if(existing!=next.end()) next.erase(existing);
    else if(next.size()<40) next.push_back(path);
    else {status(lang::tr(L"Избранное заполнено"));return;}
    Json doc=Json::array();
    for(auto& p:next) doc.push(Json(narrow(p)));
    if(!writeFileUtf8(fe_.storage+L"\\finder-favorites.json",doc.dump(0))) {status(lang::tr(L"Не удалось сохранить избранное"));return;}
    favorites_=std::move(next);
    refreshSidebar();
    if(fe_.updated) fe_.updated(false);
}

void FinderWindow::applyTag(const Item& item,int index) {
    if(fe_.storage.empty()) return;
    auto ticket=editInbox_.begin(hwnd_,WM_FINDER_EDIT);
    auto path=item.path;
    if(!editJobs_.submit([path,index,root=fe_.storage,ticket] {
        filetags::Records rows;
        bool ok=filetags::update(root,path,index,rows);
        ticket.send({path,ok});
    },16,false)) status(lang::tr(L"Не удалось изменить тег"));
}
void FinderWindow::sendToExplorer(bool select,const std::wstring& path) {
    if(path.empty()) return;
    if(fe_.test) {lastOpened_=path;return;}
    if(fe_.shell) fe_.shell->post([path,select] {
        if(select) selectInFolder(path);
        else openShellPath(path);
    },"finder explore");
}

UINT FinderWindow::menuFlags() const {
    using namespace finder;
    auto row=itemAt(currentRow());
    const bool file=row && selected_.size()<=files::maxSelection && !selected_.empty() &&
        row->path.size()>3 && row->path[1]==L':';
    const bool single=file && selected_.size()==1;
    return (sheetOpen()?0:Active)|(canWriteFolder()?LocalFolder:0)|(file?LocalSelection:0)|
        (single?Single:0)|(single && row->ext==L".zip" && !row->folder?HasZip:0)|
        (work_.active()?Working:0)|UINT(mode_)|(inspecting_?HasPreview:0)|(hidden_?ShowHidden:0)|
        (back_.empty()?0:CanBack)|(forward_.empty()?0:CanForward)|(parentOf(folder_).empty()?0:CanUp)|
        (currentRow()>=0?CanSelect:0)|(closedTabs_.empty()?0:CanReopen)|(tabs_.size()>1?Several:0)|
        (isFileSystemPath(folder_)?FileSystem:0);
}

bool FinderWindow::menuAction(UINT command) {
    if(sheetOpen() || !enabled(Command(command),menuFlags())) return false;
    using C=Command;
    switch(C(command)) {
        case C::NewWindow:if(fe_.newWindow) fe_.newWindow(folder_);break;
        case C::NewTab:newTab();break;
        case C::CloseTab:closeTab(activeTab_);break;
        case C::ReopenTab:newTab({},true);break;
        case C::Next:setTab((activeTab_+1)%tabs_.size());break;
        case C::Previous:setTab((activeTab_+tabs_.size()-1)%tabs_.size());break;
        case C::Icons:case C::List:case C::Columns:case C::Gallery:
            setMode(ViewStyle(command-UINT(C::Icons)));break;
        case C::Hidden:hidden_=!hidden_;refresh();break;
        case C::Refresh:refresh();break;
        case C::Preview:
        if(!inspecting_ && (menuFlags()&HasZip)) return fileAction(FileAction::Inspect);
        showPreview(!inspecting_);break;
    case C::Folder:return fileAction(FileAction::NewFolder);
    case C::Rename:return fileAction(FileAction::Rename);
    case C::Pack:return fileAction(FileAction::Zip);
    case C::Trash:return fileAction(FileAction::Trash);
    case C::Inspect:return fileAction(FileAction::Inspect);
    case C::Properties:return fileAction(FileAction::Properties);
    case C::Transfer:return fileAction(FileAction::Transfer);
        case C::Back:goBack();break;
        case C::Forward:goForward();break;
        case C::Up:goUp();break;
        case C::Recent:navigate(L"tahoe:recent");break;
        case C::Address:beginAddress();break;
        case C::Search:
            if(address_) endAddress(false);
            searchFocused_=true;searchEdit_.selectAll();updateBlink();invalidate();break;
        case C::Explorer:sendToExplorer(false,folder_);break;
        default:return false;
    }
    return true;
}
bool FinderWindow::browserMessage(UINT msg,WPARAM wp,LPARAM lp,LRESULT& result) {
    if(msg==WM_NCDESTROY) {RemovePropW(hwnd_,kBrowserFlags);publishedFlags_=0;}
    if(msg==kBrowserCommand) {result=!lp && wp<=UINT(Command::Transfer) && menuAction(UINT(wp));return true;}
    if(msg==WM_TIMER && wp==kFeedback) {KillTimer(hwnd_,wp);feedback_.clear();invalidate();return true;}
    if(msg==WM_FINDER_TEXT) {
        if(auto text=textInbox_.take()) {textPreview_=std::move(*text);invalidate();}
        return true;
    }
    if(msg==WM_FINDER_EDIT) {
        if(auto update=editInbox_.take()) {
            if(!update->second) status(lang::tr(L"Не удалось изменить тег"));
            else {refresh();if(fe_.updated) fe_.updated(true);}
        }
        return true;
    }
    if(msg==WM_FINDER_PARENT || msg==WM_FINDER_CHILD) {
        auto& n=msg==WM_FINDER_PARENT?before_:after_;
        if(auto files=n.files.take();files && *files && samePath(n.folder,(*files)->folder)) {
            auto target=msg==WM_FINDER_PARENT?WM_FINDER_PARENT_VIEW:WM_FINDER_CHILD_VIEW;
            buildViewAsync(n.worker,n.sorted.begin(hwnd_,target),generation_,*files,SortKey::Name,true,L"");
        }
        return true;
    }
    if(msg==WM_FINDER_PARENT_VIEW || msg==WM_FINDER_CHILD_VIEW) {
        auto& n=msg==WM_FINDER_PARENT_VIEW?before_:after_;
        if(auto rows=n.sorted.take();rows && *rows && (*rows)->list && samePath(n.folder,(*rows)->list->folder)) {
            n.view=*rows;
            if(&n==&before_) {
                auto it=n.view->rowOfKey.find(keyOf(leafOf(folder_)));
                if(it!=n.view->rowOfKey.end()) {
                    auto l=browserLayout();
                    n.scroll=std::clamp(it->second*l.step-l.before.h*.42f,0.f,std::max(0.f,l.step*n.view->order.size()-l.before.h));
                }
            }
            invalidate();
        }
        return true;
    }
    if(msg==WM_MOUSEWHEEL && !sheetOpen()) {
        POINT p{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)};
        ScreenToClient(hwnd_,&p);
        return browserWheel(float(p.x),float(p.y),GET_WHEEL_DELTA_WPARAM(wp));
    }
    if(msg==WM_CONTEXTMENU && !sheetOpen() && lp==-1) {contextMenu(0,0,true);return true;}
    if(msg==WM_RBUTTONUP && !sheetOpen()) {contextMenu(float(GET_X_LPARAM(lp)),float(GET_Y_LPARAM(lp)));return true;}
    if(msg==WM_MBUTTONUP && !sheetOpen()) {
        auto x=GET_X_LPARAM(lp)-offsetX(),y=float(GET_Y_LPARAM(lp));
        for(auto b:buttons_) if((b.type==Tool::Tab || b.type==Tool::Close) && b.box.contains(x,y)) {closeTab(b.index);return true;}
        if(auto item=itemAt(browserRow(x+offsetX(),y));item && item->folder) newTab(item->path);
        return true;
    }
    return false;
}
bool FinderWindow::browserWheel(float x,float y,int delta) {
    auto l=browserLayout();x-=offsetX();
    if(x<0) return false;
    if(l.style==ViewStyle::Gallery) {
        galleryWheel_+=delta;
        if(int count=galleryWheel_/WHEEL_DELTA) {
            galleryWheel_%=WHEEL_DELTA;
            moveCursor(currentRow()-count,false);
        }
        return true;
    }
    if(l.style!=ViewStyle::Columns) return false;
    auto wheel=[&](Neighbour& n,RectF area) {
        if(!n.view || !area.w || !area.contains(x,y)) return false;
        n.scroll=std::clamp(n.scroll-3.f*l.step*delta/WHEEL_DELTA,0.f,std::max(0.f,n.view->order.size()*l.step-area.h));
        invalidate();return true;
    };
    return wheel(before_,l.before) || wheel(after_,l.after);
}
int FinderWindow::browserRow(float x,float y) const {
    if(!currentFolder() || x<offsetX()) return -1;
    auto l=browserLayout();
    return l.style==ViewStyle::List?rowAt(y):l.hit(x-offsetX(),y,drawScroll());
}

bool FinderWindow::runKey(UINT msg,WPARAM wp) {
    if(sheetOpen()) return false;
    if(msg==WM_SYSKEYDOWN && wp==VK_UP && !searchFocused_) {goUp();return true;}
    if(msg!=WM_KEYDOWN) return false;
    const bool ctrl=ctrlDown(),shift=shiftDown();
    if(!searchFocused_ && !address_ && fileKey(wp,ctrl,shift)) return true;
    if(ctrl) {
        if(wp>='1' && wp<='4') {setMode(ViewStyle(wp-'1'));return true;}
        if(wp=='W') {closeTab(activeTab_);return true;}
        if(wp=='N') {if(fe_.newWindow) fe_.newWindow(folder_);return true;}
        if(wp=='T') {newTab({},shift);return true;}
        if(wp==VK_TAB) {setTab((activeTab_+(shift?tabs_.size()-1:1))%tabs_.size());return true;}
        if(wp=='L') {beginAddress();return true;}
        if(wp=='F' && address_) endAddress(false);
        if(shift && wp==VK_OEM_PERIOD) {hidden_=!hidden_;refresh();return true;}
    }
    if(address_ && wp==VK_ESCAPE) {endAddress(false);return true;}
    if(searchFocused_) return false;
    if(wp==VK_APPS || (shift && wp==VK_F10)) {contextMenu(0,0,true);return true;}
    if(wp==VK_BACK) {goUp();return true;}
    if(wp==VK_ESCAPE && inspecting_) {showPreview(false);return true;}
    if(wp==VK_F3 || (wp==VK_SPACE && !ctrl)) {
        typeBuf_.clear();showPreview(!inspecting_);return true;
    }
    if(!currentFolder()) return false;
    auto l=browserLayout();
    const int row=currentRow();
    if(wp==VK_RETURN) {
        if(ctrl) {if(auto it=itemAt(row)) sendToExplorer(true,it->path);}
        else openSelection();
        return true;
    }
    if(ctrl || l.style==ViewStyle::List) return false;
    if(l.style==ViewStyle::Columns) {
        if(wp==VK_LEFT) {goUp();return true;}
        if(wp==VK_RIGHT) {
            if(auto it=itemAt(row);it && it->folder) openItem(*it);
            return true;
        }
    }
    const int page=l.style==ViewStyle::Gallery?l.film:std::max(1,int(l.body.h/l.step)-1)*l.columns;
    int delta=0;
    switch(wp) {
    case VK_LEFT: delta=-1;break;
    case VK_RIGHT: delta=1;break;
    case VK_UP: delta=-l.columns;break;
    case VK_DOWN: delta=l.columns;break;
    case VK_PRIOR: delta=-page;break;
    case VK_NEXT: delta=page;break;
    default: return false;
    }
    moveCursor(row>=0?row+delta:(delta<0?l.count-1:0),shift);return true;
}

bool FinderWindow::browserPress(UINT msg,float x,float y) {
    x-=offsetX();
    if(address_ && !searchFocused_) endAddress(false);
    const auto l=browserLayout();
    if(y<l.bar.bottom()) {
        for(auto button:buttons_) if(button.box.contains(x,y)) {
            switch(button.type) {
            case Tool::Folder:fileAction(FileAction::NewFolder);break;
            case Tool::Work:showProgress(true);break;
            case Tool::Add:newTab();break;
            case Tool::Close:closeTab(button.index);break;
            case Tool::Tab:beginPull(button.index,x+offsetX(),y);break;
            case Tool::Step:if(ctrlDown()) newTab(button.path);else navigate(button.path);break;
            case Tool::Parent:goUp();break;
            case Tool::Preview:showPreview(!inspecting_);break;
            case Tool::Clear:setQuery(L"");break;
            case Tool::MoreTabs:{
                std::vector<MenuItem> menu;
                for(size_t i=0;i<tabs_.size();++i) {
                    MenuItem m;m.raw=true;m.title=i==activeTab_?title_:tabs_[i].title;m.checked=i==activeTab_;
                    m.action=[this,i]{setTab(i);};menu.push_back(std::move(m));
                }
                present(std::move(menu),button.box.x+offsetX(),button.box.bottom());break;
            }
            case Tool::Actions:actionMenu(button.box.x+offsetX(),button.box.bottom());break;
            }
            return true;
        }
        if(l.tabs.h>0 && l.tabs.contains(x,y) && msg==WM_LBUTTONDBLCLK) newTab();
        return true;
    }
    if(!currentFolder()) return true;
    if(l.style==ViewStyle::Gallery && y<l.strip.y) {
        if(l.art.contains(x,y)) {
            if(msg==WM_LBUTTONDBLCLK && itemAt(currentRow())) openItem(*itemAt(currentRow()));
            else if(inspecting_) showPreview(false);
        }
        return true;
    }
    if(l.style!=ViewStyle::Columns) return false;
    auto choose=[&](const Neighbour& n,RectF a) {
        if(!a.w || !a.contains(x,y)) return false;
        int i=int((y-a.y+n.scroll)/l.step);
        if(n.view && i>=0 && i<int(n.view->order.size())) {
            auto item=n.view->list->items[n.view->order[i]];
            if(ctrlDown() && item.folder) newTab(item.path);
            else if(item.folder || msg==WM_LBUTTONDBLCLK) openItem(item);
            else setFolder(n.folder,item.name);
        }
        return true;
    };
    return choose(before_,l.before) || choose(after_,l.after);
}

void FinderWindow::present(std::vector<MenuItem> items,float x,float y) {
    if(fe_.test) {testMenu_=std::move(items);return;}
    if(!env_.menus || items.empty()) return;
    POINT p{LONG(std::round(x)),LONG(std::round(y))};ClientToScreen(hwnd_,&p);
    env_.menus->openAt(std::move(items),p,monitor_,backdrop_);
    if(env_.menuSoon) env_.menuSoon();
}

namespace {
MenuItem command(std::wstring title,std::string icon,std::function<void()> action,std::wstring shortcut={}) {
    MenuItem m;m.title=std::move(title);m.icon=std::move(icon);m.action=std::move(action);m.shortcut=std::move(shortcut);
    return m;
}
}
void FinderWindow::actionMenu(float x,float y) {
    std::vector<MenuItem> items;
    fileMenu(items,false);
    if(!items.empty()) items.push_back(MenuItem::sep());
    items.push_back(command(L"Новая вкладка","plus",[this]{newTab();},L"Ctrl+T"));
    if(fe_.newWindow) items.push_back(command(L"Новое окно","macwindow",[this]{fe_.newWindow(folder_);},L"Ctrl+N"));
    if(!closedTabs_.empty()) items.push_back(command(L"Вернуть закрытую вкладку","arrow.uturn.backward",[this]{newTab({},true);},L"Ctrl+Shift+T"));
    items.push_back(MenuItem::sep());
    auto views=command(L"Вид","square.grid.2x2",{});
    const wchar_t* names[]={L"Значки",L"Список",L"Колонки",L"Галерея"};
    for(int i=0;i<4;i++) {
        auto view=command(names[i],{},[this,i]{setMode(ViewStyle(i));},L"Ctrl+"+std::to_wstring(i+1));
        view.checked=mode_==ViewStyle(i);views.children.push_back(std::move(view));
    }
    items.push_back(std::move(views));
    auto order=command(L"Сортировка","arrow.up.arrow.down",{});
    const wchar_t* sorts[]={L"Имя",L"Дата изменения",L"Размер",L"Тип"};
    for(int i=0;i<4;++i) {
        auto sort=command(sorts[i],{},[this,i]{sortBy(SortKey(i));});
        sort.checked=sortKey_==SortKey(i);order.children.push_back(std::move(sort));
    }
    items.push_back(std::move(order));
    auto show=command(L"Показать скрытые файлы","eye",[this]{hidden_=!hidden_;refresh();},L"Ctrl+Shift+.");
    show.checked=hidden_;items.push_back(std::move(show));
    items.push_back(command(L"Обновить","arrow.clockwise",[this]{refresh();},L"F5"));
    items.push_back(MenuItem::sep());
    items.push_back(command(L"Перейти к папке…","folder",[this]{beginAddress();},L"Ctrl+L"));
    if(validAddress(folder_)) {
        const bool in=std::any_of(favorites_.begin(),favorites_.end(),[&](auto& p){return samePath(p,folder_);});
        const bool permanent=std::any_of(systemPlaces_.begin(),systemPlaces_.end(),[&](auto& p){return samePath(p.path,folder_);});
        if(!permanent && !fe_.storage.empty()) items.push_back(command(in?L"Убрать из избранного":L"Добавить в избранное",
            in?"star.slash":"star",[this,folder=folder_]{toggleFavorite(folder);}));
        items.push_back(command(L"Открыть в Проводнике","folder",[this,folder=folder_]{sendToExplorer(false,folder);}));
    }
    present(std::move(items),x,y);
}
void FinderWindow::contextMenu(float x,float y,bool keyboard) {
    const auto l=browserLayout();
    if(!keyboard) if(auto i=tabAt(x,y);i>=0) {tabMenu(i,x,y);return;}
    if(!keyboard && x<offsetX()) {
        int p=placeAt(x,y);
        if(p<0) return;
        const auto place=places_[p];
        std::vector<MenuItem> m;
        m.push_back(command(L"Открыть в новой вкладке","plus",[this,place]{newTab(place.path);}));
        if(validAddress(place.path)) {
            if(std::any_of(favorites_.begin(),favorites_.end(),[&](auto& f){return samePath(f,place.path);}))
                m.push_back(command(L"Убрать из избранного","star.slash",[this,place]{toggleFavorite(place.path);}));
            m.push_back(command(L"Открыть в Проводнике","folder",[this,place]{sendToExplorer(false,place.path);}));
        }
        present(std::move(m),x,y);return;
    }
    int row=keyboard?currentRow():browserRow(x,y);
    if(!keyboard && l.art.w>0 && l.art.contains(x-offsetX(),y)) row=currentRow();
    if(keyboard) {x=offsetX()+l.main.cx();y=l.body.cy();}
    if(!currentFolder() || !itemAt(row)) {actionMenu(x,y);return;}
    if(!selected_.contains(view_->keys[row])) selectOnly(row);
    else {cursor_=view_->keys[row];selectionChanged();}
    const auto it=*itemAt(row);
    std::vector<MenuItem> items;
    items.push_back(command(L"Открыть","arrow.up.right.square",[this,gen=generation_]{if(gen==generation_) openSelection();},L"Enter"));
    if(it.folder) {
        items.push_back(command(L"Открыть в новой вкладке","plus",[this,it]{newTab(it.path);}));
        if(fe_.newWindow) items.push_back(command(L"Открыть в новом окне","macwindow",[this,it]{fe_.newWindow(it.path);}));
    }
    items.push_back(command(inspecting_?L"Закрыть просмотр":L"Быстрый просмотр","eye",[this]{showPreview(!inspecting_);},L"Space"));
    if(isFileSystemPath(it.path)) items.push_back(command(L"Показать в Проводнике","folder",[this,it]{sendToExplorer(true,it.path);},L"Ctrl+Enter"));
    if(!fe_.storage.empty() && validAddress(it.path) && !it.path.starts_with(L"\\\\")) {
        items.push_back(MenuItem::sep());
        if(it.folder) {
            bool in=std::any_of(favorites_.begin(),favorites_.end(),[&](auto& f){return samePath(f,it.path);});
            bool fixed=std::any_of(systemPlaces_.begin(),systemPlaces_.end(),[&](auto& p){return samePath(p.path,it.path);});
            if(!fixed) items.push_back(command(in?L"Убрать из избранного":L"Добавить в избранное",
                in?"star.slash":"star",[this,it]{toggleFavorite(it.path);}));
        }
        auto tags=command(L"Теги","tag",{});
        for(int i=0;i<int(std::size(filetags::palette));++i) {
            auto tag=filetags::palette[i];
            auto m=command(tag.label,{},[this,it,i]{applyTag(it,i);});
            m.dotColor={float(tag.color>>16)/255.f,float((tag.color>>8)&255)/255.f,float(tag.color&255)/255.f,1};
            m.checked=(it.tags&(1u<<i))!=0;tags.children.push_back(std::move(m));
        }
        if(it.tags) {
            tags.children.push_back(MenuItem::sep());
            tags.children.push_back(command(L"Убрать все теги","tag.slash",[this,it]{applyTag(it,-1);}));
        }
        items.push_back(std::move(tags));
    }
    fileMenu(items,true);
    present(std::move(items),x,y);
}
} // namespace tahoe::finder
