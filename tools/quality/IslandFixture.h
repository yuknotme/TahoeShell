#pragma once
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
    static void run(Device& dev,Config& cfg) {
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
            t.audioEvents=true;
            s.systemEvent({Source::Audio,IslandEvent::Changed,L"Наушники"});
            settle(s);
            if(dpi==100 || dpi==200) {shot(s,dev,L"device-"+std::to_wstring(dpi));++renders;}
            s.clearSystemEvents();
            s.shutdown();s.destroy();pump();
        }
        lang::force(originalEnglish?"en":"ru");
        t=old;
        std::printf("ISLAND ACTIVITIES OK 6 DPI, 24 priorities, both buttons, 5 tabs, 12 results, stable menus, %d GPU snapshots\n",renders);
        std::fflush(stdout);
    }
};
} // namespace tahoe
