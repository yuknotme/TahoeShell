#pragma once
#include "platform/DisplayPlacement.h"
#include "platform/FileTags.h"
#include <filesystem>
namespace tahoe {
struct CommandTestPeer {
    using Op=spot::Op;
    using Step=spot::Step;
    using Plan=spot::Plan;
    static spot::Snapshot sample() {
        spot::Snapshot x;
        x.sound=x.brightness=x.timer=x.shelf=x.canMove=true;
        x.volume=52;x.light=72;x.unpinned=12;x.shelfToken=830;x.shelfName=L"Личное";
        x.windowToken=10;x.displayToken=2901;
        x.displays={L"Основной",L"Второй"};
        return x;
    }
    static void grammar() {
        using spot::parse;
        for(const auto& [text,expected]:std::vector<std::pair<std::wstring,Step>>{
                {L"  Громкость  \t35%  ",{Op::Volume,35}},{L"яркость −10",{Op::Brightness,-10,true}},
                {L"громкость + 10 процентов",{Op::Volume,10,true}},{L"яркость на 100",{Op::Brightness,100}},
                {L"фокус 1 ч 1 мин",{Op::Focus,3660}},{L"поставь таймер на 1 час 15 минут",{Op::Timer,4500}},
                {L"таймер 12 мин",{Op::Timer,720}},{L"timer 1:03",{Op::Timer,63}},{L"таймер 00:04:00",{Op::Timer,240}},
                {L"timer 4",{Op::Timer,240}},{L"таймер 1ч30м",{Op::Timer,5400}},
                {L"выключить через 30 мин",{Op::Power,1800}},{L"выключить компьютер через 1 час",{Op::Power,3600}},
                {L"shutdown in 24h",{Op::Power,86400}},{L"отменить выключение",{Op::CancelPower}},
                {L"таймер выключения",{Op::ShowPower}},{L"очистить полку",{Op::ClearShelf}},
                {L"перенести окно на 2 монитор",{Op::Move,2}},{L"окно на второй экран",{Op::Move,2}},
                {L"move window to display 2",{Op::Move,2}},{L"volume to 0%",{Op::Volume,0}},
                {L"start timer for 15 minutes",{Op::Timer,900}},{L"set brightness +10%",{Op::Brightness,10,true}},
                {L"секундомер",{Op::Watch}},{L"фокус выкл",{Op::Focus}},{L"mute",{Op::Mute}},{L"unmute",{Op::Unmute}}
            }) {
            const auto p=parse(text);
            if(p.op!=expected.op || p.steps!=std::vector<Step>{expected}) std::printf("input: %s\n",narrow(text).c_str());
            check(p.op==expected.op && p.steps==std::vector<Step>{expected} && spot::valid(expected),"bilingual command and exact parameters");
            check(!spot::describe(expected).empty(),"named operations are never empty");
        }
        for(auto text:{L"shutdown in 0",L"shutdown in 5",L"выключить через 1:00",L"выключить через -3мин",L"shutdown in 86401s",
                       L"выключить через 0 минут",L"выключи через 3 мс",L"shutdown in 1m + 3h",L"выключить через 10 мин и громкость 20%",
                       L"запомнить вечер = выключить через 1 ч",L"запомнить проект = очистить полку",L"запомнить .. = фокус 1 ч",
                       L"громкость 999999999%",L"brightness 110%",L"таймер 1:60",L"таймер 0 секунд",L"фокус 30 сек",
                       L"яркость 60 и яркость 70",L"перенести окно на 0 монитор",L"move window to display 65",
                       L"save workflow work = volume 5 and shutdown in 5m",L"запомнить работа = mute; unmute",
                       L"volume 15 and mute and timer 3 and focus 10 and brightness 80"}) {
            const auto plan=parse(text);
            if(plan.op!=Op::Invalid && plan.op!=Op::None) std::printf("unexpected: %s\n",narrow(text).c_str());
            check(plan.op==Op::Invalid || plan.op==Op::None,"out of bounds, ambiguous units, unsafe or duplicated recipe");
        }
        for(auto text:{L"telegram",L"video",L"latest",L"document.pdf",L"Set",L"фото",L"таймер",L"Громкость",L"Visual studio",
                       L"https://example.invalid/#работа",L"слово и ещё слово",L"volume.txt",L"фотография вчера",L"5+7*2"})
            check(parse(text).op==Op::None,"ordinary search stays a search");
        const auto p=parse(L"запомнить работа = фокус 25 мин и громкость 30%");
        check(p.op==Op::SaveRecipe && p.name==L"работа" && p.steps==std::vector<Step>{{Op::Focus,1500},{Op::Volume,30}},"save recipe grammar");
        check(parse(L"workflow work").op==Op::Recipe && parse(L"run workflow work").name==L"work" &&
              parse(L"удалить сценарий работа").op==Op::RemoveRecipe && parse(L"помодоро").steps.size()==2,"manage custom recipes");
        for(int n=-500;n<=500;++n) {
            auto plan=parse(L"volume "+std::to_wstring(n));
            check((plan.op==Op::Volume)==(n>=-100 && n<=100),"bounded percentage");
            auto q=parse(L"timer "+std::to_wstring(n)+L" s");
            check((q.op==Op::Timer)==(n>0),"bounded time");
            auto a=parse(L"перенести окно на "+std::to_wstring(n)+L" монитор");
            check((a.op==Op::Move)==(n>=1 && n<=64),"bounded screen");
        }
        for(int i=0;i<7000;++i) {
            const auto s=std::wstring(i%610,L'9')+std::to_wstring(i);
            const auto invalid=parse(L"shutdown in "+s+L" ms");
            check(invalid.op!=Op::Power,"unknown unit never produces shutdown");
        }
        spot::Countdown timer;
        check(!timer.start(0,999) && !timer.start(86401,0) && !timer.start(1,UINT64_MAX-998),"invalid power deadline rejected");
        check(timer.start(45,1500) && !timer.start(10,3000) && timer.remaining(3000)==43500 &&
              !timer.consume(46499) && timer.consume(46500) && !timer.consume(46501),"one-shot countdown and boundary");
        check(timer.start(1,200),"start new countdown");
        timer.cancel();check(!timer.consume(60000) && !timer.remaining(300),"cancelled power stays cancelled");
        auto x=sample();
        auto rel=parse(L"громкость +70");
        check(spot::review(rel,x).percent==100 && spot::review(parse(L"brightness -99"),x).percent==0,"relative preview clamps");
        auto stale=x;stale.volume=43;
        check(!spot::sameTargets(rel,x,stale),"changing sound invalidates relative preview");
        auto tasks=parse(L"фокус 25 минут и таймер 20 минут и перенести окно на второй монитор");
        check(tasks.op==Op::Recipe && spot::sameTargets(tasks,x,x),"full recipe preflight");
        stale=x;stale.displays.pop_back();
        check(!spot::sameTargets(tasks,x,stale),"do not run part of a recipe if screen missing");
        stale=x;stale.windowToken++;
        check(!spot::sameTargets(tasks,x,stale),"a reused handle cannot redirect an action");
        stale=x;stale.usingTimer=true;
        check(!spot::sameTargets(tasks,x,stale),"running timer protected");
        check(!spot::review(Plan{Op::Recipe,{{Op::Power,15}}},x).blocked.empty() &&
              !spot::review(Plan{Op::Watch,{{Op::ClearShelf}}},x).blocked.empty(),"single step action cannot be disguised");
        double result=0;
        check(SearchService::calculate(L"2 + 2 * 3",result) && result==8 &&
              !SearchService::calculate(std::wstring(513,L'1'),result) &&
              !SearchService::calculate(std::wstring(227,L'(')+L"2+3"+std::wstring(227,L')'),result) &&
              !SearchService::calculate(L"7/0",result),"calculator bounds and valid precedence");
    }
    static void usage() {
        SearchService isolated;
        SearchItem it;
        it.kind=SearchItem::Kind::App;
        auto key=[](int i){return L"fixture-app-"+std::to_wstring(i);};
        for(int i=0;i<450;++i) {
            it.target=key(i);isolated.noteLaunch(it);
        }
        for(int i=0;i<450;++i)
            check((isolated.usage(key(i))>0)==(i>=150),"recent selections retained even within one second");
        it.kind=SearchItem::Kind::Action;
        it.target=L"spot:private";isolated.noteLaunch(it);
        it.target=L"web:private";isolated.noteLaunch(it);
        it.kind=SearchItem::Kind::Calc;it.target=L"private-result";isolated.noteLaunch(it);
        isolated.stop();
        const auto raw=readFileUtf8(testData+L"\\spotlight-usage.json");
        const auto saved=Json::parse(raw);
        check(raw.find("private")==raw.npos && saved["items"].size()==300 &&
              saved["items"]["fixture-app-449"]["order"].num()==300 && saved["items"]["fixture-app-150"]["order"].num()==1,
              "last snapshot writes only the 300 recent launches, no queries or calculations");
    }
    static void geometry() {
        MonitorInfo home;
        home.rect={0,0,2560,1440};home.work={0,68,2560,1360};home.dpi=144;home.primary=true;
        for(auto layout:{RECT{-3840,-1200,0,960},RECT{-1080,-450,0,1470},RECT{2560,210,3840,930},
                       RECT{0,-2160,3840,0},RECT{-1024,0,0,600},RECT{0,1440,800,2040}}) {
            for(UINT dpi:{96,120,144,168,192,216,240,288,384}) {
                MonitorInfo dest;
                dest.rect=dest.work=layout;dest.dpi=dpi;dest.scale=dpi/96.f;
                dest.work.left+=17;dest.work.top+=std::lround(34*dest.scale);dest.work.bottom-=36;
                auto displays=placement::ordered({dest,home});
                check(displays[0].primary,"primary comes first");
                auto before=placement::identity(displays);
                ++displays[1].work.top;
                check(before!=placement::identity(displays),"display fingerprint catches changed workspace");
                auto [r,scale]=Spotlight::fitPanel(dest,dest.scale,844,601,.23f);
                RECT inside{};
                check(scale>0 && scale<=dest.scale && IntersectRect(&inside,&r,&dest.work) && EqualRect(&inside,&r),
                      "Spotlight stays within usable screen");
                for(int k=0;k<=100;++k) {
                    RECT w{15*k,5*k+68,1020+15*k,685+5*k};
                    auto at=placement::project(w,home,dest);
                    check(IntersectRect(&inside,&at,&dest.work) && EqualRect(&inside,&at),"projected frame within reserved area");
                    auto fixed=placement::project(w,home,dest,false);
                    check(fixed.left>=dest.work.left && fixed.top>=dest.work.top && fixed.right-fixed.left==1020 &&
                          fixed.bottom-fixed.top==617,"fixed-size controls keep dimensions and reachable title bar");
                    RECT normal=at;
                    OffsetRect(&normal,dest.rect.left-dest.work.left,dest.rect.top-dest.work.top);
                    auto restored=placementOnScreen(normal,dest.rect,dest.work,false);
                    check(EqualRect(&restored,&at),"workspace coordinates roundtrip, no top bar drift");
                }
            }
        }
    }
    static void dated(const std::wstring& file,int month,int day,int hour=12) {
        check(transferfixture::write(file,"unchanged test bytes"),"write private fixture");
        SYSTEMTIME local{},utc{};FILETIME stamp{};
        local.wYear=2024;local.wMonth=WORD(month);local.wDay=WORD(day);local.wHour=WORD(hour);
        auto f=CreateFileW(file.c_str(),FILE_WRITE_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,0,nullptr);
        check(f!=INVALID_HANDLE_VALUE && TzSpecificLocalTimeToSystemTimeEx(nullptr,&local,&utc) && SystemTimeToFileTime(&utc,&stamp)
            && SetFileTime(f,nullptr,nullptr,&stamp),"known local calendar day");
        CloseHandle(f);
    }
    static spot::QueryContext sandbox() {
        spot::QueryContext run;
        run.storage=testData+L"\\Spotlight-private";
        run.roots={run.storage+L"\\Downloads"};
        run.local.wYear=2024;run.local.wMonth=3;run.local.wDay=1;
        run.isolated=true;
        return run;
    }
    static void files() {
        using namespace filetags;
        using spot::parse;
        auto run=sandbox();
        const auto store=run.storage,base=run.roots.front(),sub=base+L"\\Vacation";
        check(std::filesystem::create_directories(sub),"dedicated local query sandbox");
        dated(base+L"\\Вчера.png",2,29,9);
        dated(base+L"\\Фото 2.JpG",2,29,18);
        dated(sub+L"\\Пляж.webp",2,29,21);
        dated(base+L"\\Сейчас.txt",3,1,0);
        dated(base+L"\\Вечер.PDF",3,1,23);
        dated(base+L"\\Archive.zip",2,24);
        dated(base+L"\\Old.zip",2,23);
        dated(base+L"\\Future.zip",3,2);
        dated(base+L"\\~$Draft.doc",3,1);
        dated(base+L"\\.cache.zip",3,1);
        dated(base+L"\\Temporary.crdownload",3,1);
        dated(base+L"\\File.jpg.part",3,1);
        dated(base+L"\\Hide.png",2,29);
        check(SetFileAttributesW((base+L"\\Hide.png").c_str(),FILE_ATTRIBUTE_HIDDEN),"test hidden image");
        run.roots.push_back(base);
        auto scan=[&](const wchar_t* q){
            auto plan=parse(q);
            check(plan.isSearch(),"explicit local query");
            auto result=spot::find(plan,run,[]{return false;});
            check(!result.limited && !result.unavailable,"limited tree returns complete results");
            return result.files;
        };
        auto found=scan(L"фото вчера");
        check(found.size()==3 && found[0].title==L"Пляж.webp" && found[1].title==L"Фото 2.JpG" &&
              found[2].title==L"Вчера.png" && found[0].subtitle.find(L"29.02.2024")!=std::wstring::npos,
              "leap day, recent order, hidden, nested, duplicate roots");
        found=scan(L"yesterday photos");
        check(found.size()==3 && scan(L"фото вчера пляж").size()==1 && scan(L"photos yesterday from downloads").size()==2,
              "English and Russian filters and directory isolation");
        found=scan(L"документы сегодня");
        check(found.size()==2 && found[0].title==L"Вечер.PDF" && found[1].title==L"Сейчас.txt","midnight and office drafts");
        found=scan(L"архивы за неделю");
        check(found.size()==1 && found[0].title==L"Archive.zip","7 calendar days exclude tomorrow and older archives");
        found=scan(L"последние загрузки");
        check(found.size()==7 && std::none_of(found.begin(),found.end(),[&](auto& f){return f.target.starts_with(sub);}),
              "flat Downloads exclude temporary, hidden, system and unfinished transfers");
        int visited=0;
        check(spot::find(parse(L"latest files"),run,[&]{return ++visited>4;}).files.empty() && visited==5,
              "cooperative cancellation cannot leak partial file results");
        auto original=base+L"\\Вчера.png",moved=base+L"\\Yesterday.png";
        const auto key=identity(original);
        Records rows;
        check(!key.empty() && read(store,rows) && rows.empty(),"tag store starts empty");
        check(update(store,original,7,rows) && update(store,original,0,rows) && mask(rows,original)==129 &&
              mask(rows,base)==0 && matching(L"ЖЕЛТЫЙ")==4 && matching(L"Раб")==128 && matching(L"grey")==64,"multi-tag mask and filters");
        check(scan(L"#work").size()==1 && scan(L"#раб").size()==1 && scan(L"тег красный").size()==1 && scan(L"#purple").empty(),"tag search bilingual");
        transferfixture::rename(original,moved);
        dated(original,2,29,9);
        check(identity(original)!=key && mask(rows,original)==0 && mask(rows,moved)==129 && scan(L"#work").empty(),
              "replacing file at same path cannot inherit a tag");
        check(follow(store,original,moved) && read(store,rows) && scan(L"#работа").front().target==moved &&
              readFileUtf8(moved)=="unchanged test bytes","renamed tag follows identity and leaves bytes alone");
        check(update(store,moved,0,rows) && mask(rows,moved)==128 && update(store,moved,-1,rows) && rows.empty(),"toggle and clear tags");
        check(update(store,sub,1,rows) && scan(L"#orange").size()==1 && scan(L"#orange").front().kind==SearchItem::Kind::Folder &&
              update(store,sub,-1,rows),"folders support tags");
        check(!update(store,sub,999,rows) && !update(store,sub,-2,rows) &&
              !local(L"\\\\example.invalid\\x\\y") && !local(L"C:\\x\\..\\y") && !local(L"C:\\x:y") && !local(L"relative.jpg"),
              "unsupported names, network paths and tag ids rejected before use");
        auto broken=store+L"\\Broken";
        check(CreateDirectoryW(broken.c_str(),nullptr) && transferfixture::write(broken+L"\\file-tags.json","{no-json") &&
              !update(broken,moved,7,rows) && readFileUtf8(broken+L"\\file-tags.json")=="{no-json","invalid tag store stays intact");
        const std::string forged=R"({"version":1,"items":[{"name":"work","steps":[{"op":"power","value":60,"relative":false}]}]})";
        std::vector<spot::Recipe> saved;
        check(transferfixture::write(broken+L"\\spotlight-workflows.json",forged) && !spot::loadRecipes(broken,saved) && saved.empty(),
              "forged recipe fails closed");
        std::vector<spot::Recipe> recipes{{L"work",{{Op::Focus,1500},{Op::Volume,-5,true}}}};
        check(spot::writeRecipes(store,recipes) && spot::loadRecipes(store,saved) && saved.size()==1 &&
              saved[0].name==recipes[0].name && saved[0].steps==recipes[0].steps,"workflow roundtrip");
        recipes.push_back(recipes.front());
        check(!spot::writeRecipes(store,recipes) && !spot::writeRecipes(store,{{L"work",{{Op::Power,10}}}}) &&
              spot::loadRecipes(store,saved) && saved.size()==1 && spot::writeRecipes(store,{}),"reject duplicate and dangerous workflow");
        for(int i=0;i<80;++i) dated(sub+L"\\Music "+std::to_wstring(i)+L".mp3",2,28,1+i%22);
        found=scan(L"музыка за неделю");
        check(found.size()==40 && found.front().title!=found.back().title,"bounded top-40");
    }
    static void settle(Spotlight& s) {
        for(int i=0;i<120;++i) s.tick(1./60.);
    }
    static void shot(Spotlight& s,Device& dev,const std::wstring& name) {
        bool done=false;
        const auto output=testData+L"\\"+name+L".png";
        s.requestSnapshot(output,[&]{done=true;});
        for(int i=0;!done && i<60;++i) {s.render();dev.flushCommit();if(!done) Sleep(3);}
        check(done && fileExists(output) && !dev.lost,"real Spotlight rendering");
    }
    static void ui(Device& dev,Config& cfg) {
        GlassRenderer glass;
        check(glass.init(dev,L""),"spotlight shader");
        auto sink=CreateWindowExW(0,L"STATIC",L"Test sink",0,0,0,0,0,HWND_MESSAGE,nullptr,GetModuleHandleW(nullptr),nullptr);
        check(sink!=nullptr,"private message sink");
        Spotlight s;
        s.init({&dev,&cfg,&glass,[]{}});
        s.testMode_=true;
        s.dismissOnOutsideClick=s.takesFocus=s.activateOnShow=false;
        s.notify_=sink;
        s.fixture_=sandbox();
        auto x=sample();
        std::vector<Plan> calls;
        std::vector<MenuItem> menu,tags;
        std::wstring preview,shelf,revealed,feedback;
        s.context=[&]{return x;};
        s.perform=[&](const Plan& plan,const auto&){calls.push_back(plan);return true;};
        s.feedback=[&](std::wstring text){feedback=std::move(text);};
        s.onMenu=[&](auto items,POINT anchor,const MonitorInfo& monitor){
            check(anchor.x<GetSystemMetrics(SM_XVIRTUALSCREEN) && monitor.scale>=1.f,"private menu coordinate on left display");
            menu=std::move(items);
        };
        s.locationHandler_=[&](const std::wstring& path){revealed=path;};
        s.onPreview=[&](const std::wstring& path){preview=path;};
        s.onShelf=[&](const std::wstring& path){shelf=path;};
        auto wait=[&](auto condition,const char* reason) {
            transferfixture::until([&]{pump();s.toolsReady();return condition();},reason);
        };
        s.startTools(s.fixture_.storage);
        wait([&]{return !s.loading_;},"load workflows");
        check(!s.protectedStorage_ && s.recipes_.empty(),"writable workflow storage");
        MonitorInfo m;
        const LONG left=GetSystemMetrics(SM_XVIRTUALSCREEN)-8500;
        auto show=[&]{
            if(s.isOpen())s.hide(false);
            s.query_.clear();
            s.toggle(m,nullptr);settle(s);
            check(s.isOpen() && s.windowRect().right<GetSystemMetrics(SM_XVIRTUALSCREEN) && !s.recent_,
                  "offscreen test window cannot load user documents");
        };
        auto press=[&](UINT msg,float px,float py){s.testMouse(msg,px/s.scale(),py/s.scale());};
        auto click=[&](RectF r) {press(WM_LBUTTONDOWN,r.cx(),r.cy());press(WM_LBUTTONUP,r.cx(),r.cy());};
        const auto& t=cfg.theme().spotlight;
        auto row=[&](int index) {
            const auto r=s.panelRect(1);
            return RectF{r.x+s.pt(70),r.y+s.resultsTop()+index*s.pt(t.rowHeight)-s.scroll_.value(),s.pt(260),s.pt(t.rowHeight)};
        };
        auto single=[&]{
            check(s.results_.size()==1 && s.offers_.contains(s.results_[0].target),"one executable row");
            return s.offers_.at(s.results_[0].target);
        };
        for(int dpi:{100,125,150,175,200,250,100}) {
            m.rect=m.work={left,-870,left+(dpi==175?1280:3840),dpi==175?-150:1290};
            m.work.top+=45;m.work.bottom-=25;m.scale=dpi*.01f;m.dpi=UINT(m.scale*96);
            const auto label=std::to_wstring(dpi);
            lang::force(dpi==125 || dpi==200?"en":"ru");
            show();
            check(s.contentRect().left>=m.work.left && s.contentRect().right<=m.work.right && s.contentRect().bottom<=m.work.bottom &&
                  s.contentRect().top>=m.work.top && s.monitor_.scale==m.scale && s.scale()<=cfg.scaleFor(m.scale)+.001f,"panel fits mixed displays");
            s.testType(L"команды");settle(s);
            check(s.results_.size()>=11 && s.sel_==0 && s.scroll_.value()==0 && s.rowAt({LONG(row(0).cx()),LONG(row(0).cy())})==0,
                  "command list is scrollable from row zero");
            for(auto& result:s.results_) {
                const auto& value=s.offers_.at(result.target);
                const auto plan=spot::parse(value.text);
                check(!value.text.empty() && plan.op!=Op::None && plan.op!=Op::Invalid,"translated help samples are usable input");
            }
            if(dpi==100 || dpi==175 || dpi==200) shot(s,dev,L"commands-"+label);
            s.keyDown(VK_UP,0);settle(s);
            check(s.sel_==int(s.results_.size())-1 && row(s.sel_).bottom()<=s.panelRect(1).bottom()+1,
                  "wrapping up reveals last row at every scale");
            s.keyDown(VK_DOWN,0);settle(s);
            check(s.sel_==0 && s.scroll_.value()<1,"wrapping down returns to title");
            calls.clear();click(row(0));settle(s);
            check(calls.empty() && single().percent==35,"help only fills in a template");
            if(dpi==100 || dpi==175 || dpi==200) shot(s,dev,L"level-"+label);
            press(WM_LBUTTONUP,row(0).cx(),row(0).cy());
            check(calls.empty(),"mouse-up without matching down does not launch");
            press(WM_LBUTTONDOWN,row(0).cx(),row(0).cy());
            s.setQuery(L"громкость 72%");
            press(WM_LBUTTONUP,row(0).cx(),row(0).cy());
            check(calls.empty(),"changed row between down and up cannot execute");
            click(row(0));
            check(!s.isOpen() && calls.size()==1 && calls[0].steps[0]==Step{Op::Volume,72},"matching mouse pair performs displayed step once");
            show();calls.clear();
            x.usingTimer=true;s.setQuery(L"помодоро");s.onKeyMsg(WM_CHAR,13);
            check(single().disabled && s.isOpen() && calls.empty(),"blocked compound recipe does not run its first step");
            x.usingTimer=false;s.setQuery(L"таймер 12 мин");
            check(!single().disabled,"available timer");
            s.onKeyMsg(WM_CHAR,13);
            check(!s.isOpen() && calls.size()==1 && calls.front().steps[0].amount==720,"timer forwards exact seconds to recorder");
            show();calls.clear();
            s.setQuery(L"перенести окно на 2 монитор");
            x.displayToken++;s.launch(0);
            check(calls.empty() && s.isOpen(),"screen hotplug invalidates old target");
            x.canMove=false;s.launch(0);check(calls.empty() && single().disabled,"gone window invalidates offer");
            x.canMove=true;
            s.setQuery(L"очистить полку");settle(s);
            check(single().confirm && !single().disabled,"unlocked shelf asks for confirmation");
            s.onKeyMsg(WM_CHAR,10);s.onKeyMsg(WM_CHAR,13);s.onKeyMsg(WM_CHAR,13);settle(s);
            check(!s.confirm_.empty() && s.toolsBusy() && calls.empty(),"repeated Enter never confirms");
            if(dpi==100 || dpi==200) shot(s,dev,L"confirm-"+label);
            s.onKeyMsg(WM_CHAR,27);
            check(s.confirm_.empty() && s.query_==L"очистить полку" && calls.empty(),"Esc cancels only confirmation");
            click(row(0));x.shelfToken++;s.onKeyMsg(WM_CHAR,10);
            check(calls.empty() && s.confirm_.empty() && s.isOpen(),"shelf changed during confirmation");
            click(row(0));
            auto ok=s.confirmButton(s.panelRect(1),0);
            press(WM_LBUTTONDOWN,ok.cx(),ok.cy());press(WM_LBUTTONUP,row(0).cx(),row(0).cy());
            check(calls.empty(),"drag out cancels confirm");
            click(ok);
            check(calls.size()==1 && calls[0].op==Op::ClearShelf && !s.isOpen(),"explicit click records exact operation only");
            calls.clear();show();
            s.setQuery(L"выключить через 30 мин");s.launch(0);s.onKeyMsg(WM_CHAR,10);
            check(calls.size()==1 && calls[0].op==Op::Power && calls[0].steps.front().amount==1800 && !s.isOpen(),
                  "fake power handler only after confirmation");
            x.powerLeft=27000;calls.clear();show();
            check(single().plan.op==Op::CancelPower,"re-open immediately offers cancellation");
            const auto status=s.results_.front().title;
            x.powerLeft=19000;s.onTimer(Spotlight::kPowerStatusTimer);
            check(!s.results_.empty() && s.results_.front().title!=status,"live remaining time updates without selecting a new row");
            s.launch(0);
            check(calls.size()==1 && calls.front().op==Op::CancelPower,"cancellation is one click");
            x.powerLeft=0;calls.clear();show();
            s.setQuery(L"громкость 35%");settle(s);
            auto line=s.levelTrack(s.panelRect(1),0);
            press(WM_LBUTTONDOWN,line.cx(),line.cy());press(WM_MOUSEMOVE,line.right(),line.cy());
            check(s.dragLevel_==100 && calls.empty(),"live meter changes preview only");
            press(WM_LBUTTONUP,line.right(),line.cy()+s.pt(60));
            check(s.dragLevel_==-1 && calls.empty(),"outside release cancels drag");
            press(WM_LBUTTONDOWN,line.cx(),line.cy());s.onCaptureLost();
            press(WM_LBUTTONUP,line.cx(),line.cy());
            check(calls.empty(),"capture loss cancels drag");
            press(WM_LBUTTONDOWN,line.right(),line.cy());
            press(WM_LBUTTONUP,line.x,line.cy());
            check(calls.size()==1 && calls.front().steps.front()==Step{Op::Volume,0},"release sends one absolute value");
            show();calls.clear();s.setQuery(L"яркость 90%");settle(s);
            press(WM_LBUTTONDOWN,line.x,line.cy());press(WM_LBUTTONUP,line.right(),line.cy());
            check(calls.size()==1 && calls.front().steps.front()==Step{Op::Brightness,100},"brightness slider range across DPI");
            show();calls.clear();
        }
        lang::force("ru");
        s.setMode(Spotlight::Mode::Actions);settle(s);
        check(s.cells_.size()>=2 && s.cells_[0].item.target.starts_with(L"spot:"),"action browser discovers commands");
        s.beginQuickEdit(0);check(s.quickEditCell_==-1,"a template is not a global shortcut");
        s.openCell(0);settle(s);
        check(s.mode_==Spotlight::Mode::Search && s.results_.size()>=11 && calls.empty(),"template enters search without performing a command");
        s.setQuery(L"сценарии");settle(s);shot(s,dev,L"workflow-100");
        s.launch(0);
        check(single().plan.op==Op::SaveRecipe && !single().disabled,"save recipe example");
        s.onKeyMsg(WM_CHAR,13);
        wait([&]{return !s.toolsBusy();},"committed workflow state");
        check(!s.isOpen() && s.recipes_.size()==1 && s.recipes_.front().name==L"работа" && !feedback.empty(),"workflow persisted with feedback");
        show();s.setQuery(L"запомнить работа = таймер 3 мин");s.launch(0);
        check(single().disabled && s.isOpen() && calls.empty(),"no replacement by mistake");
        s.setQuery(L"сценарий раб");
        check(single().plan.steps.size()==2,"unique prefix finds saved task");
        s.launch(0);check(!s.isOpen() && calls.size()==1 && calls[0].steps==s.recipes_.front().steps,"stored recipe and ordered actions");
        calls.clear();show();
        s.setQuery(L"удалить сценарий работа");s.launch(0);s.onKeyMsg(WM_CHAR,10);
        wait([&]{return !s.toolsBusy();},"recipe deletion completes");
        check(s.recipes_.empty() && !s.isOpen(),"explicitly deleted workflow");
        show();
        for(int i=1;i<=80;++i) {
            SearchItem it;
            it.kind=SearchItem::Kind::Calc;it.symbol="plus.forwardslash.minus";it.target=std::to_wstring(i);
            it.title=L"= "+it.target;it.subtitle=std::to_wstring(i-1)+L" + 1";it.score=1000;
            s.results_={it};s.sel_=0;
            check(s.keyDown('C',TextEdit::kCtrl),"Ctrl+C only records selected result");
            s.trackMath(it);
            check(s.mathHistory_.size()==std::min<unsigned>(i,spot::maxHistory),"bounded and deduplicated selected history");
        }
        s.keyDown('H',TextEdit::kCtrl);s.onKeyMsg(WM_CHAR,8);settle(s);
        check(s.query_==L"история вычислений" && s.results_.front().target==L"80" && s.results_.size()==21,
              "Ctrl+H keeps complete token and selected history in order");
        shot(s,dev,L"history-100");
        s.keyDown(VK_UP,0);s.onKeyMsg(WM_CHAR,13);s.onKeyMsg(WM_CHAR,10);
        check(s.mathHistory_.empty() && s.isOpen() && single().disabled,"confirm clearing only calculator history");
        for(int i=0;i<500;++i) {
            s.setQuery(i%2?L"музыка за неделю":L"фото вчера");
            s.setQuery(L"громкость 22");
            check(single().percent==22,"query replacement while local scan in flight");
        }
        s.setQuery(L"фото вчера");
        wait([&]{return !s.localQueries_.busy();},"latest local query delivered");
        check(s.results_.size()==4 && s.files_.size()==4 && s.results_.front().title==L"Пляж.webp","latest generation wins");
        settle(s);shot(s,dev,L"recent-100");
        auto path=s.results_.front().target;
        auto r=row(0);
        press(WM_RBUTTONDOWN,r.cx(),r.cy());press(WM_RBUTTONUP,r.cx(),r.cy());
        const auto savedIsland=cfg.islandForTest();
        cfg.islandForTest().enabled=false;
        s.showItemMenu(0);
        check(menu.size()==7 && menu[5].shortcut==L"F3" && menu.back().populateAsync && !s.keyDown('S',TextEdit::kCtrl) && shelf.empty(),
              "hidden island removes shelf command without losing functional file actions");
        cfg.islandForTest().shelf=cfg.islandForTest().enabled=true;
        menu.clear();
        press(WM_RBUTTONDOWN,r.cx(),r.cy());press(WM_RBUTTONUP,r.cx(),r.cy());
        check(menu.size()==8 && menu[5].shortcut==L"F3" && menu[6].shortcut==L"Ctrl+S" && menu[7].populateAsync,"expanded file action menu");
        menu[1].action();check(revealed==path,"reveal action preserved");
        menu.back().populateAsync([&](auto result){tags=std::move(result);});
        wait([&]{return !s.toolsBusy();},"load tag values asynchronously");
        check(tags.size()==std::size(filetags::palette)+2 && !tags[7].checked && !tags.back().enabled,"menu offers nine tags");
        tags[7].action();wait([&]{return !s.toolsBusy();},"tag write");
        s.setQuery(L"#работа");
        wait([&]{return !s.localQueries_.busy();},"tag result");
        check(s.results_.size()==1 && s.results_[0].target==path,"find tag after click");
        settle(s);shot(s,dev,L"tag-100");
        s.showItemMenu(0);tags.clear();
        menu.back().populateAsync([&](auto result){tags=std::move(result);});
        wait([&]{return !s.toolsBusy();},"reread tag");
        check(tags.size()==11 && tags[7].checked && tags.back().enabled,"tag check mark and active clear");
        s.keyDown(VK_F3,0);
        check(!s.isOpen() && preview==path,"F3 sends selected path to Quick Look");
        show();s.setQuery(L"#работа");
        wait([&]{return !s.localQueries_.busy();},"tag reopened");
        settle(s);preview.clear();click(s.previewButton(s.panelRect(1),0));
        check(!s.isOpen() && preview==path,"preview pill really previews");
        show();s.setQuery(L"#работа");
        wait([&]{return !s.localQueries_.busy();},"tag result for shelf");
        s.keyDown('S',TextEdit::kCtrl);
        check(!s.isOpen() && shelf==path,"Ctrl+S hands one path to shelf");
        show();s.setQuery(L"фото вчера");s.setMode(Spotlight::Mode::Actions);
        wait([&]{return !s.localQueries_.busy();},"mode switch aborts file result");
        check(!s.cancel_ && s.results_.empty(),"switching mode clears local generation");
        s.setMode(Spotlight::Mode::Search);
        s.setQuery(L"таймер 12 мин");s.setMode(Spotlight::Mode::Actions);settle(s);
        check(!s.cells_.empty(),"parameterized command link in actions browser");
        s.openCell(0);check(single().plan.op==Op::Timer && calls.empty(),"typed action returns to review first");
        s.setQuery(L"музыка за неделю");
        SearchItem item;item.kind=SearchItem::Kind::Calc;item.target=L"5";item.subtitle=L"2+3";
        s.trackMath(item);s.hide(false);s.clearPrivate();s.toolsReady();
        check(s.mathHistory_.empty() && s.query_.empty() && s.results_.empty() && s.offers_.empty() && s.edit_.empty() &&
              s.cells_.empty() && !s.cancel_ && !s.recent_ && s.iconCache_.empty(),"lock scrubs history, file results and UI state");
        cfg.islandForTest()=savedIsland;
        s.hide(false);s.stopTools();s.destroy();DestroyWindow(sink);pump();
    }
    static void run(Device& dev,Config& cfg) {
        const auto base=countChecks;
        const bool en=lang::en();
        lang::force("ru");design().init(&dev,&cfg);
        grammar();usage();geometry();files();ui(dev,cfg);
        lang::force(en?"en":"ru");
        std::printf("PASS %d Spotlight commands, files, tags, private history and mixed displays\n",countChecks-base);
    }
};
} // namespace tahoe
