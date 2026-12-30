#include "ui/Island.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "platform/Launcher.h"
#include "platform/ShellOps.h"
#include <set>

namespace tahoe {
namespace {
bool validReference(const std::wstring& path) {
    if(path.size()<3 || path.size()>32767 || path.find_first_of(L"\"\r\n")!=path.npos || path.find(L'\0')!=path.npos) return false;
    return ((path[1]==L':' && path[2]==L'\\' && iswalpha(path[0])) ||
            (path.starts_with(L"\\\\") && !path.starts_with(L"\\\\.\\") && !toLower(path).starts_with(L"\\\\?\\globalroot")));
}
std::wstring baseLabel(const std::wstring& path,bool managed) {
    auto name=path.substr(path.find_last_of(L"\\/")+1);
    if(name.empty()) name=path;
    if(!managed || !name.starts_with(L"Tahoe-") || name.size()<34) return name;
    if(name.ends_with(L".txt")) return lang::tr(L"Текст с полки");
    return lang::tr(L"Фото с полки")+L" "+name.substr(15,2)+L":"+name.substr(17,2);
}
bool hasPath(const auto& items,const std::wstring& path) {
    return std::any_of(items.begin(),items.end(),[&](const auto& it){return _wcsicmp(it.path.c_str(),path.c_str())==0;});
}
} // namespace

bool Island::shelfAvailable() const {
    if(!shelfUndo_.empty()) return true;
    for(unsigned i=0;i<shelf::boards;++i) if(!board(i).empty()) return true;
    return false;
}

void Island::switchBoard(unsigned index) {
    if(index>=shelf::boards || index==currentBoard_ || draggingOut_) return;
    for(auto& it:shelf_) {it.icon.Reset();it.selected=false;it.hover.snap(0);}
    shelf_.swap(storedBoards_[currentBoard_]);
    currentBoard_=index;
    shelf_.swap(storedBoards_[index]);
    shelfGhosts_.clear();
    shelfAnchor_=-1;
    lastShelfPath_.clear();
    pressed_=hot_={};
    shelfScroll_=0;
    shelfScrollShown_.snap(0);
    for(auto& it:shelf_) {
        it.appear.snap(1);
        it.selected=false;
        it.hover.snap(0);
    }
    shelfLayout(true);
    shelfRefresh();
    saveShelf();
    apply();
}

bool Island::shelfAdd(const std::vector<std::wstring>& paths,const std::wstring& id,int destination,const shelfimage::Result* saved) {
    const auto which=destination<0?currentBoard_:unsigned(destination);
    if(which>=shelf::boards || (!id.empty() && (paths.size()!=1 || !shelfimage::ownsCopy(shelfImages_,paths.front(),id)))) return false;
    auto& items=board(which);
    int added=0;
    bool full=false;
    for(const auto& path:paths) {
        if(!validReference(path) || hasPath(items,path)) continue;
        if(!id.empty()) for(unsigned i=0;i<shelf::boards;++i) if(i!=which && hasPath(board(i),path)) return false;
        if(id.empty() && !shelfImages_.empty() && toLower(path).starts_with(toLower(shelfImages_+L"\\"))) continue;
        if(items.size()>=shelf::capacity){full=true;break;}
        ShelfItem it;
        it.path=path;it.imageId=id;
        it.note=!id.empty() && path.ends_with(L".txt");
        it.link=it.note && saved && saved->link;
        it.name=it.note && saved && !saved->label.empty()?saved->label:baseLabel(path,!id.empty());
        it.created=shelf::now();it.id=++shelfSeq_;
        const DWORD attr=remotePath(path)?FILE_ATTRIBUTE_NORMAL:GetFileAttributesW(path.c_str());
        it.dir=attr!=INVALID_FILE_ATTRIBUTES && (attr&FILE_ATTRIBUTE_DIRECTORY);
        it.missing=attr==INVALID_FILE_ATTRIBUTES;
        it.appear.setEpsilon(.002);
        it.appear.snap(which!=currentBoard_ || reducedMotion()?1.:0.);
        it.appear.setTarget(1,spring(env_.cfg->motion().island.tile));
        it.slot.setEpsilon(.002);it.slot.snap(double(shownDownloads()+items.size()));
        items.push_back(std::move(it));
        ++added;
    }
    if(full) showHud(Hud::Info,0,false,lang::tr(L"Полка заполнена"),IslandIcon::Inbox);
    if(testMode()) testActions_+="shelf+"+std::to_string(added)+" ";
    if(!added) return false;
    if(which==currentBoard_) {
        const auto& t=env_.cfg->theme().island;
        const int n=int(items.size())+shownDownloads();
        const float content=n*px(t.tile)+std::max(0,n-1)*px(t.tileGap);
        shelfScroll_=std::max(0.f,content-(pageShape(Page::Shelf).w-2*px(t.margin)));
    }
    if(view_!=View::Expanded || page_!=Page::Shelf || which!=currentBoard_) unseen_|=1<<int(Page::Shelf);
    saveShelf();
    apply();
    return true;
}

void Island::pinSelection(bool pinned) {
    for(auto& item:shelf_) if(item.selected) {
        item.pinned=pinned;
        if(!pinned) item.created=shelf::now();
    }
    saveShelf();invalidate();
}

void Island::moveToBoard(unsigned destination) {
    if(destination>=shelf::boards || destination==currentBoard_ || draggingOut_) return;
    auto& to=board(destination);
    auto selected=shelfSelection();
    if(selected.empty()) return;
    if(to.size()+selected.size()>shelf::capacity) {showHud(Hud::Info,0,false,lang::tr(L"Полка заполнена"),IslandIcon::Inbox);return;}
    for(int i:selected) if(hasPath(to,shelf_[i].path)) {
        showHud(Hud::Info,0,false,lang::tr(L"Этот файл уже на полке"),IslandIcon::Inbox);return;
    }
    to.reserve(to.size()+selected.size());
    for(int i:selected) {
        auto& it=shelf_[i];it.selected=false;it.icon.Reset();it.hover.snap(0);
        to.push_back(std::move(it));
    }
    for(auto i=selected.rbegin();i!=selected.rend();++i) shelf_.erase(shelf_.begin()+*i);
    switchBoard(destination);
    shelfScroll_=shelfMaxScroll();
    invalidate();
}

void Island::rememberShelf(const ShelfItem& item,unsigned index) {
    if(!item.imageId.empty() || item.missing) return;
    std::erase_if(shelfUndo_,[&](const auto& x){return x.board==index && !_wcsicmp(x.path.c_str(),item.path.c_str());});
    shelfUndo_.push_front({item.path,index});
    if(shelfUndo_.size()>shelf::undoLimit) shelfUndo_.pop_back();
}

void Island::restoreShelf() {
    if(shelfUndo_.empty() || draggingOut_) return;
    const auto saved=shelfUndo_.front();
    if(board(saved.board).size()>=shelf::capacity){showHud(Hud::Info,0,false,lang::tr(L"Полка заполнена"),IslandIcon::Inbox);return;}
    shelfUndo_.pop_front();
    switchBoard(saved.board);
    shelfAdd({saved.path});showShelfDrop();
}

void Island::expireShelf(int64_t time) {
    const auto life=shelf::life(env_.cfg->theme().island.shelfLifetime);
    if(!life || exports_.busy() || draggingOut_ || dropping_ || padOver_ || (expanded_ && page_==Page::Shelf && (inside_ || keyboard_))) return;
    size_t removed=0;
    for(unsigned i=0;i<shelf::boards;++i) {
        removed+=std::erase_if(board(i),[&](const ShelfItem& entry){
            if(!shelf::expired(entry.created,life,time,entry.pinned)) return false;
            forgetItem(entry);
            return true;
        });
    }
    if(removed) {
        pressed_=hot_={};shelfAnchor_=-1;shelfScroll_=0;shelfGhosts_.clear();
        saveShelf();apply();
    }
}

void Island::syncShelf() {
    const auto& t=env_.cfg->theme().island;
    if(!t.enabled || !t.shelf || !t.shelfShake) dismissShelfPad();
    if(shelfInitialized_ && shelfPersisted_!=t.shelfPersist) saveShelf();
    shelfPersisted_=t.shelfPersist;
    if(!shelfInitialized_ || lastLifetime_!=t.shelfLifetime) {
        lastLifetime_=t.shelfLifetime;
        if(edge_) {
            KillTimer(edge_,kShelfExpire);
            if(shelf::life(lastLifetime_)) SetTimer(edge_,kShelfExpire,60000,nullptr);
        }
        expireShelf(shelf::now());
    }
    shelfInitialized_=true;
}

void Island::shelfLocked() {
    dismissShelfPad();
    for(auto& generation:shelfGeneration_) ++generation;
    shelfUndo_.clear();shelfAnchor_=-1;
    for(auto& it:shelf_) it.selected=false;
    if(page_==Page::Shelf) {expanded_=keyboard_=false;apply();}
}

void Island::selectTile(int index,bool additive,bool range) {
    if(index<0 || index>=int(shelf_.size())) return;
    if(range && shelfAnchor_>=0 && shelfAnchor_<int(shelf_.size())) {
        const auto lo=std::min(index,shelfAnchor_),hi=std::max(index,shelfAnchor_);
        for(int i=0;i<int(shelf_.size());++i) shelf_[i].selected=(i>=lo && i<=hi) || (additive && shelf_[i].selected);
    } else {
        const bool was=shelf_[index].selected;
        if(!additive) for(auto& it:shelf_) it.selected=false;
        shelf_[index].selected=additive?!was:true;
        shelfAnchor_=index;
    }
    invalidate();
}

void Island::shelfPreview(int index) {
    if(index<0 || index>=int(shelf_.size()) || shelf_[index].missing) return;
    if(testMode() && !isolatedShelf_) {testActions_+="preview ";return;}
    const auto& item=shelf_[index];
    if(!item.imageId.empty() && !shelfimage::ownsCopy(shelfImages_,item.path,item.imageId)) return;
    if(onShelfPreview) onShelfPreview(item.path,item.name,item.note?shelfimage::readNote(shelfImages_,item.path,item.imageId):std::wstring{});
}

void Island::shelfLaunch(int index) {
    if(index<0 || index>=int(shelf_.size())) return;
    const auto& item=shelf_[index];
    if(item.missing) return;
    if(!item.imageId.empty() && !shelfimage::ownsCopy(shelfImages_,item.path,item.imageId)) return;
    if(!testMode() && item.link) {
        const auto url=shelfimage::readNote(shelfImages_,item.path,item.imageId);
        if(shelfimage::publicUrl(url)) {openShellPath(url);return;}
    }
    if(!item.imageId.empty() && onShelfPreview) shelfPreview(index);
    else if(!testMode()) openShellPath(item.path);
}

bool Island::shelfKey(UINT key) {
    const bool ctrl=(GetKeyState(VK_CONTROL)&0x8000)!=0;
    if(ctrl && key=='A'){for(auto& it:shelf_) it.selected=true;invalidate();return true;}
    if(ctrl && key=='Z'){restoreShelf();return true;}
    if(ctrl && key>='1' && key<='3') {switchBoard(key-'1');return true;}
    const auto selection=shelfSelection();
    if(selection.empty()) return false;
    if(key==VK_SPACE) {shelfPreview(selection.front());return true;}
    if(key==VK_RETURN) {shelfLaunch(selection.front());return true;}
    if(key==VK_DELETE) {shelfRemove(selection);return true;}
    if(ctrl && key=='C') {
        if(!testMode()) {
            const auto& first=shelf_[selection.front()];
            if(selection.size()==1 && first.note) {
                auto value=shelfimage::readNote(shelfImages_,first.path,first.imageId);
                if(!value.empty()) shellops::copyText(value,inputWindow());
            } else {
                std::vector<std::wstring> paths;
                for(int i:selection) if(!shelf_[i].missing) paths.push_back(shelf_[i].path);
                if(!paths.empty()) shellops::copyToClipboard(paths,false);
            }
        }
        return true;
    }
    return false;
}

void Island::loadShelf() {
    if(shelfLoaded_) return;
    shelfLoaded_=true;
    if(shelfRoot_.empty() || !env_.cfg->theme().island.shelfPersist) return;
    const auto path=shelfRoot_+L"\\island-shelf.json";
    WIN32_FILE_ATTRIBUTE_DATA size{};
    if(!GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&size) || size.nFileSizeHigh || size.nFileSizeLow>(8u<<20) ||
       (size.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))) return;
    const auto root=Json::parse(readFileUtf8(path));
    const bool modern=root["format"].num()==2 && root["boards"].isArray();
    const auto& boards=root["boards"].items();
    const double active=root["current"].num();
    currentBoard_=modern && active>=0 && active<shelf::boards?unsigned(active):0;
    std::set<std::wstring> owned;
    const auto now=shelf::now();
    for(unsigned i=0;i<(modern?std::min<size_t>(boards.size(),shelf::boards):1u);++i) {
        auto& dst=board(i);
        const auto& records=modern?boards[i].items():root["items"].items();
        for(const auto& obj:records) {
            if(dst.size()>=shelf::capacity) break;
            auto name=modern?obj["path"].str():obj.str();
            ShelfItem it;
            it.path=widen(name);
            if(!validReference(it.path) || hasPath(dst,it.path)) continue;
            it.imageId=widen(modern?obj["identity"].str():root["imageCopies"][name].str());
            if(it.imageId.empty() && !shelfImages_.empty() && toLower(it.path).starts_with(toLower(shelfImages_+L"\\"))) continue;
            if(!it.imageId.empty() && (!shelfimage::ownsCopy(shelfImages_,it.path,it.imageId) || !owned.insert(toLower(it.path)).second)) continue;
            const DWORD attr=remotePath(it.path)?FILE_ATTRIBUTE_NORMAL:GetFileAttributesW(it.path.c_str());
            if(attr==INVALID_FILE_ATTRIBUTES) continue;
            it.dir=(attr&FILE_ATTRIBUTE_DIRECTORY)!=0;
            it.id=++shelfSeq_;
            const auto created=obj["added"].num();
            it.created=created>0 && created<=double(now)?int64_t(created):now;
            it.note=!it.imageId.empty() && it.path.ends_with(L".txt");
            it.link=it.note && obj["link"].boolean();
            it.pinned=obj["pinned"].boolean();
            it.name=it.note?widen(obj["label"].str()).substr(0,120):L"";
            if(it.name.empty()) it.name=baseLabel(it.path,!it.imageId.empty());
            it.appear.snap(1);it.slot.setEpsilon(.002);it.slot.snap(double(dst.size()));
            dst.push_back(std::move(it));
        }
    }
}

