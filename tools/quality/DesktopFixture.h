#pragma once
#include "ui/DesktopBoard.h"
#include "platform/LocalPreview.h"
#include "platform/ShellFileDrag.h"
#include "render/Snapshot.h"
namespace tahoe {
struct DesktopTestPeer {
    using W=board::Widget;
    using O=board::Options;
    using K=board::Kind;
    using B=DesktopBoard;
    using A=B::Action;
    using H=B::Host;
    using F=board::File;
    using Weather=board::Weather;
    static bool encloses(RECT a,RECT b) {
        return a.left<=b.left && a.top<=b.top && a.right>=b.right && a.bottom>=b.bottom && !IsRectEmpty(&b);
    }
    static void layout() {
        int grids=0;
        O o;o.widgets=true;o.enabled.fill(true);
        for(auto size:{SIZE{640,480},SIZE{1366,768},SIZE{1280,720},SIZE{1920,1080},SIZE{900,1440},SIZE{3840,2160},
                       SIZE{1024,768},SIZE{5120,1440},SIZE{1080,1920}})
        for(auto dpi:{1.f,1.25f,1.5f,1.75f,2.f,2.5f,3.f}) for(auto scale:{.83f,1.f,1.22f})
        for(int mask=0;mask<64;++mask) for(int state=0;state<4;++state) {
            auto m=MissionTestPeer::monitor(-5400,-380,size.cx,size.cy,dpi);
            o.size=scale;o.right=state&1;o.stacks=state&2;
            for(size_t i=0;i<board::count;++i) o.slots[i]={m.device,.85,.32,bool(mask&(1<<i))};
            auto zone=board::usable(m,dpi,o.stacks,o.right,6);
            auto list=board::place({m},o);
            ++grids;
            check(list.size()==board::count,"board every widget fits even on conflicting stored positions");
            bool fits=true;
            RECT overlap{};
            int types=0;
            for(size_t i=0;i<list.size();++i) {
                auto& a=list[i];
                types|=1<<int(a.type);
                fits&=a.screen==0 && encloses(zone.widgets,a.bounds) && a.scale>0 && !IntersectRect(&overlap,&a.bounds,&zone.rail);
                for(size_t j=0;j<i;++j) fits&=!IntersectRect(&overlap,&a.bounds,&list[j].bounds);
            }
            check(fits && types==63,"board safe work area, no widgets or stacks overlap");
            bool clear=true;
            for(bool expanded:{true,false}) {
                auto g=board::arrange(expanded?zone.safe:zone.rail,zone.scale,mask*3,state,expanded);
                clear&=g.page>=0 && g.page<g.pages && g.capacity>0 && g.capacity<=60 && g.start+int(g.cells.size())<=mask*3;
                std::vector<RectF> boxes{g.back,g.openFolder,g.caption,g.previous,g.next,g.settings,g.mode};
                boxes.insert(boxes.end(),g.cells.begin(),g.cells.end());
                for(size_t i=0;i<boxes.size();++i) {
                    auto a=boxes[i];
                    if(a.w==0) continue;
                    clear&=a.w>0 && a.h>0 && a.x>=g.panel.x-.1f && a.y>=g.panel.y-.1f &&
                           a.right()<=g.panel.right()+.1f && a.bottom()<=g.panel.bottom()+.1f;
                    for(size_t j=0;j<i;++j) {
                        auto b=boxes[j];
                        if(b.w>0 && a.x<b.right()-.1f && a.right()>b.x+.1f && a.y<b.bottom()-.1f && a.bottom()>b.y+.1f) clear=false;
                    }
                }
            }
            check(clear,"board stack grid and controls fit every configuration");
        }
        auto left=MissionTestPeer::monitor(-1080,-60,1080,1920,2),right=MissionTestPeer::monitor(0,0,1920,1080,1);
        right.primary=true;
        o.slots[0]=board::pin(left,{-421,209},true);
        Json j=Json::object();j.set("layout",o.layout());
        for(auto id:board::ids) j.set(id,Json(true));
        j.set("widgets",Json(true));auto restored=O::parse(Json::parse(j.dump()));
        check(restored.slots[0].screen==left.device && std::abs(restored.slots[0].x-o.slots[0].x)<.0001 &&
              restored.slots[0].wide,"board positions round-trip");
        auto tiles=board::place({right,left},restored);
        auto clock=[](auto& x){return x.type==W::Clock;};
        check(tiles.size()==6 && std::find_if(tiles.begin(),tiles.end(),clock)->screen==1 &&
              board::destination({right,left},{-649,23})==1,"board remapped by device, not enumeration order");
        tiles=board::place({right},restored);
        check(tiles.size()==6 && std::find_if(tiles.begin(),tiles.end(),clock)->screen==0,"board unplugged display fallback");
        tiles=board::place({left,right},restored);
        check(tiles.size()==6 && std::find_if(tiles.begin(),tiles.end(),clock)->screen==0,"board reconnected display");
        auto bad=O::parse(Json::parse(R"({"widgets":1,"stacks":"yes","layout":[{"screen":"x","x":4,"y":-1}],"city":"bad & URL","forecast":"yes"})"));
        check(!bad.anyWidgets() && !bad.stacks && !bad.useWeather() && bad.slots[0].screen.empty(),"board config fails closed");
        SYSTEMTIME leap{2024,2,4,29},march{2024,3,5,1};
        check(board::dayNumber(march)==board::dayNumber(leap)+1 && board::dayNumber(march)%7==4,"board leap day and calendar Monday origin");
        check(board::sky(0).top==board::sky(24).top && board::sky(0).light==0 && board::sky(12).light==1 &&
              board::sky(6).horizon!=board::sky(12).horizon,"board day cycle");
        std::printf("DESKTOP LAYOUT OK %d grids, 9 resolutions, 7 scales, all 64 combinations, unplug and reorder\n",grids);
        std::fflush(stdout);
    }
    static void forecastTest() {
        constexpr auto place=R"({"results":[{"latitude":55.75,"longitude":37.62,"name":"Москва"}]})";
        constexpr auto current=R"({"current":{"temperature_2m":-3.74,"weather_code":71,"is_day":1}})";
        std::atomic<bool> canceled=false;
        int calls=0;
        auto mock=[&](const wchar_t* host,const std::wstring& path)->std::string {
            ++calls;
            if(calls==1) {
                check(std::wstring(host)==L"geocoding-api.open-meteo.com" && path.ends_with(L"%D0%9C%D0%BE%D1%81%D0%BA%D0%B2%D0%B0") &&
                      path.find(L"language=ru")!=path.npos,"board UTF-8 city encoded");
                return place;
            }
            check(calls==2 && std::wstring(host)==L"api.open-meteo.com" && path.starts_with(L"/v1/forecast?latitude=55.7500&longitude=37.6200&") &&
                  path.find(L"temperature_2m,weather_code,is_day")!=path.npos,"board fixed provider and units");
            return current;
        };
        const auto weather=board::fetchWeather(L"Москва",false,canceled,mock);
        check(weather.state==Weather::Ready && weather.code==71 && weather.temperature==-4 && weather.day &&
              weather.city==L"Москва" && board::condition(weather.code)==L"Снег","board weather decode");
        for(auto name:{L"",L"https://example.invalid",L"abc\r\nInjected",L"abc#name",L"123",L"London&count=3"})
            check(board::fetchWeather(name,true,canceled,mock).state==Weather::Unavailable && calls==2,"board rejects injected city");
        for(std::string result:{"{}",R"({"results":[]})",R"({"results":[{"latitude":111,"longitude":7,"name":"Example"}]})",
            R"({"error":true})","<html>",""}) {
            auto value=board::fetchWeather(L"Paris",true,canceled,[&](auto,auto){return result;});
            check(value.state!=Weather::Ready,"board invalid city response");
        }
        for(std::string result:{"{}",R"({"current":{"temperature_2m":1000,"weather_code":1,"is_day":1}})",
            R"({"current":{"temperature_2m":0,"weather_code":22,"is_day":1}})",
            R"({"current":{"temperature_2m":"hot","weather_code":1,"is_day":1}})",""}) {
            int n=0;
            check(board::fetchWeather(L"Boston",true,canceled,[&](auto,auto){return ++n==1?std::string(place):result;}).state==Weather::Unavailable,
                  "board ignores malformed or interrupted forecast");
        }
        check(board::fetchWeather(L"Porto",true,canceled,[](auto,auto){return std::string(66000,' ');}).state==Weather::Unavailable,"board body limit");
        int n=0;
        check(board::fetchWeather(L"Porto",true,canceled,[&](auto,auto){++n;canceled=true;return std::string(place);}).state==Weather::Unavailable && n==1,
              "board canceled after first response");
        board::Job<int> job;
        for(int i=0;i<65;++i) {
            check(job.start([](auto& stop){for(int i=0;i<500 && !stop;++i) Sleep(1);return 6;}) &&
                  !job.start([](auto&){return 42;}),"board one job per channel");
            job.cancel();
            auto t=Clock::now();
            while(job.pending() && ms(t)<1500) {check(!job.take(),"board discard stale response");Sleep(1);}
            check(!job.pending(),"board canceled job released");
        }
        std::printf("DESKTOP WEATHER OK fixed hosts, city encoding, errors, cancellation, no live network\n");std::fflush(stdout);
    }
    static void settle(B& b) {
        auto done=[&] {
            for(auto& h:b.hosts_) if(!b.obscured(*h) && (h->dirty || !h->shown || !h->buffer.hwnd())) return false;
            return true;
        };
        for(int n=0;n<42;++n) {b.service();pump();if(done()) break;Sleep(4);}
        check(done() && !b.env_.dev->lost,"board DComp surfaces ready");
    }
    static void shot(B& b,int screen,const std::wstring& name) {
        settle(b);
        auto& dev=*b.env_.dev;
        auto& m=b.monitors_[screen];
        auto r=m.rect;
        auto d=dev.d2d.Get();
        ComPtr<ID2D1Bitmap1> target;
        auto props=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED));
        check(SUCCEEDED(d->CreateBitmap({UINT(r.right-r.left),UINT(r.bottom-r.top)},nullptr,0,props,&target)),"board screenshot canvas");
        d->SetTarget(target.Get());d->BeginDraw();d->SetTransform(D2D1::Matrix3x2F::Identity());
        d->Clear(D2D1::ColorF(0x2b3240));
        for(auto it=b.hosts_.rbegin();it!=b.hosts_.rend();++it) {
            auto& p=**it;
            if(p.display!=screen || !p.shown) continue;
            RECT actual{};
            check(GetWindowRect(p.window,&actual) && actual.right<GetSystemMetrics(SM_XVIRTUALSCREEN)-250 &&
                  (GetWindowLongW(p.window,GWL_EXSTYLE)&WS_EX_NOACTIVATE) && !b.obscured(p),"board offscreen only");
            ComPtr<IDXGISurface> s;ComPtr<ID2D1Bitmap1> content;
            auto props2=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED));
            check(p.buffer.d2dTarget() && SUCCEEDED(p.buffer.d2dTarget()->GetSurface(&s)) &&
                SUCCEEDED(d->CreateBitmapFromDxgiSurface(s.Get(),&props2,&content)),"board sample actual DComp pixels");
            d->DrawBitmap(content.Get(),D2D1::RectF(float(p.rect.left-r.left),float(p.rect.top-r.top),float(p.rect.right-r.left),float(p.rect.bottom-r.top)));
        }
        auto hr=d->EndDraw();
        d->SetTarget(nullptr);
        ComPtr<IDXGISurface> s;ComPtr<ID3D11Texture2D> tex;
        check(SUCCEEDED(hr) && SUCCEEDED(target->GetSurface(&s)) && SUCCEEDED(s.As(&tex)) &&
              saveTexturePng(dev,tex.Get(),testData+L"\\"+name+L".png"),"board composed visible pixels");
    }
    static H& host(B& b,W type) {
        for(auto& h:b.hosts_) if(h->widget==type) return *h;
        check(false,"board host not found");return *b.hosts_.front();
    }
    static POINT center(H& p,RectF r) {return {p.rect.left+std::lround(r.cx()),p.rect.top+std::lround(r.cy())};}
    static void click(B& b,H& h,POINT s) {
        b.pointer(h,WM_LBUTTONDOWN,s);b.pointer(h,WM_LBUTTONUP,s);settle(b);
    }
    static void sky(Device& dev,Config& cfg,UINT w,UINT h,int minute) {
        B b;b.test_=true;
        B::Env env;env.dev=&dev;env.cfg=&cfg;
        b.init(env);
        b.options_.wall="sky";b.minute_=minute;
        H temp;temp.rect={0,0,LONG(w),LONG(h)};
        temp.layout=board::arrange({4000,0,4700,700},1,0,0,false);
        b.draw(temp,dev.d2d.Get());
    }
    static void photos(B& b,H& p) {
        auto& dev=*b.env_.dev;
        auto d=dev.d2d.Get();
        auto source=b.files_;
        check(!b.env_.icons && p.expanded==K::Photos && !p.layout.cells.empty(),"board ready for preview fixture");
        auto old=b.minute_;
        auto before=b.files_;
        const int filled=int(p.layout.cells.size());
        for(int i=0;i<filled;++i) {
            // Generate the sample set through the production renderer, in different
            // aspect ratios. The viewport keeps all desktop UI outside this texture.
            const UINT w=(i%5==1?180:320),h=(i%4==1?230:190);
            auto props=D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
                D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED));
            ComPtr<ID2D1Bitmap1> target;
            check(SUCCEEDED(d->CreateBitmap({w,h},nullptr,0,props,&target)),"board example photo target");
            H tile;tile.rect={0,0,LONG(w),LONG(h)};
            tile.layout=board::arrange({4000,0,4700,700},1,0,0,false);
            b.minute_=(i*217+326)%1440;
            d->SetTarget(target.Get());d->BeginDraw();d->SetTransform(D2D1::Matrix3x2F::Identity());b.draw(tile,d);
            const auto hr=d->EndDraw();d->SetTarget(nullptr);
            ComPtr<IDXGISurface> s;ComPtr<ID3D11Texture2D> tex;
            auto id=b.group(p)->items[i];
            const auto path=testData+L"\\"+source[id].name;
            check(SUCCEEDED(hr) && SUCCEEDED(target->GetSurface(&s)) && SUCCEEDED(s.As(&tex)) &&
                saveTexturePng(dev,tex.Get(),path),"board safe test photo");
            source[id].local=true;source[id].path=path;
        }
        b.minute_=old;
        HWND window=specimen(80,80);
        IconLoader icons;icons.start(window,{});b.env_.icons=&icons;
        b.accept({board::Folder::Ready,source});settle(b);
        auto wait=[&] {
            return transferfixture::until([&]{
                icons.deliver([&](uint64_t id,IconImage img){check(b.iconReady(id,img),"board receives only visible icon ids");});
                for(auto& [path,im]:p.icons) if(im.request) return false;
                return true;
            },"board local photo cells settled");
        };
        wait();
        int nonSquare=0;
        check(p.icons.size()==filled,"board visible photos only");
        for(auto& [path,im]:p.icons) {
            check(im.pixels && im.photo,"board thumbnail decoded");
            const auto size=im.pixels->GetPixelSize();
            if(size.width!=size.height) ++nonSquare;
        }
        check(nonSquare>0,"board shell thumbnails keep image proportions");
        b.pointer(p,WM_MOUSEMOVE,center(p,p.layout.cells[0]));shot(b,0,L"desktop-stack");
        const auto path=b.entry(p,0)->path;
        int drags=0;
        b.env_.drag=[&](const std::wstring& src) {
            check(path==src && !b.press_.window,"board stable source path after drag threshold");
            ++drags;
            check(filedrag::copy(src,[&](HWND,IDataObject* data,IDropSource*,DWORD mask,DWORD* effect)->HRESULT {
                FORMATETC want{CF_HDROP,nullptr,DVASPECT_CONTENT,-1,TYMED_HGLOBAL};
                STGMEDIUM result{};
                check(data && mask==DROPEFFECT_COPY && SUCCEEDED(data->GetData(&want,&result)),"board shell drag, copy only");
                HDROP h=static_cast<HDROP>(result.hGlobal);
                auto len=DragQueryFileW(h,0,nullptr,0);
                std::wstring actual(len+1,0);
                check(DragQueryFileW(h,0xffffffff,nullptr,0)==1 && DragQueryFileW(h,0,actual.data(),len+1)==len,
                    "board single drag file");
                actual.resize(len);ReleaseStgMedium(&result);
                check(actual==path,"board native shell data contains the exact fixture");
                *effect=DROPEFFECT_COPY;
                return DRAGDROP_S_DROP;
            }),"board accepted test drop");
        };
        auto thumb=center(p,p.layout.cells[0]);
        b.pointer(p,WM_LBUTTONDOWN,thumb);
        b.pointer(p,WM_MOUSEMOVE,{thumb.x+2,thumb.y});
        check(!drags && b.press_.window,"board drag threshold");
        b.pointer(p,WM_MOUSEMOVE,{thumb.x+16,thumb.y});
        b.pointer(p,WM_LBUTTONUP,thumb);
        check(drags==1 && p.selected.empty() && fileExists(path),"board drag ends without click and preserves original");
        b.env_.drag={};
        ComPtr<ID2D1Bitmap1> original=p.icons.at(path).pixels;
        ++source[b.group(p)->items[0]].write;
        b.accept({board::Folder::Ready,source});
        check(p.icons.at(path).request && !p.icons.at(path).pixels,"board stale preview dropped on changed stamp");
        wait();check(p.icons.at(path).pixels && p.icons.at(path).pixels.Get()!=original.Get(),"board refreshed preview delivered");
        auto hidden=source;hidden[b.group(p)->items[0]].local=false;
        b.accept({board::Folder::Ready,hidden});
        check(!p.icons.contains(path),"board suppressed offline preview");
        for(int i=0;i<18;++i) {
            b.changePage(p,1);b.changePage(p,-1);
        }
        b.accept({board::Folder::Ready,before});
        check(p.icons.empty(),"board discarded invisible page");
        b.env_.icons=nullptr;
        icons.stop();DestroyWindow(window);
        std::printf("DESKTOP PREVIEWS OK %d / %d rectangular, cache refresh, offline, 36 page transitions\n",nonSquare,filled);
        std::fflush(stdout);
    }
    static void ordering(B& b) {
        // Only our offscreen windows. No enumeration of the real desktop.
        auto r=b.monitors_[0].rect;
        auto cover=specimen(100,100);
        auto anchor=specimen(100,100);
        SetWindowPos(cover,nullptr,r.left-40,r.top-40,r.right-r.left+80,r.bottom-r.top+80,SWP_NOACTIVATE|SWP_NOZORDER);
        DwmFlush();b.desk_=anchor;b.testForeground_=nullptr;
        settle(b);
        auto inOrder=[&] {
            auto hwnd=GetWindow(anchor,GW_HWNDPREV);
            for(auto it=b.hosts_.rbegin();it!=b.hosts_.rend();++it) if((*it)->shown) {
                if(hwnd!=(*it)->window || (GetWindowLongW(hwnd,GWL_EXSTYLE)&WS_EX_TOPMOST)) return false;
                hwnd=GetWindow(hwnd,GW_HWNDPREV);
            }
            return hwnd==cover;
        };
        check(inOrder(),"board immediately above owned desktop anchor and below ordinary windows");
        b.testForeground_=cover;
        b.service();
        check(b.panel(0)->shown && !b.obscured(*b.panel(1)) && b.obscured(*b.panel(0)),"board grace period for covered stack");
        for(auto& h:b.hosts_) if(h->covered) h->covered=GetTickCount64()-8000;
        b.service();
        for(auto& h:b.hosts_) check(h->display==0 ? !h->shown && !h->buffer.hwnd() : h->shown && h->buffer.hwnd(),"board releases only hidden display");
        b.testForeground_=nullptr;settle(b);
        check(inOrder() && b.panel(0)->buffer.hwnd(),"board wakes in correct z order after cover");
        b.desk_=nullptr;DestroyWindow(cover);DestroyWindow(anchor);
    }
    static void run(Device& dev,Config& cfg) {
        int start=countChecks;
        lang::force("ru");design().init(&dev,&cfg);
        layout();forecastTest();
        auto x=GetSystemMetrics(SM_XVIRTUALSCREEN)-9900;
        auto left=MissionTestPeer::monitor(x,-400,1024,1536,1.75f);
        auto main=MissionTestPeer::monitor(x+1024,0,1440,900,1);main.primary=true;
        std::vector<MonitorInfo> monitors{main,left};
        B b;b.test_=true;
        auto& o=const_cast<O&>(cfg.theme().board);
        const auto saved=o;o={};
        int opens=0,folders=0,previews=0,reveal=0,added=0;
        std::wstring opened;
        std::string key;
        Json value;
        std::vector<MenuItem> menu;
        B::Env env;
        env.dev=&dev;env.cfg=&cfg;
        env.save=[&](const std::string& name,Json v){key=name;value=std::move(v);};
        env.menu=[&](std::vector<MenuItem> items,POINT){menu=std::move(items);};
        env.file=[&](const F& f,bool select) {opened=f.path;if(select) ++reveal;else ++opens;};
        env.openFolder=[&]{++folders;};
        env.preview=[&](auto name){++previews;opened=name;};
        env.shelf=[&](auto name){++added;opened=name;};
        b.init(env);
        b.configure(monitors);
        check(!b.running_ && b.hosts_.empty() && !b.delay_ && !b.subscription_ && !b.scan_.pending() && !b.forecast_.pending(),
              "board zero inactive costs");
        o.stacks=true;o.widgets=true;o.wall="sky";o.look="color";o.enabled.fill(true);
        o.forecast=true;o.city=L"Санкт-Петербург";
        o.slots[size_t(W::Media)].wide=true;
        b.configure(monitors);
        check(b.hosts_.size()==6 && !b.ready_ && !b.panel(0) && b.options_.useWeather(),"board waits for full Explorer result");
        b.accept({board::Folder::Hidden,{}});
        check(b.hosts_.size()==6 && !b.ready_,"board keep Explorer visibility");
        b.accept({board::Folder::TooLarge,{}});
        check(!b.ready_ && !b.panel(0),"board fail open on truncated or incomplete enumeration");
        auto data=[&](int hour) {
            b.local_={2024,2,4,29,WORD(hour),42,0,0};
            b.weather_={Weather::Ready,L"Санкт-Петербург",-7,71,true};
            b.media_.has=true;b.media_.playing=true;b.media_.canNext=b.media_.canPrevious=true;
            b.media_.title=L"Вечерняя прогулка по городу";b.media_.artist=L"Подкаст · Выпуск 12";
            b.load_.cpu=.234f;b.load_.ram=.624f;b.load_.battery=true;b.load_.percent=83;
            for(auto& h:b.hosts_) h->dirty=true;
        };
        data(6);b.service();
        std::vector<F> files;
        auto add=[&](std::wstring name,int screen,int days) {
            F entry;
            entry.name=name;entry.path=L"Q:\\Fixture\\"+name;entry.screen=screen;
            entry.write=ULONGLONG(5000-files.size());entry.day=b.day_-days;
            files.push_back(std::move(entry));
        };
        for(int i=0;i<105;++i) add((i%3?L"Снимок экрана ":L"Цветы у озера ")+std::to_wstring(i+1)+L".png",0,i%42);
        add(L"Наброски",0,0);files.back().folder=true;
        add(L"Программа.lnk",0,1);files.back().link=true;
        add(L"Лекция 4.mp4",0,3);add(L"Файлы.zip",0,6);add(L"Годовой отчёт.pdf",0,9);
        add(L"Презентация.pptx",1,30);add(L"Архив.zip",1,32);
        add(L"Обложка.JPG",1,1);add(L"Фотография.jpeg",1,8);
        add(L"Этот компьютер",1,0);files.back().special=true;
        check(board::kind(files.front(),false,b.day_)==K::Photos && board::kind(files.back(),true,b.day_)==K::Places,
              "board type folding and virtual objects");
        const auto input=files;
        b.accept({board::Folder::Ready,files});settle(b);
        auto& p=*b.panel(0);
        check(b.hosts_.size()==8 && b.ready_ && p.groups.size()==6 && b.panel(1)->groups.size()==4 && b.files_==input,"board per display groups");
        check(!b.scan_.pending() && !b.forecast_.pending() && !b.subscription_,"board only injected data");
        check(!preview::fixedDisk(LR"(\\server\image.png)") && !preview::fixedDisk(L"C:dir") &&
              !preview::fixedDisk(LR"(\\?\UNC\server\x)") && preview::fixedDisk(testData),"board excludes network paths");
        for(auto attr:{FILE_ATTRIBUTE_REPARSE_POINT,FILE_ATTRIBUTE_OFFLINE,FILE_ATTRIBUTE_RECALL_ON_OPEN,FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS})
            check(!preview::present(attr|FILE_ATTRIBUTE_ARCHIVE),"board excludes unhydrated previews");
        ordering(b);
        shot(b,0,L"desktop-bay");
        auto index=std::find_if(p.groups.begin(),p.groups.end(),[](auto& g){return g.type==K::Photos;})-p.groups.begin();
        check(index<int(p.layout.cells.size()),"board image stack on first page");
        auto point=center(p,p.layout.cells[index]);
        click(b,p,point);
        check(p.expanded==K::Photos && p.layout.pages>1 && b.group(p)->items.size()==105,"board expand stack");
        for(auto& h:b.hosts_) if(!h->board() && h->display==0)
            check(!h->buffer.hwnd() && !h->shown,"board widgets released behind open stack");
        photos(b,p);
        auto file=center(p,p.layout.cells.front());
        click(b,p,file);
        check(opens==0 && !p.selected.empty(),"board no accidental one-click launch");
        click(b,p,file);
        check(opens==1 && opened==files.front().path,"board double click");
        auto& theme=const_cast<Theme&>(cfg.theme());
        const bool shelfWas=theme.island.shelf,islandWas=theme.island.enabled;
        theme.island.shelf=theme.island.enabled=true;
        b.pointer(p,WM_RBUTTONUP,file);
        auto invoke=[&](const std::wstring& title) {
            auto it=std::find_if(menu.begin(),menu.end(),[&](auto& m){return m.title==title;});
            check(it!=menu.end() && it->action,"board context item");it->action();
        };
        invoke(L"Быстрый просмотр");invoke(L"Показать в Проводнике");
        check(previews==1 && reveal==1 && opened==files.front().path,"board preview and reveal exact paths");
        invoke(L"Добавить на полку");
        check(added==1 && opened==files.front().path,"board shelf exact item");
        theme.island.shelf=false;b.pointer(p,WM_RBUTTONUP,file);
        check(std::none_of(menu.begin(),menu.end(),[](auto& item){return item.title==L"Добавить на полку";}),"board shelf disabled");
        theme.island.shelf=shelfWas;theme.island.enabled=islandWas;
        b.pointer(p,WM_MOUSEWHEEL,file,-40);check(p.page==0,"board sub-tick");
        b.pointer(p,WM_MOUSEWHEEL,file,-80);check(p.page==1,"board wheel precision");
        click(b,p,center(p,p.layout.openFolder));check(folders==1,"board open desktop");
        click(b,p,center(p,p.layout.back));check(!p.expanded && b.files_==input,"board collapse without changing file list");
        auto& first=host(b,W::Clock);
        POINT src{(first.rect.left+first.rect.right)/2,(first.rect.top+first.rect.bottom)/2};
        POINT dst{x+270,270};
        b.pointer(first,WM_LBUTTONDOWN,src);b.pointer(first,WM_MOUSELEAVE,{first.rect.left,first.rect.top});
        check(!b.press_.drag,"board mouse leave does not start drag");
        b.pointer(first,WM_MOUSEMOVE,dst);
        check(b.press_.drag,"board starts movement");
        b.pointer(first,WM_LBUTTONUP,dst);
        check(!b.press_.window && key=="theme.board.layout" && value[size_t(0)]["screen"].str()==narrow(left.device),"board drag to second screen saved");
        key.clear();b.pointer(first,WM_RBUTTONUP,src);
        invoke(L"Сделать широким");
        check(key=="theme.board.layout" && value[size_t(0)]["wide"].boolean(),"board change width");
        auto& calendar=host(b,W::Calendar);
        check(calendar.targets.size()==2,"board calendar controls");
        click(b,calendar,center(calendar,calendar.targets[1].second));check(calendar.month==1,"board next month");
        click(b,calendar,{calendar.rect.left+16,calendar.rect.bottom-21});check(calendar.month==0,"board calendar today");
        b.pointer(first,WM_LBUTTONDOWN,src);b.pointer(first,WM_MOUSEMOVE,dst);b.cancel();check(!b.press_.window,"board lost capture");
        o.locked=true;o.groupDates=true;o.look="light";
        for(auto& z:o.slots) z.wide=true;
        b.configure(monitors);data(13);settle(b);
        check(b.panel(0)->groups.size()==5 && b.panel(0)->groups[0].type==K::Today,"board date groups");
        key.clear();auto& locked=host(b,W::Clock);
        src={(locked.rect.left+locked.rect.right)/2,(locked.rect.top+locked.rect.bottom)/2};
        b.pointer(locked,WM_LBUTTONDOWN,src);b.pointer(locked,WM_MOUSEMOVE,dst);b.pointer(locked,WM_LBUTTONUP,dst);
        check(key.empty() && !b.press_.window,"board lock prevents movement");
        shot(b,0,L"desktop-noon");
        auto pressFile=[&]() {
            auto& root=*b.panel(0);
            click(b,root,center(root,root.layout.cells.front()));
            auto point=center(root,root.layout.cells.front());b.pointer(root,WM_LBUTTONDOWN,point);
            auto replaced=files;replaced[0].name=L"Changed";replaced[0].path=L"Q:\\Fixture\\Changed";
            b.accept({board::Folder::Ready,replaced});
            b.pointer(root,WM_LBUTTONUP,point);
            check(root.selected.empty() && opens==1,"board no stale release across update");
        };
        pressFile();
        auto& panel=*b.panel(0);
        auto fake=b.entry(panel,0)->path;
        panel.icons[fake].request=615;
        IconImage picture;picture.width=36;picture.height=20;picture.pixels.resize(36*20*4,224);
        check(b.iconReady(615,picture) && panel.icons.at(fake).pixels && !b.iconReady(615,picture),"board Direct2D non-square icon exactly once");
        panel.icons[fake].request=616;picture.pixels.resize(1);panel.icons[fake].pixels.Reset();
        check(b.iconReady(616,picture) && !panel.icons.at(fake).pixels,"board truncated icon rejected");
        o.locked=false; o.look="dark";o.groupDates=false;o.size=.83f;
        for(auto& z:o.slots) z={left.device,.8,.4,false};
        o.slots[size_t(W::Media)].wide=true;
        lang::force("en");
        b.configure(monitors);data(23);b.weather_={Weather::Unavailable};b.media_={};b.load_.battery=false;b.load_.plugged=true;b.load_.percent=255;
        shot(b,1,L"desktop-night");lang::force("ru");
        o.stacks=false;o.forecast=false;o.city.clear();
        b.configure(monitors);data(9);settle(b);
        check(!b.panel(0) && b.files_.empty() && b.hosts_.size()==6 && !b.options_.useWeather(),"board widgets independent of stacks");
        for(auto& h:b.hosts_) {
            const auto r=h->rect;
            check(!h->board() && h->buffer.width()==UINT(r.right-r.left) && h->buffer.height()==UINT(r.bottom-r.top),
                  "board small surfaces exactly widget size");
        }
        o.widgets=false;b.configure(monitors);
        check(b.hosts_.empty() && b.files_.empty() && !b.running_ && !b.press_.window,"board disabled restores native desktop");
        auto resources=[&] {
            dev.flushCommit();dev.ctx->Flush();DwmFlush();pump();
            DWORD h=0;GetProcessHandleCount(GetCurrentProcess(),&h);
            return std::array<DWORD,3>{h,GetGuiResources(GetCurrentProcess(),GR_GDIOBJECTS),GetGuiResources(GetCurrentProcess(),GR_USEROBJECTS)};
        };
        auto before=resources();
        auto compactScreen=MissionTestPeer::monitor(x,0,780,540,1.25f);
        for(int cycle=0;cycle<20;++cycle) {
            o.widgets=true;o.stacks=true;b.configure({compactScreen});data(8+cycle%12);b.accept({board::Folder::Ready,files});settle(b);
            check(b.hosts_.size()==7 && !b.subscription_,"board rapid reopen");
            if(cycle%2) b.stop();else b.configure({compactScreen},true);
            check(!b.running_ && b.hosts_.empty() && b.files_.empty() && b.options_.city.empty() &&
                !b.delay_ && !b.press_.window && !b.ready_ && !b.subscription_,"board session lock and memory pressure teardown");
            if(cycle==4) before=resources();
        }
        auto after=resources();
        check(after[0]<=before[0]+20 && after[1]<=before[1]+2 && after[2]<=before[2]+2,"board handle stability");
        o=saved;
        std::printf("DESKTOP OK %d checks, six widgets, media/status, real DComp, synthetic folders and mixed screens, 20 resets, resources %lu/%lu/%lu -> %lu/%lu/%lu\n",
            countChecks-start,before[0],before[1],before[2],after[0],after[1],after[2]);std::fflush(stdout);
    }
};
} // namespace tahoe
