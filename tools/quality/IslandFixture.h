#pragma once
#include "core/WatchMotion.h"
namespace tahoe {
struct IslandActivityPeer {
    using Page=Island::Page;
    using View=Island::View;
    using Act=Island::Act;
    using Hit=Island::Hit;
    using Source=EventSource;

    static void events(Device& dev,Config& cfg) {
        IslandEvents model;
        const auto usb=sourceBit(Source::Usb),bt=sourceBit(Source::Bluetooth);
        check(!model.update(Source::Usb,{{L"old",L"Item"}}),"disabled USB silent");
        check(model.configure(usb|bt),"enable new sources");
        check(!model.update(Source::Usb,{{L"1",L"One"}}) && !model.update(Source::Bluetooth,{}),"first device samples silent");
        check(!model.update(Source::Usb,{{L"1",L"One 2"}}),"friendly-name-only changes are silent");
        auto joined=model.update(Source::Usb,{{L"1",L"One 2"},{L"2",L"Two\nUSB"},{L"3",L"Three\u202e"}});
        check(joined && joined->change==IslandEvent::Connected && joined->count==2 && joined->name==L"Three ","batch count and control chars");
        auto left=model.update(Source::Usb,{});
        check(left && left->change==IslandEvent::Disconnected && left->count==3,"one disconnect per batch");
        model.configure(0);
        model.configure(usb|bt);
        check(!model.update(Source::Usb,{{L"1",L"One"}}),"unlock re-baselines");
        for(int i=0;i<3000;++i) check(!model.update(Source::Usb,{{L"1",L"One"}}),"unchanged hardware does not call UI");
        auto& t=cfg.islandForTest();
        auto old=t;
        Island s;
        s.env_.cfg=&cfg;s.env_.dev=&dev;s.enableSelfTest();
        t.enabled=t.charging=t.audioEvents=t.networkEvents=t.usbEvents=t.bluetoothEvents=t.gamepadEvents=true;
        t.focusUntil=0;
        s.batteryChanged(false,70,true);
        check(s.banners_.empty(),"battery baseline");
        s.batteryChanged(true,70,false);
        check(s.banners_.size()==1 && s.banners_.front().kind==Island::BannerKind::Charging,"first charge");
        s.nextBanner();
        s.batteryChanged(true,100,false);
        check(s.banners_.size()==1 && s.banners_.front().source==Source::Power,"full");
        s.nextBanner();
        s.batteryChanged(false,95,false);
        check(s.banners_.size()==1 && !s.banners_.front().connected,"unplug");
        s.nextBanner();s.batteryChanged(false,19,false);s.batteryChanged(false,17,false);
        check(s.banners_.size()==1 && s.banners_.front().kind==Island::BannerKind::LowBattery,"threshold once");
        s.nextBanner();
        s.systemEvent({Source::Gamepad,IslandEvent::Connected,L"Controller"});
        s.systemEvent({Source::Usb,IslandEvent::Connected,L"USB Controller"});
        check(s.banners_.size()==1 && s.banners_.front().source==Source::Gamepad,"one gamepad + USB");
        s.clearSystemEvents();
        s.systemEvent({Source::Bluetooth,IslandEvent::Connected,L"Test"});
        s.systemEvent({Source::Audio,IslandEvent::Changed,L"Test output"});
        check(s.banners_.size()==1 && s.banners_.front().source==Source::Audio,"one Bluetooth + audio");
        s.systemEvent({Source::Audio,IslandEvent::Changed,L"Speakers"});
        check(s.banners_.size()==1 && s.banners_.front().text==L"Speakers","latest output only");
        s.systemEvent({Source::Network,IslandEvent::Disconnected,L"Wi-Fi"});
        s.clearSystemEvents(sourceBit(Source::Audio));
        check(s.banners_.size()==1 && s.banners_.front().source==Source::Audio,"disabled source erased");
        s.clearSystemEvents();
        t.focusUntil=-1;
        s.systemEvent({Source::Usb,IslandEvent::Connected,L"Test"});
        check(s.banners_.empty(),"focus suppression");
        t.focusUntil=0;t.usbEvents=false;
        s.systemEvent({Source::Usb,IslandEvent::Connected,L"Test"});
        check(s.banners_.empty(),"individual toggle");
        t=old;
        std::printf("ISLAND EVENTS OK initial/lock, AC/low/unplug/full, unplug groups, focus, 3000 duplicates\n");
    }
    static void settle(Island& s) {
        for(int i=0;i<120;++i) s.tick(1./60.);
        check(s.testResting(),"island springs settle");
    }
    static void shot(Island& s,Device& dev,const std::wstring& name) {
        bool done=false;
        auto path=testData+L"\\"+name+L".png";
        s.requestSnapshot(path,[&]{done=true;});
        for(int i=0;!done && i<100;++i) {s.render();dev.flushCommit();if(!done) Sleep(3);}
        check(done && fileExists(path) && !dev.lost,"island snapshot");
    }
    static void watchMotion() {
        for(int hz:{30,48,60,75,90,120,144,165,240}) {
            for (double start:{0.,9.8,59.75,3599.75,359999.75}) {
                uint64_t stamp=0;
                float last=0;
                for(int i=0;i<hz*3;++i) {
                    const double t=start+double(i)/hz;
                    const auto ms=watch::milliseconds(t);
                    watch::Frame f(t,true);
                    check(f.progress>=0 && f.progress<=1,"fraction bounded");
                    check(f.current.column(0)==wchar_t(L'0'+(ms/100)%10),"no early carry");
                    if(stamp==ms/100) check(f.progress>=last,"smooth fraction advances monotonically");
                    check(watch::Frame(t,false).progress==1,"pause and reduced motion are exact");
                    stamp=ms/100;last=f.progress;
                }
            }
        }
        check(watch::Frame(59.999,true).current.text()==L"00:59,9","minute before");
        check(watch::Frame(60,true).current.text()==L"01:00,0","minute after");
        check(watch::Frame(3600,true).current.text()==L"1:00:00,0","hours keep fraction");
        check(watch::Frame(360000,false).current.text()==L"100:00:00,0","long stopwatch");
        std::printf("WATCH MOTION OK 9 rates 30-240 Hz, minute, hour, 100 hours, pause, reduced motion\n");
    }
    static void click(Island& s,const char* target) {
        auto pt=s.testPoint(target);
        s.testMouse(WM_LBUTTONDOWN,float(pt.x),float(pt.y));
        s.testMouse(WM_LBUTTONUP,float(pt.x),float(pt.y));
    }
    static void clockFrame(Island& s) {
        auto rect=s.shapeRect();
        const auto right=s.satellite(0),left=s.satellite(1),outer=s.satellite(2);
        check(right.w<=.1f || (right.x>rect.right() && right.right()<=s.contentW()+.1f),"right button cannot cover body");
        check(left.w<=.1f || (left.x>=-.1f && left.right()<rect.x),"left button cannot cover body");
        check(outer.w<=.1f || (outer.x>right.right() && outer.right()<=s.contentW()+.1f),"outer button cannot cover other button");
        int clocks=0;
        for(const auto& l:s.layers_) {
            const bool clock=(l.view==View::Expanded && (Page(l.sub)==Page::Timer || Page(l.sub)==Page::Stopwatch))
                || (l.view==View::Compact && (Act(l.sub)==Act::Timer || Act(l.sub)==Act::Stopwatch));
            if(clock && l.presence.value()>.05) ++clocks;
        }
        check(clocks<=1,"never composite two competing readouts");
        check(!s.watchAnimating() || (s.page_==Page::Stopwatch && s.view_==View::Expanded && s.stopwatchRunning_),"background stopwatch never drives frames");
    }
    static void allFour(Island& s,Device& dev,int dpi) {
        const auto tag=std::to_wstring(dpi);
        s.openStopwatch();settle(s);
        check(s.page_==Page::Stopwatch && s.stopwatchRunning_ && s.timerTotal_>0 && s.pages().size()==6,"timer then stopwatch, both independently present");
        check(s.watchAnimating() && s.watchGlyph_.shown==0,"watch drives frames and offers Pause when running");
        s.watchTestTime_=3599.985;
        shot(s,dev,L"watch-"+tag);
        s.watchTestTime_=3600.092;
        if (dpi==100 || dpi==175) shot(s,dev,L"hours-"+tag);
        s.watchTestTime_=-1;
        const auto track=s.shapeRect();
        check(s.clearRect(track,Page::Downloads).x>s.tabRect(track,5).right(),"six tabs leave room for clear");
        for(int i=0;i<6;++i) {
            auto tab=s.tabRect(track,i);
            check(s.hitAt({LONG(tab.cx()),LONG(tab.cy())})==Hit{Hit::Tab,i},"six tab hit regions");
        }
        const auto end=s.timerEnd_;
        s.stopwatchAcc_=11.123;
        click(s,"button0");settle(s);
        const auto paused=s.stopwatchElapsed();
        check(s.watchGlyph_.shown==1 && s.watchPrecision_.value()>.999,"paused offers resume and milliseconds");
        check(paused>=11.123 && !s.stopwatchRunning_ && !s.watchAnimating() && s.timerEnd_==end && s.timerPaused_<0,"pause affects only stopwatch");
        s.openStopwatch();settle(s);
        check(s.stopwatchElapsed()==paused,"opening stopped watch preserves elapsed time");
        if(dpi==100 || dpi==200) shot(s,dev,L"paused-"+tag);
        click(s,"tab@timer");settle(s);
        check(s.page_==Page::Timer && s.timerEnd_==end && s.timerTotal_>0,"select running timer");
        click(s,"button0");settle(s);
        check(s.timerPaused_>0 && s.stopwatchElapsed()==paused,"timer and stopwatch paused independently");
        const auto remaining=s.timerPaused_;
        click(s,"tab@stopwatch");settle(s);
        check(s.page_==Page::Stopwatch,"select other clock by tab");
        click(s,"button0");settle(s);
        check(s.watchPrecision_.value()<.001 && s.watchGlyph_.shown==0,"resume returns to smooth tenths");
        check(s.stopwatchRunning_ && s.stopwatchElapsed()>=paused && s.timerRemaining()==remaining,"watch resumes independently");
        s.testOpen(View::Compact);settle(s);
        const auto acts=s.activities();
        check(acts.size()==4 && acts[0]==Act::Stopwatch && acts[1]==Act::Timer && acts[2]==Act::Download && acts[3]==Act::Media,"four distinct activities and preferred clock");
        check(!s.watchAnimating(),"compact uses whole seconds");
        check(s.gap_*.5f>s.satellite(2).right()-s.centerX(),"reserve width through outer button");
        if(dpi==100 || dpi==150 || dpi==250) shot(s,dev,L"four-"+tag);
        for(auto key:{"outer","other","bubble","center"}) {
            const auto before=s.activities();
            const auto expect=s.pageFor(before[!strcmp(key,"outer")?3:!strcmp(key,"other")?2:!strcmp(key,"bubble")?1:0]);
            click(s,key);settle(s);
            check(s.view_==View::Expanded && s.page_==expect,"all four routes by mouse");
            s.testOpen(View::Compact);settle(s);
        }
        for(int i=0;i<52;++i) {
            if(i%4==0) s.openStopwatch();
            if(i%4==1) s.testOpen(View::Compact);
            if(i%4==2) s.openPage(Page::Timer);
            if(i%4==3) s.openStopwatch();
            for(int j=0;j<8+(i*31)%55;++j) {s.tick(1./120.);clockFrame(s);}
        }
        s.openPage(Page::Timer);settle(s);
        click(s,"button0");settle(s);
        check(s.timerPaused_<0 && s.stopwatchRunning_,"timer resumes independently");
        s.openStopwatch();settle(s);
        click(s,"button1");settle(s);
        check(s.page_==Page::Timer && !s.stopwatchOn_ && s.timerTotal_>0,"stop watch returns to running timer");
        s.testOpen(View::Expanded,Page::Downloads);settle(s);
    }
    static void bothOrders(Island& s,Device& dev,int dpi) {
        s.testReset();
        s.openStopwatch();settle(s);
        s.stopwatchAcc_=8;
        s.openPage(Page::Timer);settle(s);
        check(s.page_==Page::Timer && s.timerMode_.value()<.01 && s.timerPicker_ && s.stopwatchElapsed()>=8,"watch then timer opens picker");
        click(s,"start");settle(s);
        check(s.timerTotal_>0 && s.stopwatchRunning_ && s.page_==Page::Timer,"timer starts with watch running");
        s.openStopwatch();settle(s);
        check(s.page_==Page::Stopwatch && s.stopwatchElapsed()>=8 && s.timerTotal_>0,"second opening does not restart watch");
        if(dpi==100 || dpi==200) shot(s,dev,L"dual-"+std::to_wstring(dpi));
        s.testOpen(View::Compact);settle(s);
        if(dpi==100) shot(s,dev,L"pair-"+std::to_wstring(dpi));
        check(s.primary()==Act::Stopwatch && s.activities()[1]==Act::Timer,"compact most recent clock");
        click(s,"bubble");settle(s);
        check(s.page_==Page::Timer,"second button opens countdown");
        click(s,"button1");settle(s);
        check(s.page_==Page::Stopwatch && s.stopwatchRunning_ && s.timerTotal_==0,"cancel timer leaves stopwatch");
        s.startTimer(90);s.openPage(Page::Timer);settle(s);
        auto pt=s.testPoint("button1");
        s.testMouse(WM_LBUTTONDOWN,float(pt.x),float(pt.y));
        s.timerEnd_=GetTickCount64();
        s.onTimer(9);settle(s);
        s.testMouse(WM_LBUTTONUP,float(pt.x),float(pt.y));
        check(s.stopwatchRunning_ && s.timerTotal_==0 && s.page_==Page::Stopwatch,"expire while pressed cannot stop another clock");
        check(!s.banners_.empty() && s.banners_.front().kind==Island::BannerKind::TimerDone,"expiration alert retained");
        s.banners_.clear();
        s.reducedCache_=1;s.apply();settle(s);
        check(!s.watchAnimating(),"reduced motion avoids continuous ticks");
        s.reducedCache_=0;
        if(dpi==200 && GetEnvironmentVariableW(L"TAHOE_WATCH_FILM",nullptr,0)) {
            const auto english=lang::en();
            lang::force("ru");
            s.privacy_={};
            s.startTimer(300);
            s.openPage(Page::Timer);
            s.watchTestTime_=58.547;
            settle(s);
            for(int i=0;i<420;++i) {
                if (i==36) s.openStopwatch();
                if (i==168 || i==231) click(s,"button0");
                if (i==265) s.testOpen(View::Compact);
                if (i==319) click(s,"bubble");
                if (i==361) click(s,"button1");
                if(s.stopwatchRunning_) s.watchTestTime_+=1./60.;
                if(s.timerTotal_>0) s.timerEnd_=GetTickCount64()+300000-i*1000/60;
                s.tick(1./60.);
                clockFrame(s);
                shot(s,dev,L"film-"+std::to_wstring(i+1000));
            }
            check(s.timerTotal_==0 && s.stopwatchRunning_,"clock film ran through both controls");
            s.watchTestTime_=-1;
            lang::force(english?"en":"ru");
            settle(s);
        }
        if(dpi==100 && GetEnvironmentVariableW(L"TAHOE_WATCH_FRAMES",nullptr,0)) {
            for(int i=0;i<132;++i) {
                s.watchTestTime_=58.9+i/60.;
                s.tick(1./60.);
                shot(s,dev,L"roll-"+std::to_wstring(1000+i));
            }
            s.watchTestTime_=-1;
        }
        click(s,"button1");settle(s);
        check(!s.stopwatchOn_ && !s.timerTotal_ && !s.watchAnimating(),"last counter exits");
    }
    static void run(Device& dev,Config& cfg) {
        watchMotion();
        design().init(&dev,&cfg);
        events(dev,cfg);
        auto& t=cfg.islandForTest();
        auto old=t;
        GlassRenderer renderer;
        check(renderer.init(dev,L""),"island test renderer");
        const auto originalEnglish=lang::en();
        check(transferfixture::write(testData+L"\\Образец, 1.txt","Safe"),"independent original");
        int renders=0;
        for(int dpi:{100,125,150,175,200,250}) {
            t.enabled=t.media=t.timer=t.downloads=t.shelf=t.notifications=t.privacy=t.split=t.showThird=t.steamDownloads=t.downloadHistory=t.downloadSpeed=true;
            lang::force((dpi==125 || dpi==200)?"en":"ru");
            t.sounds=t.peekOnTrackChange=false;
            t.focusUntil=0;t.priority="auto";t.monitor="primary";
            t.size=dpi==125?"small":dpi==175?"large":"medium";
            Island s;
            s.init({&dev,&cfg,&renderer,[]{}});
            s.enableSelfTest();s.reducedCache_=0;
            check(s.shape_.init(dev,L""),"embedded island shader");
            MonitorInfo monitor;
            const auto vx=GetSystemMetrics(SM_XVIRTUALSCREEN);
            monitor.rect=monitor.work={vx-7000,-780,vx-3000,1380};
            monitor.scale=dpi*.01f;monitor.dpi=UINT(96*monitor.scale);
            s.setMonitor(monitor);
            MediaState m;
            m.has=m.playing=true;m.title=L"Новая песня";m.artist=L"Остров";
            s.testSetMedia(m);s.testSetWave(.8f);
            s.testTimer(300);
            DownloadItem browser;
            browser.key=L"x";browser.name=L"Фото с очень длинным названием 2026.jpg";
            browser.bytes=13u<<20;browser.perSecond=2.2*1048576;browser.changedAt=GetTickCount64();
            s.downloadProgress(browser);
            s.privacy_.mic=s.privacy_.camera=true;
            auto local=[&](const RectF& r){return POINT{LONG(r.cx()),LONG(r.cy())};};
            for(auto p:{"auto","media","download","timer"}) {
                t.priority=p;s.apply();settle(s);
                auto seq=s.activities();
                check(seq.size()==3 && s.view_==View::Compact && s.isOpen(),"three simultaneous activities");
                check(seq.front()==(t.priority=="download"?Act::Download:t.priority=="media"?Act::Media:Act::Timer),"user priority");
                auto main=s.shapeRect(),left=s.satellite(true),right=s.satellite(false);
                check(left.w>8 && left.x>=0 && left.right()<main.x && right.x>main.right() && right.right()<s.contentW(),"both buttons outside capsule and inside surface");
                check(s.hitAt(local(left))==Hit{Hit::Bubble,int(seq[2])} && s.hitAt(local(right))==Hit{Hit::Bubble,int(seq[1])},"correct hit targets on both sides");
                auto bounds=s.contentRect();
                check(bounds.right<vx && bounds.top==-780,"private offscreen monitor");
                check(s.hitRects().size()>=3,"three input regions");
                check(s.spinVisible(),"unknown progress timer active only on screen");
                if(t.priority=="auto" || t.priority=="media") {
                    shot(s,dev,L"triple-"+widen(p)+L"-"+std::to_wstring(dpi));++renders;
                }
            }
            t.showThird=false;s.apply();settle(s);
            check(s.satellite(true).w<.1f && s.satellite(false).w>8,"two mode");
            t.split=false;s.apply();settle(s);
            check(s.satellite(false).w<.1f && !s.spinVisible(),"one mode stops hidden spinner");
            t.showThird=t.split=true;t.priority="auto";s.apply();settle(s);
            for(auto key:{"other","bubble","center"}) {
                auto p=s.testPoint(key);
                s.testMouse(WM_LBUTTONDOWN,float(p.x),float(p.y));s.testMouse(WM_LBUTTONUP,float(p.x),float(p.y));
                settle(s);
                check(s.view_==View::Expanded && s.page_==(!strcmp(key,"other")?Page::Media:!strcmp(key,"bubble")?Page::Downloads:Page::Timer),"click dispatch per activity");
                s.testOpen(View::Compact);settle(s);
            }
            DownloadItem game;
            game.key=L"steam:42";game.name=L"Steam game";game.steam=true;game.bytes=1250u<<20;
            game.total=uint64_t(4096)<<20;game.perSecond=12*1048576;game.changedAt=GetTickCount64();
            s.downloadProgress(game);
            s.testOpen(View::Expanded,Page::Downloads);
            Notice n;n.id=4;n.title=L"Сообщение";n.app=L"Test";n.time=1;n.aumid=L"QA";
            s.testNotice(n);
            s.banners_.clear();
            auto d=browser;
            d.done=true;d.name=L"Образец, 1.txt";d.path=testData+L"\\Образец, 1.txt";d.key=L"item";
            s.downloadProgress(d);settle(s);
            check(s.transferCount()==3 && s.pages().size()==5 && !s.transferSummary().known(),"five tabs / mixed transfer sizes");
            const auto srect=s.shapeRect();
            auto clear=s.clearRect(srect,Page::Downloads);
            auto last=s.tabRect(srect,4);
            check(clear.w>0 && clear.x>last.right(),"fifth tab leaves Clear usable");
            for(int idx=0;idx<5;++idx) {
                auto h=s.hitAt(local(s.tabRect(srect,idx)));
                check(h.kind==Hit::Tab && h.index==idx,"all five tabs clickable");
            }
            shot(s,dev,L"transfers-"+std::to_wstring(dpi));++renders;
            allFour(s,dev,dpi);
            s.testActions_.clear();
            check(s.onKeyMsg(WM_KEYDOWN,VK_DOWN) && s.transferFocus_==s.transferAt(1)->rowId,"select second transfer");
            check(s.onKeyMsg(WM_KEYDOWN,VK_RETURN) && s.testActions_=="steam ","Enter on selected Steam row");
            check(s.onKeyMsg(WM_KEYDOWN,VK_DOWN) && s.transferFocus_==s.transferAt(2)->rowId,"select third transfer");
            check(s.onKeyMsg(WM_KEYDOWN,VK_RETURN) && s.testActions_=="steam reveal ","Enter on selected recent row");
            auto file=s.transferRow(srect,2);
            auto hit=s.hitAt(local(file));
            auto plus=s.hitAt({LONG(file.right()-s.px(20)),LONG(file.cy())});
            check(hit.kind==Hit::Transfer && plus.kind==Hit::SaveTransfer && plus.index==hit.index,"reveal and add separated");
            s.testActions_.clear();
            s.act(hit,{});s.act(plus,{});
            check(s.testActions_=="reveal addfile ","file actions");
            std::vector<MenuItem> choices;
            s.onMenu=[&](auto items,POINT){choices=std::move(items);};
            s.testMouse(WM_RBUTTONUP,file.cx()/s.scale(),(file.cy()+s.topGap())/s.scale());
            check(choices.size()==3,"right-click completed transfer");
            choices.back().action();
            check(s.finished_.empty() && fileExists(d.path),"removing history cannot delete original");
            s.downloadProgress(d);
            s.testActions_.clear();choices.front().action();
            check(s.testActions_.empty(),"a stale menu cannot open a new file");
            for(int i=0;i<65;++i) {
                d.key=std::to_wstring(i);d.path=testData+L"\\History"+d.key;d.name=L"Entry "+d.key;s.downloadProgress(d);
            }
            check(s.finished_.size()==12 && s.finished_.front().key==L"64","bounded recent completions");
            check(s.scrollTransfers(2000) && s.transferIndex_==11 && !s.scrollTransfers(1),"scroll end clamp");
            check(s.onKeyMsg(WM_KEYDOWN,VK_UP) && s.transferIndex_==10,"keyboard scroll");
            s.act({Hit::Clear},{});settle(s);
            check(s.finished_.empty() && s.transferCount()==2 && s.transferIndex_==0,"clear only completed files");
            s.downloadProgress(d);t.downloadHistory=false;s.resetDownloads(false);
            check(s.finished_.empty() && s.transferCount()==2,"history off removes past, active retained");
            t.steamDownloads=false;s.resetDownloads(false);
            check(s.transferCount()==1 && s.transferAt(0)->key==browser.key,"remove Steam selectively");
            t.downloadHistory=true;
            std::vector<DownloadItem> burst;
            for(int i=0;i<256;++i) {
                auto current=browser;
                current.key=std::to_wstring(i);
                current.changedAt=GetTickCount64();
                burst.push_back(current);
            }
            s.transferBatch(std::move(burst));
            check(s.downloads_.size()==64,"active transfer cap");
            s.testOpen(View::Expanded,Page::Shelf);
            s.tickDownloadTiles(.001);
            const auto* ptr=s.downloadsSeen_.data();
            for(int frame=0;frame<600;++frame) s.tickDownloadTiles(1./120);
            check(!s.transferTilesDirty_ && s.downloadsSeen_.data()==ptr,"no rebuild on 600 idle shelf frames");
            for(auto& a:s.downloads_) a.changedAt=0;
            check(s.pruneDownloads(),"expiry invalidates tile cache");
            s.tickDownloadTiles(.001);
            check(s.downloadGhosts_.size()<=12 && s.downloadsSeen_.empty(),"exit animations capped");
            s.resetDownloads();
            check(!s.transferCount() && !s.spinVisible() && s.textCache_.empty(),"session lock reset");
            s.testReset();s.testSetMedia({});
            bothOrders(s,dev,dpi);
            s.testReset();
            t.audioEvents=true;
            s.systemEvent({Source::Audio,IslandEvent::Changed,L"Наушники"});
            settle(s);
            if(dpi==100 || dpi==200) {shot(s,dev,L"device-"+std::to_wstring(dpi));++renders;}
            s.clearSystemEvents();
            s.shutdown();s.destroy();pump();
        }
        lang::force(originalEnglish?"en":"ru");
        t=old;
        std::printf("DUAL CLOCKS OK timer-first and watch-first, 4 activities, 6 tabs, rapid reversals, 6 DPI, independent pause/stop, expiry mid-click\n");
        std::printf("ISLAND ACTIVITIES OK 6 DPI, 24 priorities, both buttons, 5 tabs, 12 results, stable menus, %d GPU snapshots\n",renders);
        std::fflush(stdout);
    }
};
} // namespace tahoe