void Island::saveShelf() {
    if(shelfRoot_.empty() || (!isolatedShelf_ && (testMode() || testMedia_))) return;
    const auto path=shelfRoot_+L"\\island-shelf.json";
    const bool persist=env_.cfg->theme().island.shelfPersist;
    Json root=Json::object();
    if(persist) {
        root.set("format",Json(2));
        root.set("current",Json(int(currentBoard_)));
        Json collections=Json::array(),legacy=Json::array(),copies=Json::object();
        for(unsigned i=0;i<shelf::boards;++i) {
            Json entries=Json::array();
            for(const auto& it:board(i)) {
                Json obj=Json::object();
                auto ref=narrow(it.path);
                obj.set("path",Json(ref));
                obj.set("added",Json(double(it.created)));
                if(it.pinned) obj.set("pinned",Json(true));
                if(!it.imageId.empty()) obj.set("identity",Json(narrow(it.imageId)));
                if(it.note) {obj.set("label",Json(narrow(it.name)));obj.set("link",Json(it.link));}
                entries.push(std::move(obj));
                if(i==0) {
                    legacy.push(Json(ref));
                    if(!it.imageId.empty()) copies.set(ref,Json(narrow(it.imageId)));
                }
            }
            collections.push(std::move(entries));
        }
        root.set("boards",std::move(collections));
        root.set("items",std::move(legacy));
        root.set("imageCopies",std::move(copies));
    }
    auto write=[root=std::move(root),path,persist] {
        if(!persist) {DeleteFileW(path.c_str());return;}
        const auto data=root.dump(0);
        if(data.size()>(8u<<20) || !writeFileUtf8(path,data)) TLOG("shelf: could not persist boards");
    };
    if(isolatedShelf_) write();
    else shelfWriter_.submit(std::move(write));
}
bool Island::acceptSearchFile(const std::wstring& path) {
    const auto& t=env_.cfg->theme().island;
    if(!t.enabled || !t.shelf || !edge_ || draggingOut_ || dropping_ || suppressed_ || !validReference(path)) return false;
    if(!hasPath(shelf_,path) && !shelfAdd({path})) return false;
    showShelfDrop();return true;
}
bool Island::startSearchTimer(int seconds) {
    const auto& t=env_.cfg->theme().island;
    if(!t.enabled || !t.timer || hasTimer() || seconds<1 || seconds>86400) return false;
    startTimer(seconds);
    if(!suppressed_) openExpanded(Page::Timer);
    return true;
}
size_t Island::removableItems() const {
    return std::count_if(shelf_.begin(),shelf_.end(),[](const auto& x){return !x.pinned;});
}
std::wstring Island::shelfTitle() const {return lang::tr(shelf::title(currentBoard_));}
uint64_t Island::shelfToken() const {
    uint64_t value=(1+currentBoard_)+shelfGeneration_[currentBoard_]*shelf::boards;
    for(auto& x:shelf_) value=value*1099511628211ull+x.id*2+x.pinned;
    return value;
}
bool Island::clearCurrentShelf(uint64_t token) {
    if(token!=shelfToken() || !removableItems() || busyForUpdate() || !env_.cfg->theme().island.shelf) return false;
    clearShelf();return true;
}
} // namespace tahoe
