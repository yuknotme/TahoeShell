#pragma once
#include <set>
#include <fstream>
#include "SurfaceFixture.h"
#include "platform/MediaService.h"
#include <winrt/Windows.Foundation.h>
namespace tahoe {
using namespace std::chrono_literals;

struct SpotlightTestPeer {
    // Explicit --explorer integration test. Uses a throwaway local file and
    // the actual menu action, without an injected reveal handler.
    static void explorer(Device& dev,Config& cfg,const std::wstring& target) {
        Spotlight s;
        s.init({&dev,&cfg});
        s.content_={-3200,150,-320,1720};
        s.maxW_=920;
        s.width_.snap(710);
        s.height_.snap(440);
        s.scale_=1.25f;
        s.mode_=Spotlight::Mode::Search;
        SearchItem hit;
        hit.kind=SearchItem::Kind::File;
        hit.target=target;
        s.results_={hit};
        std::vector<MenuItem> items;
        s.onMenu=[&](auto rows,POINT,const MonitorInfo&){items=std::move(rows);};
        auto rect=s.panelRect(1);
        POINT pt{LONG(rect.x+220),LONG(rect.y+s.resultsTop()+.5f*s.scale_*cfg.theme().spotlight.rowHeight)};
        s.onMouse(WM_RBUTTONDOWN,pt);
        s.onMouse(WM_RBUTTONUP,pt);
        check(items.size()==4 && items[1].action && items[1].title==L"Показать в Проводнике","Explorer integration RMB");
        items[1].action();
        const auto start=Clock::now();
        while (ms(start)<1100) {pump();Sleep(10);}
    }
    static void run(Device& dev,Config& cfg,const std::wstring& path) {
        Spotlight s;
        s.init({&dev,&cfg});
        std::vector<MenuItem> menu;
        POINT point{};
        std::wstring picked;
        s.onMenu = [&](auto m, POINT a, const MonitorInfo&){menu=std::move(m);point=a;};
        s.locationHandler_ = [&](const auto& selected){picked=selected;};
        SearchItem item;
        item.kind=SearchItem::Kind::File;
        item.target=path;
        s.content_={-3200,150,-320,1720};
        s.maxW_=920;
        s.width_.snap(710);
        s.height_.snap(440);
        for(float dpi : {1.f,1.25f,1.5f,2.f,2.5f}) {
            s.scale_=dpi;
            for (int view=0;view<4;++view) {
                s.mode_=view==0 ? Spotlight::Mode::Search : view==3 ? Spotlight::Mode::Apps : Spotlight::Mode::Files;
                s.filesList_=view==2;
                s.scroll_.setMax(160);
                s.scroll_.jumpTo(36);
                SearchItem target=item;
                if(view==3) {
                    target.kind=SearchItem::Kind::App;
                    target.exe=path;
                    target.target=L"aumid:example";
                }
                s.results_={item,target,item};
                s.cells_.resize(3);
                auto& second=s.cells_[1];
                second.item=target;
                second.rect={110*dpi,90*dpi,220*dpi,64*dpi};
                auto r=s.panelRect(1);
                float y=view? s.browseTop(r)+second.rect.cy() : r.y+s.resultsTop()+1.5f*dpi*cfg.theme().spotlight.rowHeight;
                POINT p{LONG(r.x+second.rect.cx()),LONG(y-s.scroll_.value())};
                s.sel_=s.bsel_=0;
                auto& hit = view ? second.item : s.results_[1];
                menu.clear();
                picked.clear();
                s.onMouse(WM_RBUTTONDOWN,p);
                s.onMouse(WM_RBUTTONUP,p);
                check((view?s.bsel_:s.sel_)==1 && menu.size()==4 && menu[1].title==L"Показать в Проводнике" && menu[1].action &&
                      point.x==p.x+s.content_.left && point.y==p.y+s.content_.top,"right-click and screen coordinates");
                hit.target=hit.exe=L"C:\\changed-in-flight.exe";
                menu[1].action();
                check(picked==path,"result changes cannot redirect reveal");
                hit=target;
                picked.clear();
                s.onKeyMsg(WM_CHAR,10);
                check(picked==path,"Ctrl+Enter reveals same file");
                for(auto key : {VK_F10,VK_APPS}) {
                    menu.clear();
                    check(s.keyDown(key,key==VK_F10 ? TextEdit::kShift:0) && menu.size()==4 && point.x<0 && point.y>150,"keyboard menu");
                }
                menu.clear();
                s.onMouse(WM_RBUTTONDOWN,p);
                hit.target=hit.exe=L"C:\\changed.exe";
                s.onMouse(WM_RBUTTONUP,p);
                check(menu.empty(),"right press and release on different files");
                s.onMouse(WM_RBUTTONDOWN,p);
                s.onMouse(WM_RBUTTONUP,POINT{-4,-4});
                check(menu.empty(),"drag away cancels menu");
                if(view!=3) {
                    auto& theme=const_cast<Theme&>(cfg.theme());
                    const bool saved=theme.finderEnabled;
                    hit=target;hit.kind=SearchItem::Kind::Folder;hit.target=L"X:\\Тестовая папка";
                    for(bool optIn:{false,true}) {
                        theme.finderEnabled=optIn;menu.clear();picked.clear();
                        s.onMouse(WM_RBUTTONDOWN,p);s.onMouse(WM_RBUTTONUP,p);
                        check(menu.size()==5 && menu[1].action && menu[2].action &&
                              menu[1].title==(optIn?L"Открыть в Проводнике":L"Открыть в Finder") &&
                              menu[2].title==L"Показать в Проводнике","finder folder choice keeps Explorer reveal");
                        menu[2].action();check(picked==hit.target,"finder choice preserves target");
                    }
                    theme.finderEnabled=saved;
                }
            }
        }
        for(auto invalid : {L"ms-settings:display",L"shell:AppsFolder",L"relative.txt",L"https://example.invalid/a",
                            L"aumid:example",L"C:\\x\"\r\n",L"\\\\.\\CON"}) {
            item.target=invalid;
            check(s.locationOf(item).empty(),"nonfile is not a filesystem location");
        }
        item.kind=SearchItem::Kind::Folder;
        item.target=L"\\\\server\\team\\folder\\";
        check(s.locationOf(item)==L"\\\\server\\team\\folder","UNC folder normalized offline");
        item.kind=SearchItem::Kind::Action;
        check(s.locationOf(item).empty(),"action is never revealed");
        check(selectInFolder(path,[&](PCIDLIST_ABSOLUTE id,UINT count,auto children,DWORD flags) {
            wchar_t full[MAX_PATH*2]{};
            return !children && !count && !flags && SHGetPathFromIDListEx(id,full,(DWORD)std::size(full),0) &&
                   _wcsicmp(path.c_str(),full)==0 ? S_OK : E_FAIL;
        }) == S_OK,"real absolute PIDL selects file, no Explorer window needed");
        std::printf("SPOTLIGHT: 4 views x 5 DPI / scrolled / monitor on left / live PIDL OK\n");
    }
};
struct ClipboardTestPeer {
    static void run(HWND window) {
        ClipboardHistory history;
        history.start(window);
        std::atomic<int> runs=0;
        std::atomic<bool> entered=false;
        history.provider_=[&](const std::wstring& id,const auto& stop)->ClipboardHistory::Result {
            auto n=++runs;
            if(n==1) {
                entered=true;
                while(!stop) Sleep(1);
            }
            if(n==3) throw winrt::hresult_error(E_ACCESSDENIED);
            if(n==4) throw winrt::hresult_error(HRESULT_FROM_WIN32(ERROR_TIMEOUT));
            ClipItem entry;
            entry.id=L"fake";
            return {ClipboardHistory::Status::Ok,{entry},id};
        };
        history.refresh();
        auto before=GetTickCount64();
        while(!entered && GetTickCount64()-before<1200) Sleep(1);
        check(entered,"first fake entered");
        history.discard();
        history.copy(L"wanted");
        check(history.jobs_.waitIdle(1s),"previous refresh cancelled");
        auto r=history.take();
        check(r && r->copiedId==L"wanted" && !history.take(),"copy result belongs to current request only");
        for(auto expected : {ClipboardHistory::Status::Denied,ClipboardHistory::Status::Unavailable}) {
            history.refresh();
            check(history.jobs_.waitIdle(1s),"history test failure answered");
            r=history.take();
            check(r && r->status==expected && r->items.empty(),"distinguish access denial from transport failure");
        }
        history.refresh();
        check(history.jobs_.waitIdle(1s),"recovered");
        history.discard();
        check(!history.take(),"discard clears even completed unread items");
        history.stop();
        std::printf("CLIPBOARD: cancelled, copied, denied, timeout, recovered, purged. Fake provider only\n");
    }
};
struct IconLoaderTestPeer {
    static void run(HWND window,const std::wstring& png) {
        IconLoader icons;
        icons.start(window,{});
        std::set<uint64_t> ids;
        for(int i=0;i<1024;++i) {
            uint64_t id=icons.request(png,16);
            check(id!=0 && ids.insert(id).second,"individual icon subscription");
        }
        check(!icons.request(png,32),"subscription cap");
        check(icons.worker_->waitIdle(4s),"icon ready");
        {
            auto q=icons.queue_;
            std::lock_guard lock(q->mutex);
            check(q->done.size()==1 && q->bytes<=1024 && q->bytes>0,"one WIC decode for 1024 requests");
        }
        icons.deliver([&](uint64_t id,IconImage img) {
            check(ids.erase(id)==1 && img.valid() && std::max(img.width,img.height)==16,"icon size, BGRA, no lost id");
        });
        check(ids.empty(),"all IDs delivered");
        for(int i=0;i<90;++i) icons.request(png,16+i);
        auto start=GetTickCount64();
        size_t delivered=0;
        while(delivered<90 && GetTickCount64()-start<8000) {
            icons.deliver([&](auto,IconImage image){if(image.valid())++delivered;});
            Sleep(2);
        }
        check(delivered==90,"multiple delivery batches");
        auto cancel=icons.request(png,50), keep=icons.request(png,50);
        check(cancel && keep && icons.worker_->waitIdle(2s),"cancellable completed work");
        icons.cancel(cancel);icons.cancel(cancel);icons.cancel(0);
        delivered=0;
        icons.deliver([&](auto id,IconImage image){
            check(id==keep && image.valid(),"cancel retains other subscriber");++delivered;
        });
        check(delivered==1,"one remaining icon subscriber");
        for(int i=0;i<180;++i) {
            auto id=icons.request(png,16+i);
            check(id!=0,"pending icon before cancellation");
            ids.insert(id);
        }
        {
            auto t=GetTickCount64();bool full=false;
            while(!full && GetTickCount64()-t<4000) {
                Sleep(2);
                std::lock_guard hold(icons.queue_->mutex);
                full=icons.queue_->done.size()==64 && !icons.queue_->jobs.empty();
            }
            check(full,"worker wait on full result queue");
        }
        for(auto id:ids) icons.cancel(id);
        check(icons.worker_->waitIdle(4s),"cancel while worker backpressured");
        {
            std::lock_guard hold(icons.queue_->mutex);
            auto& queue=*icons.queue_;
            check(queue.jobs.empty() && queue.done.empty() && !queue.active && !queue.bytes && !queue.outstanding,
                "cancel releases pending images and subscription budget");
        }
        ids.clear();
        for(int i=0;i<2000;++i) {
            auto id=icons.request(png,16+i%96);icons.cancel(id);
            check(id!=0,"rapidly replaced preview");
        }
        check(icons.worker_->waitIdle(4s),"fast scrolling idle");
        icons.deliver([&](auto,IconImage){check(false,"canceled results not delivered");});
        icons.stop();
        check(!icons.request(png,64),"no work after close");
        icons.start(window,{});
        check(icons.request(png,32) && icons.worker_->waitIdle(2s),"restart STA");
        icons.stop();
        std::printf("ICONS: 1024 requests, one decode, exactly-once delivery, overflow, restart OK\n");
    }
};
struct QuickLookTestPeer {
    static void run(Device& dev,Config& cfg,HWND window,const std::wstring& png) {
        QuickLookWindow q;
        q.init({&dev,&cfg});
        q.setAppWindow(window);
        q.width_=512;
        q.items_.assign(22,png);
        q.open_=true;
        q.shelfPhoto_=true;
        check(q.work_.submit([] {Sleep(80);}),"hold busy reader");
        for(int i=0;i<10000;i++) {
            q.index_=i%q.items_.size();
            q.load();
        }
        check(q.work_.waitIdle(4s),"preview storm completed");
        q.deliver();
        check(q.testImage() && q.cache_.size()==1 && q.cache_.front().index==9999%22,"only last preview applied");
        for(int i=0;i<22;++i) {
            q.index_=i;
            q.load();
            check(q.work_.waitIdle(3s),"next preview reader finished");
            q.deliver();
            check(q.testImage() && q.retained_<=(12u<<20) && q.cache_.size()<=6 && q.cache_.front().index==i,"bounded LRU");
        }
        auto bytes=q.retained_;
        q.load();
        check(q.testImage() && q.retained_==bytes && !q.requests_->ready,"cache hit reuses bitmap");
        q.open_=false;
        q.releaseIfClosed();
        check(q.items_.empty() && !q.testImage() && q.cache_.empty() && !q.retained_,"preview resources released");
        q.items_={png};q.index_=0;q.open_=true;q.photoName_=L"Пример";q.note_=std::wstring(45000,L'П');q.height_=320;
    q.load();
    check(!q.testImage() && !q.requests_->ready && q.title_==L"Пример","Quick Look text opens without a decoder");
    q.noteMax_=5400;
    check(q.bodyKey(WM_KEYDOWN,VK_END) && q.noteScroll_==5400 && q.bodyKey(WM_KEYDOWN,VK_PRIOR) && q.noteScroll_<5400,"note keyboard scroll");
    check(q.bodyKey(WM_KEYDOWN,VK_HOME) && q.noteScroll_==0,"note keyboard home");
    q.open_=false;q.releaseIfClosed();
    check(q.note_.empty() && !q.noteLayout_ && !q.noteMax_,"note cleared after preview");
    q.stopJobs();
        std::printf("QUICK LOOK: 10000 rapid selections + 22 real PNGs, cache hit, purge OK\n");
    }
};
struct MediaTestPeer {
    static void run(HWND window) {
        MediaService svc;
        svc.notify_=window;
        auto readPng=[](const std::wstring& file) {
            std::ifstream in(file,std::ios::binary);
            return std::vector<uint8_t>(std::istreambuf_iterator<char>{in},{});
        };
        auto a=readPng(testData+L"\\dock-100.png");
        auto b=readPng(testData+L"\\menubar-100.png");
        check(!a.empty() && !b.empty() && a!=b,"two art files");
        size_t sameSize=std::max(a.size(),b.size());
        a.resize(sameSize); b.resize(sameSize);
        auto update = [&](std::vector<uint8_t>& art,bool missing=false){
            MediaState m; m.has=true; m.title=L"Example"; m.artist=L"artist"; m.appId=L"test";
            svc.acceptArt(m,art,missing);
        };
        update(a);
        auto first=svc.stateWithArt(0);
        check(first.artSide==224 && first.artPixels.size()==224*224*4,"one thumbnail");
        auto serial=first.artworkSerial;
        update(a);
        check(svc.state().artworkSerial==serial && svc.stateWithArt(serial).artPixels.empty(),"same track and cover reused");
        for(int k=0;k<10000;++k) {
            auto m=svc.state();
            check(m.title==L"Example" && m.artPixels.capacity()==0,"metadata reads carry no art");
        }
        update(b);
        auto other=svc.stateWithArt(serial);
        check(other.artworkSerial!=serial && first.artPixels!=other.artPixels,"different cover with same title and file size");
        std::vector<uint8_t> unavailable;
        update(unavailable,true);
        check(svc.state().artworkSerial==other.artworkSerial && svc.stateWithArt(0).artPixels==other.artPixels,"temporary error keeps art");
        update(unavailable);
        check(!svc.stateWithArt(0).artSide && svc.stateWithArt(0).artPixels.empty(),"removed art released");
        for(int i=0;i<5000;++i) svc.post(i!=2500);
        MSG msg{};
        check(PeekMessageW(&msg,window,WM_APP_MEDIA,WM_APP_MEDIA,PM_REMOVE) && !svc.consumeTimelineOnly(),"metadata wins over time ticks");
        check(!PeekMessageW(&msg,window,WM_APP_MEDIA,WM_APP_MEDIA,PM_REMOVE),"one wake");
        svc.post(true);
        check(PeekMessageW(&msg,window,WM_APP_MEDIA,WM_APP_MEDIA,PM_REMOVE) && svc.consumeTimelineOnly(),"standalone timeline");
        svc.stop();
        std::printf("MEDIA: 10000 metadata reads w/o art, equal-size art replacement, 5000 changes -> 1 wake OK\n");
    }
};

static void runShellFlows(Device& dev,Config& cfg) {
    const auto png=testData+L"\\dock-100.png";
    const auto path=testData+L"\\Каталог, пример 1.png";
    check(CopyFileW(png.c_str(),path.c_str(),TRUE)!=FALSE,"QA sample copy");
    HWND local=CreateWindowExW(0,L"STATIC",L"QA mailbox",0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);
    check(local!=nullptr,"QA message window");
    SpotlightTestPeer::run(dev,cfg,path);
    ClipboardTestPeer::run(local);
    MediaTestPeer::run(local);
    IconLoaderTestPeer::run(local,png);
    QuickLookTestPeer::run(dev,cfg,local,png);
    SurfaceTestPeer::panel(dev,cfg);
    SurfaceTestPeer::icons(dev,cfg,local,png);
    SurfaceTestPeer::dock(dev);
    DestroyWindow(local);
}
}
