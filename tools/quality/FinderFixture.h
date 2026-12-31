#pragma once
#include "finder/FinderWindow.h"
#include "finder/FinderState.h"
#include "finder/FinderLink.h"
#include "finder/FinderAppImpl.h"
#include <filesystem>
#include "ui/FramePlacement.h"
#include "ui/MenuProvider.h"
#include "finder/BrowserCommands.h"
#include "FileWorkFixture.h"

namespace tahoe::finder {
struct FinderTestPeer {
    using W=FinderWindow;
    static void wait(W& w,const char* why="finder settled") {
        auto start=Clock::now();
        do {
            pump();w.fe_.thumbs->deliver();
            if(w.settled()) return;
            Sleep(3);
        }while(ms(start)<7000);
        std::printf("FINDER TIMEOUT %s\n",w.testDescribe().c_str());std::fflush(stdout);
        check(false,why);
    }
    static void shot(W& w,const std::wstring& label) {
        wait(w);
        auto& dev=*w.env_.dev;
        w.testRenderNow();
        for(int i=0;i<110;++i) {w.tick(1./80);if(i%12==11 && w.needsRender()) w.testRenderNow();}
        check(std::abs(w.testAnim("tool:view#pos")-int(w.mode_))<.01,"finder highlighted mode follows spring");
        for(int pass=0;pass<4;++pass) {
            w.invalidate();w.render();dev.flushCommit();pump();wait(w);Sleep(5);
        }
        bool saved=false;
        const auto path=testData+L"\\"+label+L".png";
        w.requestSnapshot(path,[&]{saved=true;});
        for(int i=0;i<128 && !saved;++i){w.tick(1./120);w.render();dev.flushCommit();if(!saved) Sleep(4);}
        check(saved && fileExists(path) && !dev.lost,"finder native window render");
        RECT r{};
        check(GetWindowRect(w.hwnd_,&r) && r.right<GetSystemMetrics(SM_XVIRTUALSCREEN)-300 && !IsWindowVisible(w.hwnd_),
              "finder hidden offscreen until test completes");
    }
    static void channels(HWND target) {
        Inbox<int> inbox;
        auto late=inbox.begin(target,WM_FINDER_VIEW);
        for(int i=0;i<8000;++i) {
            auto t=inbox.begin(target,WM_FINDER_VIEW);
            check(t.current() && t.send(i) && !late.send(i),"finder latest result only");
        }
        MSG msg{};
        check(PeekMessageW(&msg,target,WM_FINDER_VIEW,WM_FINDER_VIEW,PM_REMOVE) && msg.lParam==0 && msg.wParam==0 &&
              !PeekMessageW(&msg,target,WM_FINDER_VIEW,WM_FINDER_VIEW,PM_REMOVE) &&
              inbox.take()==7999 && !inbox.take(),"finder one wakeup per 8000 replies");
        auto closed=[] {
            Inbox<int> gone;
            return gone.begin(HWND_MESSAGE,WM_APP+1);
        }();
        check(!closed.current() && !closed.send(1),"finder dropped result after close");
        SerialJobs work;
        std::atomic<bool> go=false,started=false;
        std::atomic<int> done=0,n=0;
        check(work.submit([&]{started=true;while(!go) Sleep(1);}),"finder slow reader");
        transferfixture::until([&]{return started.load();},"finder reader started");
        for(int i=0;i<8000;++i) check(work.submit([&,i]{++done;n=i;}),"finder requeue");
        go=true;
        check(work.waitIdle(std::chrono::seconds(3)) && done==1 && n==7999,"finder bounded reader coalesced");
    }
    static void cache(ThumbService& thumbs) {
        std::vector<uint8_t> bgra(512*512*4,128);
        for(int i=0;i<96;++i) {
            auto key=L"memory:"+std::to_wstring(i);
            thumbs.add(key,512,512,bgra);
            check(thumbs.bitmap(key) && thumbs.bytes()<=ThumbService::budget,"finder cache byte ceiling");
        }
        check(thumbs.bitmaps()==32 && !thumbs.bitmap(L"memory:2"),"finder older textures evicted");
        thumbs.releaseAll();
        check(!thumbs.bytes() && !thumbs.bitmaps() && !thumbs.pending(),"finder clear all textures");
    }
    static size_t named(W& w,const std::wstring& name) {
        for(size_t i=0;i<w.testRows();++i) if(w.testRowName(i)==name) return i;
        check(false,"finder named row");return 0;
    }
    static void geometry() {
        int grids=0;
        for(float s:{.8f,1.f,1.25f,1.4f,1.5f,1.75f,2.f,2.25f,2.5f,3.f})
        for(int w:{342,376,540,659,661,720,871,1163,1753,2450})
        for(int h:{300,456,601,810,1200})
        for(int count:{0,1,2,19,77,1503,99999})
        for(int flags=0;flags<4;++flags) for(int mode=0;mode<4;++mode) {
            ++grids;
            auto a=BrowserLayout::make(ViewStyle(mode),s*w,s*h,s,53*s,29*s,count,count/2,flags&1,flags&2,false);
            check(a.body.h>0 && a.body.y>=a.bar.bottom() && a.bar.bottom()>a.tabs.bottom() && a.limit>=0,
                "finder workspace vertically ordered");
            if(mode==2) check(a.before.right()<=a.main.x && a.main.right()<=a.after.x && a.after.right()<=s*w+.01f,
                "finder no column overlap");
            if(mode==3) check(a.art.right()<=s*w && a.art.bottom()<=a.strip.y+.01f && a.strip.right()<=s*w+.01f &&
                a.details.bottom()<=a.strip.y+.01f,"finder film avoids preview and inspector");
            if(mode==1 || !count) continue;
            for(int i:{0,count/2,count-1}) {
                auto scroll=a.reveal(i,0);
                RectF r=a.cell(i,scroll);
                if(mode==3 && !r.w) {check(i!=count/2,"finder centered film visible");continue;}
                check(a.hit(r.cx(),r.cy(),scroll)==i && r.right()<=s*w+.05f && r.x>=-.01f && r.w>0 && r.h>0,
                    "finder hit matches paint across sizes");
                check(scroll>=0 && scroll<=a.limit && (r.bottom()<=a.body.bottom()+.4f || r.h>a.main.h),
                    "finder reveal respects viewport");
            }
            check(a.hit(a.main.cx(),a.bar.cy())==-1,"finder no row under path bar");
        }
        std::printf("FINDER GRIDS %d sizes and modes\n",grids);
    }
    static void pictures(Device& dev,Config& cfg,const std::wstring& root) {
        auto d=dev.d2d.Get();
        auto props=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED));
        const int minutes[]={0,252,311,373,401,733,987,1040,1083,1210,1393};
        const wchar_t* names[]={L"Полночь",L"Перед рассветом",L"Берег",L"На озере",L"Отражение",L"Полдень",L"Облака",
                                 L"Тёплый свет",L"Закат",L"После заката",L"Северная ночь"};
        for(int i=0;i<int(std::size(minutes));++i) {
            auto path=root+L"\\"+std::to_wstring(i+1)+L" · "+names[i]+L".png";
            UINT width=i%4==2?420:840,height=i%4==2?632:530;
            ComPtr<ID2D1Bitmap1> target;
            check(SUCCEEDED(d->CreateBitmap({width,height},nullptr,0,props,&target)),"finder create artwork");
            d->SetTarget(target.Get());d->SetTransform(D2D1::Matrix3x2F::Identity());d->BeginDraw();
            DesktopTestPeer::sky(dev,cfg,width,height,minutes[i]);
            auto hr=d->EndDraw();d->SetTarget(nullptr);
            ComPtr<IDXGISurface> s;ComPtr<ID3D11Texture2D> tex;
            check(SUCCEEDED(hr) && SUCCEEDED(target->GetSurface(&s)) && SUCCEEDED(s.As(&tex)) &&
                  saveTexturePng(dev,tex.Get(),path),"finder synthetic landscape");
        }
    }
    static void settleViews(W& w) {
        wait(w);
        transferfixture::until([&] {
            pump();w.fe_.thumbs->deliver();
            return (w.before_.folder.empty() || w.before_.view) && (w.after_.folder.empty() || w.after_.view);
        },"finder adjacent columns arrived");
    }
    static void press(W& w,int key,bool ctrl=false,bool shift=false) {
        w.testKeyMods(WM_KEYDOWN,key,ctrl,shift);wait(w);
    }
    static void click(W& w,RectF local) {
        w.testClick((w.offsetX()+local.cx())/w.scale_,local.cy()/w.scale_);
    }
    static void tool(W& w,int i) {
        RectF r{};
        check(w.testToolRect("view",i,r) && r.w>0,"finder toolbar exists");
        w.testClick(r.cx(),r.cy());
        double from=w.testAnim("tool:view#pos"),last=from;
        bool changing=false;
        w.invalidate();w.testRenderNow();
        for(int k=0;k<60;k++) {
            w.tick(1./80);
            if(k%5==4 && w.needsRender()) w.testRenderNow();
            double now=w.testAnim("tool:view#pos");
            if(std::abs(now-i)>.03 && std::abs(now-from)>.03) changing=true;
            check(now>=-.13 && now<=3.13 && std::abs(last-now)<1.15,"finder selector transition bound");last=now;
        }
        check((changing || from==i || from<0) && std::abs(last-i)<.01,"finder animated selection completes");
        wait(w);
        check(w.mode_==ViewStyle(i),"finder real toolbar changes view");
    }
    static MenuItem findMenu(const std::vector<MenuItem>& items,const wchar_t* label) {
        for(auto& item:items) if(item.title==label && item.enabled) return item;
        std::wprintf(L"Menu item %ls\n",label);
        check(false,"finder missing menu action");return {};
    }
    static void panelSettle(W& w) {
        for(int i=0;i<110;++i) {w.tick(1./80);if(i%14==0 && w.needsRender()) w.testRenderNow();}
        check(w.testSheetsSettled(),"finder panel animation finished");
    }
    static void taskSettle(W& w,bool error=false) {
        transferfixture::until([&]{pump();w.fe_.thumbs->deliver();return !w.work_.active();},"file worker reply");
        wait(w);panelSettle(w);
        if(!error && w.panel() && w.panel()->type==W::FilePanel::Type::Error) {
            std::printf("FILE PANEL ERROR %s\n",narrow(w.lastWorkMessage_).c_str());std::fflush(stdout);
            check(false,"no work error panel");
        }
    }
    static void panelButton(W& w,size_t n) {
        panelSettle(w);
        check(w.panel() && w.sheets_.back()->buttons.size()>n,"panel button available");
        auto& s=*w.sheets_.back();
        auto r=s.buttons[n];
        check(r.x>0 && r.y>0 && r.right()<=s.rect.w && r.bottom()<=s.rect.h,"panel control within frame");
        w.testClick((s.rect.x+r.cx())/w.scale_,(s.rect.y+r.cy())/w.scale_);
    }
    static void nameEntry(W& w,std::wstring text) {
        check(w.textFieldFocused(),"finder name field in focus");
        for(auto ch:text) w.testKeyMods(WM_CHAR,ch,false,false);
    }

    static void transfers(W& w,const std::wstring& area) {
        const int first=countChecks;
        auto target=area+L"\\Вдохновение";
        auto src=area+L"\\Смета (2).txt";
        check(w.drops_.target && w.drops_.live && *w.drops_.live,"real RegisterDragDrop");
        auto r=w.testRowRect(named(w,L"Смета (2).txt"));
        w.testMouse(WM_LBUTTONDOWN,r.x+40,r.cy());
        w.testMouse(WM_MOUSEMOVE,r.x+42,r.cy());
        if(w.testOutgoing_ || w.drag_!=W::Drag::Content) {
            std::printf("DRAG STATE drag %d out %d hit %d selected %zu rows %zu style %d frame %d sheets %zu version %llu/%llu\n",
                int(w.drag_),int(bool(w.testOutgoing_)),w.browserRow((r.x+40)*w.scale_,r.cy()*w.scale_),w.selected_.size(),
                w.testRows(),int(w.mode_),int(w.currentFolder()),w.sheets_.size(),
                (unsigned long long)w.pull_.version,(unsigned long long)w.generation_);
        }
        check(!w.testOutgoing_ && w.drag_==W::Drag::Content,"native drag threshold");
        w.testMouse(WM_MOUSEMOVE,r.x+56,r.cy());w.testMouse(WM_LBUTTONUP,r.x+56,r.cy());
        auto data=w.testOutgoing_;
        check(data && !w.nativeDrag_ && files::offered(data.Get()),"outgoing shell data object");
        std::vector<files::Source> paths;bool cut=true;
        check(files::transferData(data.Get(),paths,cut) && !cut && paths.size()==1 && paths[0].path==src,"real CF_HDROP");
        auto screen=[&](float x,float y){
            POINT point{LONG(x),LONG(y)};ClientToScreen(w.hwnd_,&point);return POINTL{point.x,point.y};
        };
        auto row=w.testRowRect(named(w,L"Вдохновение"));
        auto point=screen((row.x+50)*w.scale_,row.cy()*w.scale_);
        auto& receiver=*w.drops_.target.Get();
        DWORD effect=DROPEFFECT_MOVE;
        check(SUCCEEDED(receiver.DragEnter(data.Get(),0,point,&effect)) && effect==0,"move-only denied");
        receiver.DragLeave();effect=DROPEFFECT_COPY|DROPEFFECT_MOVE;
        check(SUCCEEDED(receiver.DragEnter(data.Get(),MK_SHIFT,point,&effect)) && effect==0,"no automatic SHIFT move");
        effect=DROPEFFECT_COPY|DROPEFFECT_MOVE;
        check(SUCCEEDED(receiver.DragOver(MK_LBUTTON,point,&effect)) && effect==DROPEFFECT_COPY &&
              samePath(w.dropHint_,target),"folder receiving item");
        shot(w,L"finder-drop");
        check(w.dropAt({point.x,point.y})==target,"drop target survived repaint");
        effect=DROPEFFECT_COPY;
        check(SUCCEEDED(receiver.Drop(data.Get(),0,point,&effect)) && effect==DROPEFFECT_COPY && w.dropHint_.empty(),
              "copy accepted and hover ends");
        taskSettle(w);
        check(readFileUtf8(target+L"\\Смета (2).txt")=="Second" && readFileUtf8(src)=="Second","dropped copy retains original");
        effect=DROPEFFECT_COPY;
        auto blank=screen(w.width_-w.pt(30),w.height_-w.pt(30));
        receiver.DragEnter(data.Get(),0,blank,&effect);
        check(SUCCEEDED(receiver.Drop(data.Get(),0,blank,&effect)) && effect==DROPEFFECT_NONE && !w.work_.active(),
              "same folder drop ignored without Ctrl");
        w.newTab(target);wait(w);
        w.newTab(area+L"\\Вдохновение (3)");wait(w);
        w.testRenderNow();
        auto tabRect=[&](int i){
            for(auto& button:w.buttons_) if(button.type==W::Tool::Tab && button.index==i) return button.box;
            check(false,"tab button available");return RectF{};
        };
        auto from=tabRect(1),to=tabRect(2);
        auto dispatch=[&](UINT msg,RectF b){
            w.testMouse(msg,(w.offsetX()+b.cx())/w.scale_,b.cy()/w.scale_);
        };
        dispatch(WM_LBUTTONDOWN,from);dispatch(WM_MOUSEMOVE,to);
        check(w.pull_.moved && w.pull_.target==2,"tab target under drag");
        dispatch(WM_LBUTTONUP,to);wait(w);
        check(w.activeTab_==2 && samePath(w.folder_,target),"tab reordered");
        w.testRenderNow();
        from=tabRect(2);to=tabRect(0);
        dispatch(WM_LBUTTONDOWN,from);dispatch(WM_MOUSEMOVE,to);
        SendMessageW(w.hwnd_,WM_CAPTURECHANGED,0,0);
        check(w.drag_==W::Drag::None && w.pull_.tab==-1 && w.activeTab_==2,"interrupted drag clears state");

        w.setMode(ViewStyle::Icons);w.setQuery(L"Смета");wait(w);
        w.selectOnly(int(named(w,L"Смета (2).txt")));
        auto settings=w.fe_;
        W other(settings,L"");
        other.animateShowClose=other.activateOnShow=false;
        check(other.create(w.env_,w.monitor_),"second offscreen drop receiver");
        other.ignoreRealMouse(true);other.forceActive(true);other.navigate(area);wait(other);
        w.fe_.destination=[](POINT,const std::wstring&)->W*{return nullptr;};
        check(!w.splitTab(2,{},true) && w.tabs_.size()==3,"failed detach preserves original tab");
        w.fe_.destination=[&](POINT,const std::wstring& path)->W*{return path.empty()?nullptr:&other;};
        check(w.splitTab(2,{},true) && w.tabs_.size()==2,"detach to separate window");
        wait(w);wait(other);
        check(other.mode_==ViewStyle::Icons && other.query_==L"Смета" && other.folder_==target &&
              other.testSelected()==std::vector<std::wstring>{L"Смета (2).txt"},"full tab state survives handoff");
        other.newTab(area);wait(other);
        other.fe_.destination=[&](POINT,const std::wstring&)->W*{return &w;};
        w.testRenderNow();
        check(other.splitTab(0,{},false),"merge into existing window");
        wait(w);wait(other);
        check(w.tabs_.size()==3 && w.mode_==ViewStyle::Icons && w.query_==L"Смета" &&
              w.testSelected()==std::vector<std::wstring>{L"Смета (2).txt"},"merge restores filter");
        w.setQuery(L"");wait(w);
        w.tabMenu(int(w.activeTab_),100,50);findMenu(w.testMenu_,L"Дублировать вкладку").action();wait(w);
        check(w.tabs_.size()==4 && w.folder_==target,"tab context duplicate");
        w.tabMenu(int(w.activeTab_),100,50);findMenu(w.testMenu_,L"Закрыть остальные вкладки").action();wait(w);
        check(w.tabs_.size()==1 && w.folder_==target,"keep only current tab");
        w.fe_.destination={};
        auto drop=other.drops_.target;
        auto lease=other.drops_.live;
        other.destroy();
        check(!*lease && !other.drops_.target,"drop revoked with window");
        effect=DROPEFFECT_COPY;
        check(SUCCEEDED(drop->DragEnter(data.Get(),0,point,&effect)) && effect==0,"late drag sees revoked receiver");
        w.testOutgoing_.Reset();
        std::printf("FILE DROPS OK %d checks, outgoing, incoming, cancelled move, row targeting, detach and merge\n",
                    countChecks-first);std::fflush(stdout);
    }
    static void actions(W& w,const std::wstring& base) {
        namespace fs=std::filesystem;
        using P=W::FilePanel::Type;
        const auto first=countChecks;
        const auto area=base+L"\\Правки", bin=base+L"\\Корзина стенда";
        check(fs::create_directory(area) && fs::create_directory(bin),"work directory at sandbox root");
        const auto a=area+L"\\Идея.txt",b=area+L"\\Смета.txt";
        check(transferfixture::write(a,"First") && transferfixture::write(b,"Second"),"ui file fixtures");
        unsigned recycled=0;
        w.fe_.testBin=[&](const auto& paths){
            for(auto& file:paths) {
                if(!files::containsPath(area,file)) return false;
                transferfixture::rename(file,bin+L"\\"+std::to_wstring(++recycled));
            }
            return true;
        };
        w.navigate(area);wait(w);
        w.setMode(ViewStyle::List);w.setQuery(L"");wait(w);w.testRenderNow();
        auto choose=[&](const wchar_t* name){w.selectOnly(int(named(w,name)));};
        auto selected=[&](std::wstring name){return w.testSelected()==std::vector<std::wstring>{name};};
        auto type=[&](P mode){return w.panel() && w.panel()->type==mode;};
        auto enter=[&]{press(w,VK_RETURN);taskSettle(w);};
        auto esc=[&]{press(w,VK_ESCAPE);panelSettle(w);};
        const auto crossDrive=std::vector<files::Source>{{L"C:\\Docs\\plans.txt"},{L"d:\\Photos\\Sky.png"}};
        check(files::crossesDrives(crossDrive,L"C:\\Target") &&
              files::crossesDrives({crossDrive[0]},L"d:\\") &&
              !files::crossesDrives({crossDrive[1]},L"D:\\Film"),"cross-drive paste and mixed selection offer copy only");
        auto across=w.job(files::Kind::Copy);across.inputs=crossDrive;
        w.prompt(std::move(across));
        check(type(P::Ask) && w.panel()->request.kind==files::Kind::Copy && w.clearCut_==0,
              "cross-drive: prompt requests copy and keeps original clipboard");
        esc();check(!w.work_.active(),"cross-drive cancel starts no IO");
        press(w,'N',true,true);
        check(type(P::Name) && w.busy(),"new folder via ctrl shift N");
        nameEntry(w,L"NUL");press(w,VK_RETURN);
        check(type(P::Name) && !w.panel()->validation.empty() && !w.work_.active(),"bad name remains editable");
        press(w,'A',true);nameEntry(w,L"Вдохновение");
        check(w.panel()->name.text()==L"Вдохновение","ctrl A edits name not list");
        SendMessageW(w.hwnd_,WM_CLOSE,0,0);
        check(IsWindow(w.hwnd_) && w.textFieldFocused(),"file edit protected from WM_CLOSE");
        shot(w,L"finder-new-folder");
        panelButton(w,1);taskSettle(w);
        auto target=area+L"\\Вдохновение";
        check(fs::is_directory(target) && selected(L"Вдохновение"),"new folder selected by name");
        choose(L"Идея.txt");press(w,VK_F2);
        check(type(P::Name) && w.panel()->name.selStart()==0 && w.panel()->name.selEnd()==4,
              "rename selects stem only");
        shot(w,L"finder-rename");
        nameEntry(w,L"План");enter();
        auto plan=area+L"\\План.txt";
        check(selected(L"План.txt") && readFileUtf8(plan)=="First","rename enter leaves extension");
        press(w,'Z',true);taskSettle(w);
        check(selected(L"Идея.txt") && fs::exists(a) && !fs::exists(plan),"undo rename via keyboard");
        choose(L"Идея.txt");press(w,VK_APPS);
        auto stale=findMenu(w.testMenu_,L"Переместить в Корзину…");
        choose(L"Смета.txt");stale.action();
        check(!w.busy() && !w.panel() && fs::exists(a) && fs::exists(b),"stale menu ignored");
        press(w,'D',true);taskSettle(w);
        check(selected(L"Смета (2).txt"),"duplicate with shortcut");
        press(w,'Z',true);
        check(type(P::Ask),"confirm undo creation");esc();
        check(fs::exists(area+L"\\Смета (2).txt") && recycled==0,"escape cancels undo");
        press(w,'Z',true);panelButton(w,1);taskSettle(w);
        check(!fs::exists(area+L"\\Смета (2).txt") && recycled==1,"confirmed undo to bin");
        choose(L"Смета.txt");press(w,'C',true,true);
        check(w.testPathText_==b,"copy literal path");
        choose(L"Идея.txt");w.testClickRow(named(w,L"Смета.txt"),true,false);
        check(w.selected_.size()==2,"multi-select for paste");
        press(w,'C',true);
        check(w.testClipboard_!=nullptr,"private shell object");
        w.navigate(target);wait(w);
        press(w,'V',true);taskSettle(w);
        check(w.testRows()==2 && w.selected_.size()==2 && readFileUtf8(target+L"\\Идея.txt")=="First" &&
              readFileUtf8(target+L"\\Смета.txt")=="Second","multi paste both visible and selected");
        choose(L"Идея.txt");press(w,'X',true);
        w.goUp();wait(w);press(w,'V',true);
        check(type(P::Ask) && fs::exists(target+L"\\Идея.txt"),"cut deferred until confirmation");
        check(w.panel()->request.inputs.at(0).expected.created!=0 && w.panel()->request.kind==files::Kind::Move,
              "cut through private OLE retains original timestamps");
        esc();press(w,'V',true);
        check(type(P::Ask),"escape keeps cut available");
        enter();
        check(!w.testClipboard_ && fs::exists(area+L"\\Идея (2).txt") && fs::exists(a) && !fs::exists(target+L"\\Идея.txt"),
              "cut out, no overwrite, clears only private cut");
        press(w,'Z',true);taskSettle(w);
        check(fs::exists(target+L"\\Идея.txt") && fs::exists(a),"move undone");

        choose(L"Вдохновение");press(w,VK_APPS);
        findMenu(w.testMenu_,L"Сжать в ZIP…").action();
        check(type(P::Name) && w.panel()->name.text()==L"Вдохновение.zip","ZIP default name");
        enter();
        auto packed=area+L"\\Вдохновение.zip";
        check(selected(L"Вдохновение.zip") && fs::exists(packed),"archive selected");
        press(w,VK_SPACE);taskSettle(w);
        check(type(P::Zip) && w.panel()->catalog->items.size()==3 && w.panel()->visible.size()==1,"space opens read-only catalog");
        press(w,VK_RIGHT);
        check(w.panel()->visible.size()==2 && w.panel()->branch==L"Вдохновение","catalog navigation");
        press(w,VK_DOWN);shot(w,L"finder-archive");
        press(w,VK_BACK);press(w,VK_RETURN);
        check(type(P::Zip) && w.panel()->visible.size()==2,"keyboard archive back and enter");
        panelButton(w,1);taskSettle(w);
        check(fs::exists(area+L"\\Вдохновение (2)\\Идея.txt") &&
              !fs::exists(area+L"\\Вдохновение (2)\\Смета.txt"),"extract only selected member");
        choose(L"Вдохновение.zip");enter();
        check(type(P::Zip),"enter zip browser");
        panelButton(w,2);taskSettle(w);
        check(fs::exists(area+L"\\Вдохновение (3)\\Вдохновение\\Идея.txt") &&
              fs::exists(area+L"\\Вдохновение (3)\\Вдохновение\\Смета.txt"),"extract all");
        choose(L"Вдохновение.zip");press(w,VK_DELETE);
        check(type(P::Ask),"delete opens sheet");shot(w,L"finder-trash");
        esc();check(fs::exists(packed),"delete escape");
        press(w,VK_DELETE,false,true);
        check(type(P::Ask),"shift delete also requires bin");
        panelButton(w,1);taskSettle(w);
        check(recycled==2 && !fs::exists(packed),"confirmed trash isolated");
        choose(L"Смета.txt");
        auto task=w.job(files::Kind::Duplicate);task.inputs=w.sources();
        w.submit(task,true);
        SendMessageW(w.hwnd_,WM_CLOSE,0,0);
        check(type(P::Progress) && w.work_.active() && w.work_.paused() && w.busy(),"close reveals paused task");
        panelButton(w,2);panelSettle(w);
        check(w.work_.active() && w.minimizedWork_ && !w.panel(),"progress in background");
        w.showProgress(true);panelSettle(w);
        check(type(P::Progress),"restore progress");shot(w,L"finder-progress");
        press(w,VK_ESCAPE);taskSettle(w);
        check(!fs::exists(area+L"\\Смета (2).txt") && !w.busy(),"cancel before first write");
        w.submit(task,true);
        w.newTab(target);wait(w);
        w.work_.setPause(false);taskSettle(w);
        check(samePath(w.folder_,target) && w.selected_.empty() && fs::exists(area+L"\\Смета (2).txt"),
              "finishing elsewhere does not steal tab selection");
        w.closeTab(w.activeTab_);wait(w);
        check(w.testRows()>2 && w.history_.size()<=files::maxHistory,"return to refreshed list");
        w.fe_.testBin={};
        transfers(w,area);
        std::printf("FILE UI OK %d checks, name, copy and cut with real private OLE, selection, catalog, pause and undo\n",
                    countChecks-first);std::fflush(stdout);
    }
    static void workspace(W& w,const std::wstring& base) {
        auto art=base+L"\\Съёмка",docs=base+L"\\Документы",archive=base+L"\\Архив";
        auto first=docs+L"\\Письмо.txt",second=archive+L"\\Письмо.txt";
        auto& thumbs=*w.fe_.thumbs;
        check(transferfixture::write(first,narrow(L"Летний маршрут\n\nУтром встретимся у лодочной станции. Потом идём по тропе вдоль озера. К закату вернёмся к мосту.\n\nДо встречи!\n")) &&
              transferfixture::write(second,"This is the other letter.") &&
              transferfixture::write(docs+L"\\.secret.txt","hidden"),"finder same name two documents");
        for(int i=1;i<=71;++i) check(transferfixture::write(docs+L"\\Работа "+std::to_wstring(i)+L".txt","Work sample."),
            "finder scroll collection");
        pictures(*w.env_.dev,*w.env_.cfg,art);
        w.navigate(docs);wait(w);
        check(w.testRows()==72,"finder dot item invisible");
        press(w,VK_OEM_PERIOD,true,true);check(w.testRows()==73,"finder dot item shown");
        press(w,VK_OEM_PERIOD,true,true);check(w.testRows()==72,"finder dot item hidden");
        w.setQuery(L"Работа");wait(w);
        press(w,VK_END);auto selected=w.testSelected();auto scroll=w.contentScroll();
        check(w.testRows()==71 && scroll>100 && selected.size()==1,"finder long selection scrolled");
        press(w,'T',true);check(w.tabs_.size()==2 && w.activeTab_==1 && w.testRows()==72 && w.query_.empty(),"finder new tab");
        press(w,'L',true);
        check(w.address_ && w.searchFocused_ && w.query_==docs,"finder path hotkey");
        w.setQuery(art);press(w,VK_RETURN);
        check(!w.address_ && !w.searchFocused_ && w.folder_==art && w.testRows()==11,"finder jump to typed folder");
        tool(w,0);
        click(w,w.browserLayout().cell(3));
        check(w.currentRow()==3 && w.testSelected().size()==1,"finder grid click");
        shot(w,L"finder-icons");
        press(w,VK_DOWN);check(w.currentRow()==3+w.browserLayout().columns,"finder grid stride");
        press(w,VK_UP);check(w.currentRow()==3,"finder grid return");
        tool(w,2);
        settleViews(w);
        check(w.before_.view && w.before_.view->list->folder==base && w.after_.folder.empty(),"finder parent on left");
        shot(w,L"finder-columns");
        press(w,VK_LEFT);settleViews(w);
        check(w.folder_==base && w.after_.view && w.after_.view->order.size()==11 && !w.before_.view,"finder child on right");
        shot(w,L"finder-child");
        press(w,VK_RIGHT);settleViews(w);check(w.folder_==art,"finder enter column folder");
        tool(w,3);press(w,VK_HOME);press(w,VK_RIGHT);press(w,VK_RIGHT);
        auto film=w.browserLayout();
        click(w,film.cell(3));check(w.currentRow()==3,"finder film hit");
        shot(w,L"finder-gallery");
        check(thumbs.bytes()<=ThumbService::budget && thumbs.bytes()>1024*128,"finder thumbnail cache valid");
        press(w,VK_SPACE);check(w.inspecting_ && w.browserLayout().strip.h==0,"finder large photo");
        shot(w,L"finder-inspect");
        press(w,VK_LEFT);check(w.currentRow()==2,"finder navigate in preview");
        press(w,VK_ESCAPE);check(!w.inspecting_ && w.mode_==ViewStyle::Gallery,"finder return to gallery");
        press(w,VK_TAB,true,true);
        check(w.folder_==docs && w.mode_==ViewStyle::List && w.testSelected()==selected && w.activeTab_==0 &&
              w.query_==L"Работа" && std::abs(scroll-w.contentScroll())<1,"finder shared tab restores filter selection and scroll");
        press(w,VK_TAB,true);
        check(w.folder_==art && w.mode_==ViewStyle::Gallery && w.currentRow()==2 && w.query_.empty(),"finder gallery selection remembered");
        press(w,'W',true);
        check(w.tabs_.size()==1 && w.folder_==docs && w.query_==L"Работа","finder close only tab");
        press(w,'T',true,true);
        check(w.tabs_.size()==2 && w.folder_==art && w.currentRow()==2,"finder reopen last closed");
        press(w,'W',true);press(w,'L',true);w.setQuery(L"https://invalid.example/a");press(w,VK_RETURN);
        check(w.folder_==docs && !w.address_ && w.query_==L"Работа","finder refuses URL and saves filter");
        w.feedback_.clear();
        press(w,VK_ESCAPE);check(w.query_.empty(),"finder clear filter");
        press(w,VK_HOME);w.selectOnly(int(named(w,L"Письмо.txt")));
        press(w,VK_F3);
        transferfixture::until([&]{pump();return w.textPreview_.starts_with(L"Летний");},"finder UTF8 text ready");
        shot(w,L"finder-text");
        press(w,VK_SPACE);
        check(!w.inspecting_ && w.mode_==ViewStyle::List && w.textPreview_.empty(),"finder return to list");
        press(w,VK_RETURN);
        check(w.testLastOpened()==first,"finder open via Enter");
        press(w,VK_F10,false,true);
        auto tags=findMenu(w.testMenu_,L"Теги");
        check(tags.children.size()==9,"finder nine Spotlight tag colors");
        auto tag=[&] {
            auto next=w.generation_+1;
            findMenu(findMenu(w.testMenu_,L"Теги").children,L"Синий").action();
            transferfixture::until([&]{pump();return w.generation_>=next;},"finder tagged and refreshed");
            wait(w);
            check(w.itemAt(w.currentRow()) && w.itemAt(w.currentRow())->tags==(1u<<4),"finder tag persisted");
        };
        tag();
        w.navigate(archive);wait(w);
        auto r=w.testRowRect(named(w,L"Письмо.txt"));
        SendMessageW(w.hwnd_,WM_RBUTTONUP,0,MAKELPARAM(int(r.cx()),int(r.cy())));
        check(w.testSelected().size()==1 && w.itemAt(w.currentRow())->path==second,"finder right click selects correct file");
        tag();
        press(w,VK_RETURN);check(w.testLastOpened()==second,"finder second letter");
        w.navigate(L"tahoe:tag:4");wait(w);
        check(w.testRows()==2 && w.view_->keys[0]!=w.view_->keys[1],"finder duplicate names keep independent identifiers");
        std::set<std::wstring> opened;
        for(int i:{0,1}) {
            w.selectOnly(i);press(w,VK_RETURN,true);opened.insert(w.testLastOpened());
        }
        check(opened==std::set<std::wstring>{first,second},"finder right locations in duplicate results");
        shot(w,L"finder-tags");
        w.navigate(L"tahoe:recent");wait(w);
        check(w.view_->rowOfKey.contains(w.keyOf(first)) && w.view_->rowOfKey.contains(w.keyOf(second)) && w.testRows()<=40,
            "finder recently opened files all session only");
        w.navigate(art);wait(w);w.actionMenu(100,40);
        findMenu(w.testMenu_,L"Добавить в избранное").action();
        check(w.favorites_==std::vector<std::wstring>{art},"finder favorite folder added");
        w.readFavorites();check(w.favorites_==std::vector<std::wstring>{art},"finder favorite saved");
        w.actionMenu(100,40);findMenu(w.testMenu_,L"Убрать из избранного").action();
        check(w.favorites_.empty(),"finder favorite folder removed");
        w.navigate(base);wait(w);
        for(int i=0;i<60;++i) w.newTab((i%2)?archive:docs);
        wait(w);check(w.tabs_.size()==W::maxTabs,"finder bounded tabs");
        for(int i=0;i<100;++i) w.setTab(i%W::maxTabs);
        w.setTab(0);wait(w);check(w.folder_==base,"finder fast switching settles on first tab");
        while(w.tabs_.size()>1) w.closeTab(w.tabs_.size()-1);
        wait(w);check(w.closedTabs_.size()==8 && w.folder_==base,"finder closed tab history bounded");
        w.feedback_.clear();
    }
    static void handoff(HWND sink,const std::wstring& base) {
        for(auto& path:std::vector<std::wstring>{base+L"\\Проект 12",L"X:\\",L"X:\\А Б\\",L"\\\\server\\Office files",L"X:\\🚀"}) {
            auto cmd=L"shell.exe "+arguments(path);
            int n=0;
            auto argv=CommandLineToArgvW(cmd.c_str(),&n);
            check(argv && n==5 && !wcscmp(argv[1],L"--app") && !wcscmp(argv[2],L"finder") &&
                  !wcscmp(argv[3],L"--path") && path==argv[4],"finder quoted path exact Windows round trip");
            LocalFree(argv);
        }
        for(auto bad:{L"foo",L"X:",L"X:temp",L"X:\\a\\\" --flag",L"X:\\redir\nfoo",L"X:\\a:b",L"\\\\?\\GLOBALROOT",L"\\\\.\\name",
            L"shell:appsfolder",L"file:///C:/test",L"https://invalid.example"})
            check(!validAddress(bad) && arguments(bad).empty(),"finder refuses invalid input");
        Requests requests;
        auto submit=[&](std::wstring text) {
            COPYDATASTRUCT data{kCopyCommand,DWORD(text.size()*2),text.data()};
            return requests.accept(data,sink);
        };
        COPYDATASTRUCT malformed{kCopyCommand,12,nullptr};
        check(!requests.accept(malformed,sink),"finder missing payload");
        malformed.lpData=&malformed;malformed.cbData=13;
        check(!requests.accept(malformed,sink),"finder odd payload");
        malformed.cbData=0x40000001;
        check(!requests.accept(malformed,sink),"finder oversized payload");
        check(!submit(L"status\n"+base) && !submit(L"testbusy\n30") && !submit(L"open\nfoo") &&
              !submit(L"open\n"+base+std::wstring(1,L'\0')),"finder no test verbs or embedded nulls");
        for(int i=0;i<1000;++i) check(submit(L"open\n"+base),"finder same path coalesced");
        for(int i=1;i<int(Requests::limit);++i) check(submit(L"open\n"+base+std::to_wstring(i)),"finder request queued");
        check(!submit(L"open\n"+base) && requests.queue.size()==Requests::limit,"finder bounded request queue");
        MSG msg{};
        check(PeekMessageW(&msg,sink,WM_FINDER_OPEN,WM_FINDER_OPEN,PM_REMOVE) && !msg.wParam && !msg.lParam &&
              !PeekMessageW(&msg,sink,WM_FINDER_OPEN,WM_FINDER_OPEN,PM_REMOVE),"finder requests use one pointer-free wakeup");
        for(int i=0;i<int(Requests::limit);++i) {
            auto item=requests.pop();check(item && item->path==(i?base+std::to_wstring(i):base),"finder transfer in order");
        }
        check(!requests.pop(),"finder no replay");
        auto path=testData+L"\\finder-session-fixture.json";
        SessionState state;
        state.clean=false;
        state.windows.push_back({base,{-1901,-150,-1251,390},1.25f,true});
        state.strikes={{base,1}};
        check(writeSession(path,state),"finder crash recovery written");
        auto read=readSession(path);
        check(!read.clean && read.windows.size()==1 && read.windows[0].folder==base && read.windows[0].rect.left==-1901 &&
              read.windows[0].scale==1.25f && read.windows[0].settled && read.strikes==state.strikes,
            "finder negative coordinate recovery");
        state.windows.front().folder=L"\\\\fixture\\offline";
        check(writeSession(path,state) && readSession(path).windows.empty(),"finder skips unattended remote recovery");
        state.windows.resize(kWindows+1);check(!writeSession(path,state),"finder refuses oversized session");
        for(float dpi:{.9f,1.f,1.25f,1.5f,1.75f,2.f,2.5f,3.f,3.25f})
        for(RECT screen:std::vector<RECT>{{0,32,1920,1040},{-780,-1200,0,0},{-4000,-432,-1440,1090},{1080,32,4930,2048},
            {-500,0,0,850},{0,-450,800,0},{-1280,-120,0,600},{-2560,0,-1120,680}})
        for(int i=0;i<36;++i) {
            float scale=appframe::scale(screen,dpi,680,420);
            RECT old{-5600+i*204,-2000+i*147,-3800+i*196,-1207+i*175};
            auto next=appframe::fit(old,screen,scale,680,420);
            auto again=appframe::fit(next,screen,scale,680,420);
            check(DesktopTestPeer::encloses(screen,next) && EqualRect(&next,&again) && scale<=dpi &&
                next.bottom-next.top>=std::floor(420*scale) && next.right-next.left>=std::floor(680*scale),
                "finder mixed DPI recovery stays inside monitor, no resize loop");
        }
    }
    static void cycles(const FinderEnv& fe,const AppWindow::Env& env,MonitorInfo monitor) {
        auto resources=[] {
            DWORD n=0;GetProcessHandleCount(GetCurrentProcess(),&n);
            return std::array<DWORD,3>{n,GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS),GetGuiResources(GetCurrentProcess(),GR_USEROBJECTS)};
        };
        Backdrop background;
        auto one=[&](int i) {
            {
                W w(fe,L"");w.animateShowClose=w.activateOnShow=false;
                monitor.scale=(i%4==0?1.f:i%4==1?1.75f:i%4==2?1.25f:1.5f);
                monitor.work.right=monitor.work.left+(i%4==1?860:1400);
                monitor.work.bottom=monitor.work.top+(i%4==3?560:1130);
                check(w.create(env,monitor),"finder cycle create");
                w.ignoreRealMouse(true);w.forceActive(true);
                check(DesktopTestPeer::encloses(monitor.work,w.screenRect()),"finder initial fit");
                w.navigate(fe.sandbox);wait(w);
                w.setMode(ViewStyle(i%4));w.selectOnly(0);
                w.tick(.016);w.testRenderNow();env.dev->flushCommit();
                int region=background.addRegion([&w]{w.invalidate();});
                check(region==0,"finder previously released region reused");
                w.regions_[&background]=region;
                check(!IsWindowVisible(w.hwnd_) && !isBrowserWindow(w.hwnd_),"finder test never grouped or visible");
                auto old=w.screenRect();
                w.pendingRect_={old.left+19,old.top+13,old.right+19,old.bottom+13};
                w.pendingRectSet_=true;
                w.finishMove();
                check(!w.pendingRectSet_ && DesktopTestPeer::encloses(monitor.work,w.screenRect()),
                    "finder final drag frame committed before save");
                w.navigate(fe.sandbox+L"\\Съёмка");
                w.destroy();
                check(w.regions_.empty(),"finder old region detached");
            }
            pump();fe.thumbs->deliver();
            check(fe.thumbs->listeners_.empty() && !fe.thumbs->pending(),"finder subscriptions closed");
        };
        for(int i=0;i<4;++i) one(i);
        Sleep(80);pump();
        auto before=resources();
        int n=GetEnvironmentVariableW(L"TAHOE_TEST_FINDER_STRESS",nullptr,0)?144:24;
        for(int i=0;i<n;++i) {
            one(i);
            check(!RowTextPool::activeWorkers(),"finder no permanent row workers after close");
            if(i%24==23 && n>24) {
                Sleep(70);pump();auto r=resources();
                std::printf("Finder group %d handles %lu gdi %lu user %lu\n",i+1,r[0],r[1],r[2]);
            }
        }
        Sleep(80);pump();
        auto after=resources();
        std::printf("FINDER CYCLES %d DComp windows handles %lu/%lu GDI %lu/%lu USER %lu/%lu\n",n,
            before[0],after[0],before[1],after[1],before[2],after[2]);std::fflush(stdout);
        check(after[0]<=before[0]+8 && after[1]<=before[1]+2 && after[2]<=before[2]+2,"finder repeated close handle bound");
    }
    static void host(const wchar_t* config) {
        auto folder=testData+L"\\Проекты";
        if(!dirExists(folder)) return;
        Options o;o.configDir=config;o.path=folder;o.instance=L"Fixture-"+std::to_wstring(GetCurrentProcessId());
        auto names=namesFor(o.instance);
        check(names.windowClass!=L"TahoeShell.Finder" && names.stateFile.starts_with(testData) &&
              names.windowFile.starts_with(testData),"finder host uses isolated names");
        FinderApp app(o,names,nullptr);
        auto& host=app.host_;
        AppHost::Options opts;opts.configDir=config;opts.appClass=names.appClass.c_str();opts.title=L"Finder test";opts.tool=true;
        opts.appearance=L"light";
        check(host.init(opts),"finder multiwindow host initialized");
        app.reloadTheme();
        app.thumbs_.start(host.hwnd(),host.dev().d2d.Get());
        app.sessionPath_=names.stateFile;
        auto start=Clock::now();int stage=0;
        auto& wins=app.wins_;
        auto ready=[&] {
            for(auto& w:wins) {
                check(!IsWindowVisible(w->hwnd()) && w->screenRect().right<GetSystemMetrics(SM_XVIRTUALSCREEN)-300,
                    "finder host remains hidden and isolated");
                if(!w->settled()) return false;
            }
            return true;
        };
        auto send=[&](std::wstring text) {
            COPYDATASTRUCT data{kCopyCommand,DWORD(text.size()*2),text.data()};
            return SendMessageW(host.hwnd(),WM_COPYDATA,0,LPARAM(&data))!=0;
        };
        auto home=app.open(folder);
        check(home && home->fe_.test && wins.size()==1,"finder host one initial window");
        uint64_t frames=0,stationary=0;
        host.onMessage=[&](UINT msg,WPARAM wp,LPARAM lp,LRESULT& result) {
            if(msg!=WM_TIMER || wp!=251) return app.onMessage(msg,wp,lp,result);
            check(ms(start)<16000,"finder host loop deadline");
            check(host.captureCount()==0 && host.backdropCount()==0,"finder fixture never starts captures");
            result=0;
            if(!app.closing_.empty() || !app.requests_.queue.empty() || !ready()) return true;
            if(stage==0) {
                check(!send(L"status\nignored") && send(L"open\n"+folder+L"\\Архив"),"finder native copydata accepts only open");
                ++stage;
            } else if(stage==1) {
                check(wins.size()==2 && wins[1]->folder()==folder+L"\\Архив","finder second launch different folder");
                check(send(L"open\n"+folder+L"\\Архив"),"finder second launch same folder");
                ++stage;
            } else if(stage==2) {
                check(wins.size()==2,"finder identical path reused");
                for(int i=0;i<24;++i) home->testKeyMods(WM_KEYDOWN,'N',true,false);
                ++stage;
            } else if(stage==3) {
                check(wins.size()==kWindows && host.windows().size()==kWindows && RowTextPool::activeWorkers()<=6,
                    "finder ten-window and shared worker limits");
                for(size_t i=1;i<wins.size();++i) PostMessageW(wins[i]->hwnd(),WM_CLOSE,0,0);
                ++stage;
            } else if(stage==4) {
                check(wins.size()==1 && wins.front().get()==home && host.windows().size()==1 &&
                      app.thumbs_.listeners_.size()==1 && RowTextPool::activeWorkers()<=2,"finder close nine leaves original");
                home->setMode(ViewStyle::List);home->selectOnly(0);
                home->feedback_.clear();KillTimer(home->hwnd(),W::kFeedback);
                home->testRenderNow();
                frames=host.frames();stationary=GetTickCount64();++stage;
            } else if(stage==5) {
                if(frames!=host.frames()) {frames=host.frames();stationary=GetTickCount64();}
                if(GetTickCount64()-stationary>300) {
                    check(frames>0,"finder animation clock stops when idle");
                    auto preview=testData+L"\\finder-light.png";
                    home->requestSnapshot(preview,[&stage]{stage=7;});
                    ++stage;
                }
            } else if(stage==7) {
                check(fileExists(testData+L"\\finder-light.png"),"finder light snapshot");
                PostMessageW(home->hwnd(),WM_CLOSE,0,0);++stage;
            }
            return true;
        };
        check(SetTimer(host.hwnd(),251,45,nullptr)!=0,"finder host QA deadline");
        check(host.run()==0 && stage==8 && wins.empty() && app.quitting_ && host.windows().empty() &&
            !RowTextPool::activeWorkers() && app.thumbs_.listeners_.empty() && !app.thumbs_.pending(),"finder exits after last window");
        auto saved=readSession(app.sessionPath_);
        check(fileExists(app.sessionPath_) && saved.clean && saved.windows.empty() && saved.strikes.empty(),"finder clean exit clears paths");
        KillTimer(host.hwnd(),251);host.onMessage={};
        std::printf("FINDER HOST OK native launch requests, 10 windows, idle clock stopped after %llu frames, all closed\n",
            static_cast<unsigned long long>(frames));std::fflush(stdout);
    }
    static void menuBar(const FinderEnv& fe,const AppWindow::Env& env,MonitorInfo m,const std::wstring& config) {
        W w(fe,L"");
        w.spec_.windowClass=L"TahoeShell.Finder";
        w.activateOnShow=false;w.animateShowClose=false;
        check(w.create(env,m),"finder menu target hidden test window");
        w.ignoreRealMouse(true);w.forceActive(true);
        w.navigate(fe.sandbox);wait(w);w.selectOnly(1);w.testRenderNow();
        check(!IsWindowVisible(w.hwnd_) && isBrowserWindow(w.hwnd_),"finder menu targets only this hidden process");
        MenuProvider provider;
        provider.load(config,env.cfg,nullptr);
        AppContext ctx{w.hwnd_,{L"test",L"TahoeShell.Finder",GetCurrentProcessId()},L"Finder"};
        const auto menu=provider.build(ctx);
        auto item=[&](const std::wstring& title,const std::wstring& label) {
            for(auto& t:menu) if(t.title==title && t.build) for(auto& c:t.build()) if(c.title==label) return c;
            check(false,"finder menu command present");return MenuItem{};
        };
        auto click=[&](std::wstring title,std::wstring label) {
            auto entry=item(title,label);
            check(entry.enabled && entry.action,"finder enabled top menu item");
            entry.action();pump();wait(w);w.testRenderNow();
        };
        check(item(L"Вид",L"Список").checked && !item(L"Файл",L"Вернуть закрытую вкладку").enabled &&
              !item(L"Переход",L"Следующая вкладка").enabled,"finder status from correct window");
        click(L"Вид",L"Значки");check(w.mode_==ViewStyle::Icons && item(L"Вид",L"Значки").checked,"finder top menu switches grid");
        click(L"Файл",L"Новая вкладка");check(w.tabs_.size()==2,"finder file/new tab");
        click(L"Вид",L"Колонки");check(w.mode_==ViewStyle::Columns,"finder column selected");
        click(L"Переход",L"Предыдущая вкладка");check(w.mode_==ViewStyle::Icons && w.activeTab_==0,"finder tab menu");
        click(L"Файл",L"Быстрый просмотр");check(w.inspecting_ && item(L"Файл",L"Быстрый просмотр").checked,"finder top preview");
        click(L"Файл",L"Быстрый просмотр");
        click(L"Файл",L"Закрыть вкладку");check(w.tabs_.size()==1,"finder close current only");
        click(L"Файл",L"Вернуть закрытую вкладку");check(w.tabs_.size()==2,"finder restore tab");
        check(!SendMessageW(w.hwnd_,kBrowserCommand,UINT(Command::Transfer)+1,0) &&
              !SendMessageW(w.hwnd_,kBrowserCommand,UINT(Command::Icons),42),"finder rejects unknown menu payload");
        click(L"Файл",L"Новая папка…");
        check(w.panel() && w.textFieldFocused() && w.testSheetCount()==1,"file menu opened name sheet");
        press(w,VK_ESCAPE);panelSettle(w);w.testRenderNow();
        w.selectOnly(int(named(w,L"Письмо.txt")));w.testRenderNow();
        check(!item(L"Файл",L"Посмотреть содержимое ZIP").enabled &&
              !item(L"Файл",L"Ход операции…").enabled,"zip and progress follow actual file type and job");
        click(L"Файл",L"Переименовать…");
        check(w.panel() && w.panel()->name.text()==L"Письмо.txt","rename menu points to selected file");
        press(w,VK_ESCAPE);panelSettle(w);
        auto stale=item(L"Файл",L"Новая вкладка");
        w.destroy();stale.action();pump();
        check(!w.hwnd_ && w.tabs_.size()==2,"finder ignores stale action after close");
    }
    static void smallSheets(FinderEnv fe,AppWindow::Env env,MonitorInfo m) {
        const auto initial=countChecks;
        const bool originalDark=env.cfg->isDark();
        for(float scale:{1.f,1.25f,1.5f,1.75f,2.f,2.5f}) for(bool light:{false,true}) {
            env.cfg->forceAppearance(light?"light":"dark");
            lang::force(light?"en":"ru");
            m.scale=scale;m.dpi=UINT(std::round(scale*96));
            W w(fe,L"");
            w.animateShowClose=w.activateOnShow=false;
            check(w.create(env,m),"finder compact sheets host");
            w.ignoreRealMouse(true);w.forceActive(true);
            w.setWidth(1);w.setHeight(1);
            w.navigate(fe.sandbox);wait(w);
            w.testRenderNow();
            check(w.width_>=int(w.pt(679)) && w.height_>=int(w.pt(419)) && std::abs(w.scale_-scale)<.01f,
                  "finder minimum geometry and scale");
            auto bounds=[&] {
                panelSettle(w);
                check(w.panel() && !w.sheets_.empty(),"active sheet at minimum size");
                auto& s=*w.sheets_.back();
                check(s.rect.x>=0 && s.rect.right()<=w.width_+1 && s.rect.y>=0 && s.rect.bottom()<=w.height_+1,
                      "sheet within small frame");
                float edge=0;
                for(auto& item:s.buttons) {
                    check(item.x>edge && item.w>0 && item.right()<=s.rect.w && item.y>=w.panel()->body.bottom() &&
                          item.bottom()<=s.rect.h,"buttons inside sheet, beyond body and separated");
                    edge=item.right();
                }
            };
            auto escape=[&]{
                press(w,VK_ESCAPE);panelSettle(w);
                check(!w.panel() && !w.work_.active(),"ESC dismisses without IO");
            };
            press(w,'N',true,true);bounds();
            check(w.textFieldFocused(),"compact name field focused");
            if(scale==1.25f && light) shot(w,L"finder-folder-compact-en");
            escape();
            auto src=w.job(files::Kind::Trash);
            src.inputs={{fe.sandbox+L"\\"+std::wstring(240,L'Я')+L".txt"}};
            w.prompt(src);bounds();escape();
            src.kind=files::Kind::Copy;src.folder=L"D:\\Pictures";
            w.prompt(src);bounds();escape();
            auto catalog=std::make_shared<files::Catalog>();
            catalog->archive.path=fe.sandbox+L"\\Photos.zip";
            for(unsigned k=0;k<32;++k) {
                catalog->items.push_back({L"Photo "+std::to_wstring(k+1)+L".jpg",1000000+1000*k,false});
                catalog->bytes+=catalog->items.back().size;
            }
            w.showCatalog(catalog);bounds();
            check(w.panel()->page>=2 && w.panel()->page<32 && w.panel()->visible.size()==32,"long catalog fits small window");
            press(w,VK_END);
            check(w.panel()->selected==31 && w.panel()->first+w.panel()->page==32,"scroll to last ZIP entry");
            if(scale==1.5f && light) shot(w,L"finder-archive-compact-en");
            if(scale==1.f && !light) shot(w,L"finder-archive-compact");
            w.closeSheet();
            w.fileError(lang::tr(L"Объект изменился. Обновите список"));
            check(w.sheets_.size()==1 && w.panel() && w.panel()->type==W::FilePanel::Type::Error &&
                  w.sheets_.back()->appear.value()>.9,"no double labels or veil flash on immediate replacement");
            bounds();escape();
            w.destroy();pump();fe.thumbs->deliver();
        }
        env.cfg->forceAppearance(originalDark?"dark":"light");
        lang::force("ru");
        std::printf("FINDER SMALL SHEETS OK %d checks 680x420, 100 to 250 percent, RU dark and EN light\n",countChecks-initial);
    }
    static void run(Device& dev,Config& cfg,const std::wstring& config) {
        int start=countChecks;
        check(SUCCEEDED(OleInitialize(nullptr)),"finder OLE test apartment");
        files::fixture::run();
        geometry();
        auto base=testData+L"\\Проекты";
        check(CreateDirectoryW(base.c_str(),nullptr)!=FALSE,"finder sample folder");
        for(auto name:{L"Архив",L"Эскизы",L"Документы",L"Съёмка"})
            check(CreateDirectoryW((base+L"\\"+name).c_str(),nullptr)!=FALSE,"finder sample subfolder");
        for(auto name:{L"План поездки.txt",L"План поездки 2.txt",L"План поездки 10.txt",L"Глава 1.md",L"Заметки.md",
                       L"Таблица.csv",L"Расписание.csv",L"Открытие выставки • зимний сезон 2027.txt",L"Кураторы.txt",
                       L"Рецепт.html",L"Развороты.txt",L"Цветовая палитра.txt",L"Q4 — estimates.csv",L"Письмо.txt"})
            check(transferfixture::write(base+L"\\"+name,"Sample text\nSecond line."),"finder harmless file");
        HWND sink=specimen(90,90);
        channels(sink);handoff(sink,base);
        ThumbService thumbs;
        thumbs.start(sink,dev.d2d.Get());
        cache(thumbs);
        GlassRenderer renderer;check(renderer.init(dev,L""),"finder glass renderer");
        lang::force("ru");
        design().init(&dev,&cfg);
        FinderTheme theme;theme.read(cfg.theme().prefs,cfg.finderTheme(),cfg.finderMotion());
        FinderEnv fe;
        fe.storage=testData+L"\\Finder-settings";
        check(CreateDirectoryW(fe.storage.c_str(),nullptr)!=FALSE,"finder isolated settings");
        fe.sandboxPlaces={{L"Проекты",false,base,"folder",{},0},
            {L"Эскизы",false,base+L"\\Эскизы","photo",{},0},{L"Документы",true,base+L"\\Документы","doc",{},0},
            {L"Архив",false,base+L"\\Архив","archivebox",{},1}};
        fe.test=true;fe.sandbox=base;fe.theme=&theme;fe.thumbs=&thumbs;
        AppWindow::Env env;
        env.cfg=&cfg;env.dev=&dev;env.glass=&renderer;env.requestFrame=[] {};
        auto x=GetSystemMetrics(SM_XVIRTUALSCREEN)-9800;
        auto m=MissionTestPeer::monitor(x,0,4700,2700,1);
        {
            W w(fe,L"");
            w.animateShowClose=w.activateOnShow=false;
            check(w.create(env,m),"finder offscreen DComp");
            w.ignoreRealMouse(true);w.forceActive(true);
            w.setWidth(1100);w.setHeight(734);
            w.navigate(base);
            wait(w);
            check(w.testRows()==18 && w.testWatching(),"finder enumerate complete and watch active");
            check(named(w,L"План поездки 2.txt")<named(w,L"План поездки 10.txt"),"finder natural numeric order");
            w.testClickRow(named(w,L"Письмо.txt"),false,false);
            check(w.testSelected().size()==1,"finder select");
            shot(w,L"finder-list");
            w.setQuery(L"пЛаН");wait(w);check(w.testRows()==3,"finder filter ignores case");
            w.setQuery(L"");wait(w);check(w.testRows()==18,"finder unfilter");
            w.testClickRow(named(w,L"Эскизы"),false,false,true);wait(w);
            check(w.testRows()==0 && w.folder_==base+L"\\Эскизы","finder navigate to empty");
            w.goBack();wait(w);check(w.folder_==base && w.testSelected()==std::vector<std::wstring>{L"Эскизы"},"finder return selects child");
            w.goForward();wait(w);check(w.testRows()==0,"finder history forward");
            w.goUp();wait(w);check(w.folder_==base,"finder parent");
            w.testClickRow(named(w,L"Письмо.txt"),false,false,true);
            check(w.testLastOpened()==base+L"\\Письмо.txt","finder simulated launch");
            for(int i=0;i<240;++i) w.navigate(i%2?base:base+L"\\Архив");
            wait(w);check(w.testRows()==18 && w.testBackDepth()==100,"finder last of rapid switches and capped history");
            for(int i=0;i<250;++i) w.setQuery(L"Искать "+std::to_wstring(i));
            w.setQuery(L"Сезон");wait(w);check(w.testRows()==1,"finder final of 251 queries");
            w.setQuery(L"");wait(w);
            Sleep(45);
            check(transferfixture::write(base+L"\\Новый.txt","Added"),"finder add file");
            transferfixture::until([&]{pump();thumbs.deliver();return w.testRows()==19;},"finder change notification");
            workspace(w,base);
            actions(w,base);
            w.navigate(base+L"\\Архив");
            w.destroy();
        }
        smallSheets(fe,env,m);
        menuBar(fe,env,m,config);
        cycles(fe,env,m);
        pump();thumbs.deliver();thumbs.stop();DestroyWindow(sink);
        OleUninitialize();
        std::printf("FINDER OK %d checks, generation, memory ceiling, rapid switches, type filter, real folder updates and DComp\n",
            countChecks-start);std::fflush(stdout);
    }
};
} // namespace tahoe::finder
