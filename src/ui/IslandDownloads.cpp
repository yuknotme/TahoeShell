#include "ui/Island.h"
#include "core/Focus.h"
#include "core/Lang.h"
#include "platform/Launcher.h"

namespace tahoe {
void Island::resetDownloads(bool all) {
    const auto& t=env_.cfg->theme().island;
    const auto remove=[&](const DownloadItem& d){return all || !t.enabled || !t.downloads || (d.steam && !t.steamDownloads);};
    std::erase_if(downloads_,remove);
    std::erase_if(finished_,[&](const DownloadItem& d){return !t.downloadHistory || remove(d);});
    if (all || !t.enabled || !t.downloads) {
        if (!banners_.empty() && banners_.front().kind==BannerKind::Download) bannerVisible(false);
        std::erase_if(banners_,[](const Banner& b){return b.kind==BannerKind::Download;});
        downloadAppear_.clear();
        downloadGhosts_.clear();
        downloadsSeen_.clear();
    }
    if (all || !t.downloadHistory) {
        textCache_.clear();widthCache_.clear();nameCache_.clear();
    }
    if(finished_.empty()) unseen_&=~(1<<int(Page::Downloads));
    transferTilesDirty_=true;
    if (all) {transferFocus_=transferIndex_=0;transferWheel_=0; apply();}
    transferIndex_=std::clamp(transferIndex_,0,std::max(0,transferCount()-transferRows));
}

int Island::nextTransferId() {
    if(transferSeq_>=INT_MAX-1) transferSeq_=0;
    return ++transferSeq_;
}

void Island::transferBatch(std::vector<DownloadItem> batch) {
    if(batch.empty()) return;
    const auto previous=batchingNotices_;
    batchingNotices_=true;
    for(const auto& d:batch) downloadProgress(d);
    batchingNotices_=previous;
    apply();
}

void Island::downloadProgress(const DownloadItem& item) {
    const auto& t=env_.cfg->theme().island;
    if(!t.enabled || !t.downloads || (item.steam && !t.steamDownloads) || item.key.empty()) return;
    auto existing=std::find_if(downloads_.begin(),downloads_.end(),[&](const auto& d){return d.key==item.key && d.steam==item.steam;});
    transferTilesDirty_=true;
    DownloadItem d=item;
    d.rowId=existing==downloads_.end()?nextTransferId():existing->rowId;
    if (d.done || d.gone) {
        if (existing!=downloads_.end()) downloads_.erase(existing);
        if (d.done && !d.gone && (d.steam || !d.path.empty())) {
            d.perSecond=0;
            if (t.downloadHistory) {
                std::erase_if(finished_,[&](const auto& f) {return f.steam==d.steam &&
                    (d.steam?f.key==d.key:_wcsicmp(f.path.c_str(),d.path.c_str())==0);});
                finished_.push_front(d);
                if (finished_.size()>12) finished_.pop_back();
                if (page_!=Page::Downloads || !expanded_) unseen_|=1<<int(Page::Downloads);
            }
            if (!focus::active(t.focusUntil) && !d.steam && !(expanded_ && page_==Page::Downloads)) {
                Banner b;
                b.kind=BannerKind::Download;
                b.title=lang::tr(L"Загрузка завершена");
                b.text=d.name;
                b.path=d.path;
                b.bytes=d.bytes;
                b.hold=env_.cfg->motion().island.shotHold;
                pushBanner(std::move(b));
            }
        }
    } else if (existing!=downloads_.end()) {
        *existing=std::move(d);
    } else if(downloadShown(d)) {
        if (downloads_.size()>=64) downloads_.erase(downloads_.begin());
        downloads_.push_back(std::move(d));
        if (view_!=View::Expanded || page_!=Page::Downloads) transferIndex_=0;
    }
    transferIndex_=std::clamp(transferIndex_,0,std::max(0,transferCount()-transferRows));
    apply();
}

int Island::transferCount() const {
    return shownDownloads()+int(finished_.size());
}

const DownloadItem* Island::transferAt(int index) const {
    if (index<0) return nullptr;
    for(const auto& d:downloads_) if (downloadShown(d) && index--==0) return &d;
    return size_t(index)<finished_.size()?&finished_[index]:nullptr;
}

const DownloadItem* Island::transferById(int id) const {
    for (const auto& d:downloads_) if (d.rowId==id && downloadShown(d)) return &d;
    for (const auto& d:finished_) if (d.rowId==id) return &d;
    return nullptr;
}

TransferSummary Island::transferSummary() const {
    TransferSummary summary;
    const auto now=GetTickCount64();
    for(const auto& d:downloads_) if(downloadShown(d)) summary.add(d,now);
    return summary;
}

bool Island::spinVisible() const {
    const auto& t=env_.cfg->theme().island;
    if (downloads_.empty() || !t.enabled || !t.downloads || reducedMotion()) return false;
    if (view_==View::Compact) {
        const auto acts=activities();
        if (acts[0]!=Act::Download && !(t.split && (acts[1]==Act::Download || (t.showThird && (acts[2]==Act::Download || acts[3]==Act::Download))))) return false;
    } else if (view_==View::Expanded && page_==Page::Downloads) {
        for(int i=0;i<transferRows;++i) {
            const auto d=transferAt(i+transferIndex_);
            if (d && !d->done && !d->known()) return true;
        }
        return false;
    } else if (view_!=View::Expanded || page_!=Page::Shelf) return false;
    return std::any_of(downloads_.begin(),downloads_.end(),[this](const auto& d){return !d.known() && downloadShown(d);});
}

bool Island::scrollTransfers(int delta) {
    const int next=std::clamp(transferIndex_+delta,0,std::max(0,transferCount()-transferRows));
    if (next==transferIndex_) return false;
    transferIndex_=next;
    transferFocus_=0;
    pressed_=hot_={};
    syncTimers();
    invalidate();
    return true;
}

bool Island::transferKey(UINT key) {
    if(page_!=Page::Downloads || !transferCount()) return false;
    int index=transferIndex_;
    for(int i=transferIndex_;i<transferIndex_+transferRows;++i)
        if(auto d=transferAt(i);d && d->rowId==transferFocus_) {index=i;break;}
    if(key==VK_RETURN) {
        if(auto d=transferAt(index)) useTransfer(d->rowId,false);
        return true;
    }
    const int next=std::clamp(index+(key==VK_DOWN?1:-1),0,transferCount()-1);
    if(next<transferIndex_) scrollTransfers(next-transferIndex_);
    else if(next>=transferIndex_+transferRows) scrollTransfers(next-transferIndex_-transferRows+1);
    if(auto d=transferAt(next)) transferFocus_=d->rowId;
    hot_=pressed_={};
    invalidate();
    return true;
}

RectF Island::transferRow(RectF r,int offset) const {
    const float h=px(transferLine);
    return {r.x+px(10),pageTop()+offset*h,r.w-px(20),h};
}

Island::Hit Island::transferHit(RectF r,POINT p) const {
    const int offset=int(std::floor((p.y-pageTop())/px(transferLine)));
    if(offset<0 || offset>=transferRows) return {};
    const auto d=transferAt(transferIndex_+offset);
    if (!d) return {};
    const auto row=transferRow(r,offset);
    if (p.x<row.x || p.x>=row.right()) return {};
    const bool add=p.x>=row.right()-px(34) && d->done && !d->steam && env_.cfg->theme().island.shelf;
    return {add?Hit::SaveTransfer:Hit::Transfer,d->rowId};
}

void Island::useTransfer(int id,bool shelf) {
    auto d=transferById(id);
    if (!d) return;
    if (shelf && d->done && !d->steam && !d->path.empty() && env_.cfg->theme().island.shelf) {
        if (testMode()) testActions_+="addfile ";
        else shelfAdd({d->path});
        return;
    }
    if (testMode()) testActions_+=d->steam?"steam ":d->done?"reveal ":"downloads ";
    else if (d->steam) openShellPath(L"steam://open/downloads");
    else if (d->done) revealInExplorer(d->path);
    else openShellPath(L"shell:Downloads");
}

void Island::transferMenu(int id,POINT screen) {
    const auto d=transferById(id);
    if(!d || !onMenu) return;
    std::vector<MenuItem> items;
    const auto add=[&](const wchar_t* title,const char* icon,std::function<void()> fn) {
        MenuItem item;item.title=lang::tr(title);item.raw=true;item.icon=icon;item.action=std::move(fn);items.push_back(std::move(item));
    };
    add(d->steam?L"Загрузки Steam":d->done?L"Показать в Проводнике":L"Открыть папку загрузок","folder",[this,id]{useTransfer(id,false);});
    if (d->done) {
        if (!d->steam && env_.cfg->theme().island.shelf)
            add(L"Добавить на полку","tray.and.arrow.down",[this,id]{useTransfer(id,true);});
        add(L"Убрать из истории","minus.circle",[this,id] {
            std::erase_if(finished_,[&](const DownloadItem& entry){return entry.rowId==id;});
            transferIndex_=std::clamp(transferIndex_,0,std::max(0,transferCount()-transferRows));
            textCache_.clear();widthCache_.clear();
            apply();
        });
    }
    onMenu(std::move(items),screen);
}
} // namespace tahoe
