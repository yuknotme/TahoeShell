#pragma once
#include "platform/Zip.h"
#include "platform/WebpWriter.h"
#include <shlobj.h>
#include <filesystem>

namespace tahoe {
struct ShelfTestPeer {
    using Mode=shelfops::Mode;
    using Hit=Island::Hit;
    static ComPtr<IDataObject> object() {
        ComPtr<IDataObject> value;
        check(SUCCEEDED(SHCreateDataObject(nullptr,0,nullptr,nullptr,IID_PPV_ARGS(&value))),"local data object");
        return value;
    }
    static void put(IDataObject* obj,CLIPFORMAT format,const void* p,size_t size) {
        FORMATETC fmt{format,nullptr,DVASPECT_CONTENT,-1,TYMED_HGLOBAL};
        STGMEDIUM store{};
        store.tymed=TYMED_HGLOBAL;
        store.hGlobal=GlobalAlloc(GMEM_MOVEABLE|GMEM_ZEROINIT,size);
        auto mem=GlobalLock(store.hGlobal);
        check(mem!=nullptr,"test data allocated");
        memcpy(mem,p,size);
        GlobalUnlock(store.hGlobal);
        check(SUCCEEDED(obj->SetData(&fmt,&store,TRUE)),"OLE payload without using clipboard");
    }
    static ComPtr<IDataObject> text(const std::wstring& str) {
        auto o=object();
        put(o.Get(),CF_UNICODETEXT,str.c_str(),(str.size()+1)*sizeof(wchar_t));
        return o;
    }
    static ComPtr<IDataObject> image() {
        const std::string html="<a href='https://www.pinterest.com/pin/123/'><img src='https://i.pinimg.com/736x/fixture.png'></a>";
        auto o=text(L"https://www.pinterest.com/pin/123/");
        put(o.Get(),CLIPFORMAT(RegisterClipboardFormatW(L"HTML Format")),html.c_str(),html.size()+1);
        check(shelfimage::read(o.Get()).url==L"https://i.pinimg.com/736x/fixture.png","image wins over wrapping pin URL");
        // Keep the end-to-end OLE test strictly offline, even on a host with no image decoder.
        o=text(L"https://www.pinterest.com/pin/123/");
        BITMAPINFOHEADER header{sizeof(BITMAPINFOHEADER),128,96,1,32,BI_RGB,128*96*4};
        std::vector<uint8_t> dib(sizeof(header)+header.biSizeImage);
        memcpy(dib.data(),&header,sizeof(header));
        for(int y=0;y<96;++y) for(int x=0;x<128;++x) {
            auto p=dib.data()+sizeof(header)+4*(y*128+x);
            p[0]=uint8_t(123+x);p[1]=uint8_t(100+y);p[2]=uint8_t(220-y);p[3]=255;
        }
        put(o.Get(),CF_DIB,dib.data(),dib.size());
        auto result=shelfimage::read(o.Get());
        check(result.url.empty() && result.note.empty() && result.bytes.size()>dib.size(),"offline DIB beats page text");
        return o;
    }
    static void press(Island& s) {
        s.banners_.clear();s.showShelfDrop();
        IslandActivityPeer::settle(s);
        check(s.page_==Island::Page::Shelf && s.view_==Island::View::Expanded,"shelf visible");
    }
    static void awaitDrop(Island& s) {
        transferfixture::until([&]{pump();return !s.imageImporter_.busy();},"posted import applied");
        pump();
    }
    static void gesture() {
        for(UINT dpi:{96u,120u,144u,168u,192u,240u}) {
            const auto step=LONG(44*dpi/96);
            const DWORD start=0xffffff00;
            const POINT base{-1250,-230};
            shelf::Shake g;
            for(bool vertical:{false,true}) {
                g.begin(base,start,dpi);
                for(int i=0;i<4;++i) {
                    const LONG dist=i%2?0:step;
                    check(g.update({base.x+(vertical?0:dist),base.y+(vertical?dist:0)},start+85*(i+1))==(i==3),"one shake incl tick wrap");
                }
                check(!g.update(base,start+450),"cannot retrigger until next drag");
            }
            g.begin(base,0,dpi);
            for(int i=0;i<900;++i) check(!g.update({base.x+i,base.y+i%4},i*8),"normal drag never opens shelf");
            g.begin(base,0,dpi);
            for(int i=0;i<900;++i) check(!g.update({base.x+i%2,base.y-i%3},i*4),"no jitter trigger");
            for(int i=0;i<10;++i) check(!g.update({base.x+i%2*step,base.y},i*512),"slow drag does not trigger");
            RECT work{-2560,-640,-640,400};
            for(LONG x:{work.left,work.left+1,work.right-1,work.right-340})
                for(LONG y:{work.top,work.bottom-1,work.top+400}) {
                    auto r=shelf::nearCursor({x,y},work,float(dpi)/96);
                    check(r.left>=work.left && r.top>=work.top && r.right<=work.right && r.bottom<=work.bottom &&
                          r.right>r.left && r.bottom>r.top,"shelf stays on negative-coordinate monitor");
                }
        }
        check(shelf::life("hour")==3600 && shelf::life("day")==86400 && shelf::life("week")==604800 && !shelf::life("invalid"),"opt-in lifetimes");
        check(!shelf::expired(12,60,71,false) && shelf::expired(12,60,72,false) &&
              !shelf::expired(12,60,96,true) && !shelf::expired(12,60,1,false),"expiry boundary, pin and clock rollback");
    }
    static bool write(const std::wstring& file,const std::vector<uint8_t>& bytes) {
        return transferfixture::write(file,std::string(reinterpret_cast<const char*>(bytes.data()),bytes.size()));
    }
    static void encode(const std::wstring& dir) {
        unsigned seed=914113;
        unsigned count=0;
        for(auto [w,h]:{std::pair{1,1},std::pair{1,17},std::pair{259,1},std::pair{35,47},std::pair{532,319}}) {
            std::vector<uint8_t> raw(size_t(w)*h*4);
            for(int mode=0;mode<5;++mode) {
                for(int y=0;y<h;++y) for(int x=0;x<w;++x) for(int c=0;c<4;++c) {
                    seed=1664525*seed+1013904223;
                    raw[(y*w+x)*4+c]=uint8_t(!mode?0:mode==1?255:mode==2?x+y*c:mode==3 && c==3?255:seed>>24);
                }
                auto bytes=shelfops::writeWebp(w,h,raw);
                check(bytes.size()>20 && memcmp(bytes.data(),"RIFF",4)==0 && memcmp(bytes.data()+8,"WEBPVP8L",8)==0,"lossless WebP container");
                auto file=dir+L"\\raw-"+std::to_wstring(w)+L"-"+std::to_wstring(h)+L"-"+std::to_wstring(mode);
                check(write(file+L".webp",bytes) && write(file+L".bgra",raw),"reference raster and WebP saved");
                ++count;
            }
        }
        check(shelfops::writeWebp(0,1,{}).empty() && shelfops::writeWebp(1,1,{}).empty() &&
              shelfops::writeWebp(16385,1,{}).empty(),"invalid WebP dimensions refused");
        std::printf("WEBP OK %u lossless files and BGRA references\n",count);std::fflush(stdout);
    }
    static void exports(const std::wstring& dir,const std::wstring& photo,const std::wstring& path) {
        const auto outDir=dir+L"\\Export";
        std::filesystem::create_directories(outDir);
        shelfops::Exported out;
        const auto dest=outDir+L"\\Список.txt";
        check(transferfixture::write(dest,"Stay"),"collision fixture");
        auto sub=dir+L"\\Nested";
        std::filesystem::create_directories(sub);
        check(transferfixture::write(sub+L"\\Sub.txt","Child"),"child fixture");
        shelfops::run(out,{path,sub},outDir,false);
        check(out.completed==2 && readFileUtf8(dest)=="Stay" && readFileUtf8(outDir+L"\\Nested\\Sub.txt")=="Child","recursive copy preserves existing target");
        size_t files=0;
        for(const auto& e:std::filesystem::directory_iterator(outDir)) if(!e.is_directory() && readFileUtf8(e.path().wstring())=="Safe") ++files;
        check(files==1 && readFileUtf8(path)=="Safe","renamed source copied exactly");
        out.mode=Mode::Zip;
        shelfops::run(out,{path,sub},outDir,false);
        check(out.completed==2 && out.written.size()==1,"ZIP created");
        const auto first=out.written[0];
        zip::Reader r;
        std::wstring why;
        check(r.open(first,why),"read ZIP after export");
        bool hasPath=false,hasChild=false;
        for(auto& e:r.items()) if(!e.dir) {
            std::vector<uint8_t> b;
            check(r.read(e,b,10240,why),"extract private ZIP in memory");
            const std::string contents(b.begin(),b.end());
            hasPath|=contents=="Safe";hasChild|=contents=="Child";
        }
        check(hasPath && hasChild,"ZIP exact data");
        shelfops::run(out,{path,sub},outDir,false);
        check(out.completed==2 && out.written.size()==1 && out.written.front()!=first && fileExists(first),"ZIP unique collision handling");
        const auto duplicate=sub+L"\\Список.txt";
        check(transferfixture::write(duplicate,"Different"),"same-name second directory");
        shelfops::run(out,{path,duplicate},outDir,false);
        zip::Reader withDuplicates;
        check(out.completed==2 && out.written.size()==1 && withDuplicates.open(out.written[0],why) &&
              withDuplicates.items().size()==2 && withDuplicates.items()[1].name==narrow(L"Список (2).txt"),"both archive names distinguished");
        zip::Progress progress;
        progress.requireNew=true;
        check(!zip::create(dest,{path},progress,why) && readFileUtf8(dest)=="Stay","late collision never truncates user file");
        auto abandoned=outDir+L"\\Cancelled.zip";
        progress.cancelled=[&]{return fileExists(abandoned);};
        check(!zip::create(abandoned,{path},progress,why) && !fileExists(abandoned),"aborted archive removed by handle");
        for(auto mode:{Mode::Png,Mode::Jpeg,Mode::Webp}) {
            out.mode=mode;
            shelfops::run(out,{photo,path},outDir,false);
            check(out.completed==1 && out.requested==2 && out.written.size()==1,"convert valid image only");
            const auto result=out.written.front();
            check(fileExists(result) && result.ends_with(mode==Mode::Png?L".png":mode==Mode::Jpeg?L".jpg":L".webp"),"output extension");
            shelfops::run(out,{photo},outDir,false);
            check(out.completed==1 && out.written.front()!=result && fileExists(result),"convert preserved older picture");
        }
        shelfops::run(out,{photo},L"",false);
        check(!out.completed && out.written.empty(),"no implicit destination");
        std::vector<std::wstring> oversized(201,path);
        shelfops::run(out,oversized,outDir,false);
        check(!out.completed && out.written.empty(),"limit bulk export");
        check(fileExists(photo) && readFileUtf8(path)=="Safe","no source modified");
    }
    static void pad(Device& dev,Island& s,MonitorInfo monitor,const std::wstring& root) {
        const auto data=text(L"Рабочая заметка");
        IconLoader icons;
        icons.start(s.edge_,{});s.svc_.icons=&icons;
        int photo=0;
        while(photo<s.testShelfCount() && (s.shelf_[photo].note || s.shelf_[photo].imageId.empty())) ++photo;
        check(photo<s.testShelfCount(),"photo tile");
        s.requestIcon(s.shelf_[photo]);
        transferfixture::until([&]{
            icons.deliver([&](uint64_t id,IconImage img){s.iconReady(id,img);});
            s.requestIcon(s.shelf_[photo]);return s.shelf_[photo].icon.Get()!=nullptr;
        },"real image thumbnail on shelf");
        s.shelfScroll_=s.shelfMaxScroll();
        float baseline=0,firstScroll=0;
        for(int dpi:{100,125,150,175,200,100,250}) {
            monitor.scale=dpi*.01f;monitor.dpi=UINT(96*monitor.scale);
            s.setMonitor(monitor);
            press(s);
            const auto r=s.shapeRect();
            const auto width=s.clearRect(r,Island::Page::Shelf).w/s.px(1);
            const auto scroll=s.shelfScroll_/s.px(1);
            if(!baseline) {baseline=width;firstScroll=scroll;}
            check(width>48 && std::abs(baseline-width)<2.f,"text measured again on DPI switch");
            check(firstScroll>0 && std::abs(scroll-firstScroll)<2.f,"scroll keeps its place across monitors");
            for(int i=0;i<4;++i) {
                const auto box=s.boardRect(r,i);
                auto action=s.hitAt({LONG(box.cx()),LONG(box.cy())});
                check(box.y>=s.tileAt(r,0).bottom()-1 && box.bottom()<r.bottom(),"shelf controls do not overlap tiles");
                check(action==(i<3?Hit{Hit::Board,i}:Hit{Hit::ShelfMore,0}),"every board hit from layout");
            }
            if(dpi==100 || dpi==200) IslandActivityPeer::shot(s,dev,L"boards-"+std::to_wstring(dpi));
            s.openShelfPad({monitor.work.left+80,monitor.work.bottom-2},monitor);
            auto& pad=s.shelfPad_;
            auto target=s.testPadTarget();
            check(target && pad.isOpen(),"drop pad registered");
            auto rPad=pad.contentRect();
            check(rPad.bottom<=monitor.work.bottom && rPad.left>=monitor.work.left && rPad.right<=monitor.work.right,"visible pad clamped to screen");
            auto point=[&](unsigned pos) {
                auto box=pad.segment(pos);
                POINT local{rPad.left+LONG(box.cx()),rPad.top+LONG(box.cy())};
                check(pad.at(local)==pos,"pad matches board visual");
                return POINTL{local.x,local.y};
            };
            DWORD effect=DROPEFFECT_MOVE;
            target->DragEnter(data.Get(),MK_LBUTTON,point(0),&effect);
            check(effect==DROPEFFECT_NONE && !s.padOver_,"pad never moves source");
            effect=DROPEFFECT_COPY|DROPEFFECT_MOVE;
            target->DragEnter(data.Get(),MK_LBUTTON,point(0),&effect);
            check(effect==DROPEFFECT_COPY && s.padOver_,"pad accepts copy");
            target->DragOver(MK_LBUTTON,point(1),&effect);
            target->DragOver(MK_LBUTTON,point(2),&effect);
            for(int i=0;i<90;++i) s.shelfPadTick(1./60.);
            if(dpi==100 || dpi==200) {
                bool done=false;
                auto file=testData+L"\\pad-"+std::to_wstring(dpi)+L".png";
                pad.requestSnapshot(file,[&]{done=true;});
                for(int i=0;!done && i<100;++i) {s.renderShelfPad();dev.flushCommit();if(!done) Sleep(3);}
                check(done && fileExists(file) && !dev.lost,"GPU shelf pad snapshot");
            }
            if(dpi==250) {
                auto after=s.board(2).size()+1;
                target->Drop(data.Get(),0,point(2),&effect);
                check(effect==DROPEFFECT_COPY && !pad.isOpen() && !s.padOver_,"accepted drag closes pad");
                awaitDrop(s);
                check(s.currentBoard_==2 && s.board(2).size()==after && s.shelf_.back().note,"exact pad destination");
            } else {
                target->DragLeave();
                check(!s.padOver_,"leave restores pad hover state");
                s.dismissShelfPad();
            }
            for(int i=0;i<90;++i) s.shelfPadTick(1./60.);
        }
        s.svc_.icons=nullptr;icons.stop();
    }
    static void run(Device& dev,Config& cfg) {
        gesture();
        const auto root=testData+L"\\Boards";
        const auto state=root+L"\\island-shelf.json";
        const auto dir=root+L"\\ShelfImages";
        const auto original=root+L"\\Список.txt";
        const auto extra=root+L"\\Задачи.txt";
        std::filesystem::create_directories(root);
        encode(root);
        check(transferfixture::write(original,"Safe") && transferfixture::write(extra,"Notes"),"private shelf originals");
        check(SUCCEEDED(OleInitialize(nullptr)),"OLE for local drop targets");
        design().init(&dev,&cfg);
        auto& t=cfg.islandForTest();auto old=t;
        const bool en=lang::en();lang::force("ru");
        t.enabled=t.shelf=t.shelfPersist=t.shelfShake=t.shelfNotes=true;
        t.idle="always";t.sounds=false;t.focusUntil=0;t.shelfLifetime="never";t.size="medium";
        GlassRenderer renderer;
        check(renderer.init(dev,L""),"shelf renderer");
        Island s;
        s.init({&dev,&cfg,&renderer,[]{}});
        s.enableSelfTest();s.reducedCache_=0;s.isolatedShelf_=true;
        s.initShape(L"",root);
        MonitorInfo monitor;
        const auto vx=GetSystemMetrics(SM_XVIRTUALSCREEN);
        monitor.rect=monitor.work={vx-7000,-780,vx-3000,1380};
        monitor.scale=1;monitor.dpi=96;s.setMonitor(monitor);
        check(s.edge_ && !s.shelfAvailable() && s.currentBoard_==0,"isolated empty shelf");
        const auto note=std::wstring(L"Пример 💡\r\nДве строки.");
        auto n=text(note);
        t.shelfNotes=false;
        check(!s.testShelfDrop(n.Get(),root),"notes opt-out");
        t.shelfNotes=true;
        check(!s.testShelfDrop(n.Get(),root,DROPEFFECT_MOVE),"move-only refused");
        auto large=text(std::wstring(70000,L'a'));
        check(shelfimage::read(large.Get()).note.empty(),"oversized plain text refused");
        check(shelfimage::read(text(L" \t\r\n").Get()).note.empty(),"blank notes ignored");
        check(!shelfimage::read(text(L"file:///C:/inert").Get()).link &&
              !shelfimage::read(text(L"http://localhost:7777/").Get()).link,"private and file links inert");
        check(s.testShelfDrop(n.Get(),root),"note drop accepted");
        s.switchBoard(1);
        awaitDrop(s);
        check(s.board(0).size()==1 && s.board(1).empty() && s.currentBoard_==1,"async drop bound to original board");
        s.switchBoard(0);
        auto file=s.shelf_[0].path,identity=s.shelf_[0].imageId;
        check(s.shelf_[0].note && !s.shelf_[0].link && shelfimage::readNote(dir,file,identity)==note,"lossless local multiline text");
        check(shelfimage::readNote(dir,file,L"invalid").empty() && !shelfimage::discard(dir,file,L"invalid") && fileExists(file),"unrecognized identity protected");
        std::wstring seen,seenPath;
        s.onShelfPreview=[&](const auto& path,const auto&,auto value){seenPath=path;seen=std::move(value);};
        s.selectTile(0,false,false);
        check(s.shelfKey(VK_SPACE) && seen==note && seenPath==file,"Space previews text");
        s.pinSelection(true);
        auto link=text(L"https://www.pinterest.com/pin/123/");
        check(s.testShelfDrop(link.Get(),root,DROPEFFECT_LINK),"web link accepted");
        auto photo=image();
        check(s.testShelfDrop(photo.Get(),root),"CF_DIB accepted");
        check(!s.testShelfDrop(n.Get(),root),"third outstanding job refused");
        awaitDrop(s);
        check(s.shelf_.size()==3,"two concurrent payloads saved once");
        int pic=s.shelf_[1].note?2:1,ln=3-pic;
        const auto imagePath=s.shelf_[pic].path,urlPath=s.shelf_[ln].path;
        check(!s.shelf_[pic].note && imagePath.ends_with(L".bmp") && s.shelf_[ln].link && s.shelf_[ln].name==L"www.pinterest.com","image and page link kept distinct");
        check(!s.shelfAdd({imagePath},s.shelf_[pic].imageId,1),"managed copy has exactly one owner");
        s.shelfLaunch(pic);
        check(seenPath==imagePath && seen.empty(),"open saved photo in preview");
        exports(root,imagePath,original);
        check(s.shelfAdd({original,original}) && !s.shelfAdd({original}) && s.shelf_.size()==4,"ordinary files deduplicated");
        check(!s.shelfAdd({imagePath},L"",2) && !s.shelfAdd({L"..\\abc",L"bad"}),"cannot alias a managed file or add relative path");
        s.selectTile(1,false,false);s.selectTile(3,false,true);
        check(s.shelfSelection()==std::vector<int>({1,2,3}),"range selection");
        s.selectTile(2,true,false);
        check(s.shelfSelection()==std::vector<int>({1,3}),"control selection");
        s.selectTile(0,false,false);
        s.testReloadShelf();
        check(s.currentBoard_==0 && s.shelf_.size()==4 && s.shelf_[0].pinned && s.shelf_[ln].link && s.shelf_[pic].path==imagePath,"persist after restart");
        pad(dev,s,monitor,root);
        s.switchBoard(0);
        s.selectTile(3,false,false);
        std::vector<MenuItem> menu;
        s.onMenu=[&](auto items,POINT){menu=std::move(items);};
        s.shelfMenu(3,{});
        check(menu.size()>=9 && menu.back().action,"right-click menu");
        s.switchBoard(1);
        check(s.shelfAdd({extra}),"second board");
        menu.back().action();
        check(s.shelf_.size()==1 && s.board(0).size()==4,"stale menu cannot clear other board");
        s.switchBoard(0);
        s.selectTile(3,false,false);s.moveToBoard(1);
        check(s.currentBoard_==1 && s.shelf_.size()==2 && s.shelf_[1].path==original && s.board(0).size()==3,"move reference to another board");
        s.selectTile(0,false,false);s.selectTile(1,true,false);
        s.shelfExport(Mode::Zip,root+L"\\Export");
        s.switchBoard(0);
        transferfixture::until([&]{pump();return s.board(1).size()==3;},"ZIP queued to source board");
        check(s.currentBoard_==0 && s.board(1).back().path.ends_with(L".zip") && fileExists(s.board(1).back().path),"ZIP result after board switch");
        s.clearShelf();
        check(s.shelf_.size()==1 && s.shelf_.front().pinned && fileExists(file) && !fileExists(imagePath) && !fileExists(urlPath),"clear protects pinned only, deletes own files");
        check(s.clearRect(s.shapeRect(),Island::Page::Shelf).w==0,"no empty Clear action for pins");
        check(s.shelfUndo_.empty(),"managed cache removal not undoable");
        s.switchBoard(1);s.shelfRemove({1,1});
        check(s.shelf_.size()==2 && s.shelfUndo_.size()==1 && readFileUtf8(original)=="Safe","reference removal keeps original");
        s.restoreShelf();
        check(s.shelf_.size()==3 && s.shelf_.back().path==original && s.shelfUndo_.empty(),"restore reference to board");
        s.switchBoard(2);
        check(s.testShelfDrop(n.Get(),root),"start before clear");
        s.clearShelf();awaitDrop(s);
        check(s.shelf_.empty(),"late result cannot undo clear");
        check(s.testShelfDrop(n.Get(),root),"start before lock");
        s.shelfLocked();awaitDrop(s);
        check(s.shelf_.empty() && s.shelfUndo_.empty(),"late result cannot undo lock");
        t.shelfLifetime="hour";s.syncShelf();
        s.expanded_=false;s.inside_=false;s.keyboard_=false;
        s.expireShelf(shelf::now()+3700);
        check(s.board(0).size()==1 && s.board(1).empty() && fileExists(file) && fileExists(original),"expiry excludes pins and preserves ordinary originals");
        s.switchBoard(0);
        s.selectTile(0,false,false);s.pinSelection(false);
        check(MoveFileW(file.c_str(),(file+L".test-old").c_str())!=FALSE && transferfixture::write(file,"Replacement"),"simulate replacement");
        s.shelfRemove({0});
        check(readFileUtf8(file)=="Replacement","substitute never deleted");
        Json legacy=Json::object(),items=Json::array();
        items.push(Json(narrow(original)));items.push(Json(narrow(original)));items.push(Json("relative"));
        legacy.set("items",std::move(items));
        check(transferfixture::write(state,legacy.dump(0)),"legacy state");
        s.testReloadShelf();
        check(s.currentBoard_==0 && s.shelf_.size()==1 && s.shelf_.front().path==original,"legacy migration ignores relative/duplicate entries");
        t.shelfLifetime="never";s.syncShelf();
        std::vector<std::wstring> many;
        for(int i=0;i<210;++i) {
            auto p=root+L"\\file-"+std::to_wstring(i);
            check(transferfixture::write(p,"local"),"capacity file");many.push_back(std::move(p));
        }
        s.shelfAdd(many);press(s);
        check(s.shelf_.size()==shelf::capacity,"bounded shelf capacity");
        std::vector<int> all;
        for(int i=0;i<s.shelf_.size();++i) all.push_back(i);
        s.shelfRemove(all);
        check(s.shelfUndo_.size()==shelf::undoLimit && s.shelfGhosts_.size()<=12,"bounded undo and animated removals");
        s.shelfLocked();
        check(!s.shelfAvailable(),"no references after lock");
        t.shelfPersist=false;s.syncShelf();
        check(!fileExists(state),"disabling persistence removes state");
        check(s.testShelfDrop(n.Get(),root),"temporary note");
        awaitDrop(s);
        const auto transient=s.testShelfLast();
        check(fileExists(transient) && !fileExists(state),"session-only note");
        s.shutdown();s.destroy();pump();
        check(!fileExists(transient) && fileExists(original) && fileExists(extra) && fileExists(file),"session cleanup protected originals");
        lang::force(en?"en":"ru");t=old;OleUninitialize();
        std::printf("SHELF OK isolated OLE image/link/note, 3 boards, 6 DPI, pad, gesture, pin, restore, expiry, lock, async ZIP, copy, PNG/JPEG/WebP, migration and cleanup\n");
        std::fflush(stdout);
    }
};
} // namespace tahoe
