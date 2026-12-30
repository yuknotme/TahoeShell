#pragma once
#include "platform/SteamTransfers.h"
#include <filesystem>

namespace tahoe::transferfixture {
static bool write(const std::wstring& file,const std::string& value) {
    if(!file.starts_with(testData+L"\\") || file.find(L"..")!=file.npos) return false;
    HANDLE h=CreateFileW(file.c_str(),GENERIC_WRITE,FILE_SHARE_READ|FILE_SHARE_DELETE,nullptr,CREATE_ALWAYS,FILE_ATTRIBUTE_NORMAL,nullptr);
    if(h==INVALID_HANDLE_VALUE) return false;
    DWORD n=0;
    const auto ok=WriteFile(h,value.data(),DWORD(value.size()),&n,nullptr);
    CloseHandle(h);
    return ok && n==value.size();
}
static void rename(const std::wstring& from,const std::wstring& to) {
    check(from.starts_with(testData+L"\\") && to.starts_with(testData+L"\\") &&
          MoveFileExW(from.c_str(),to.c_str(),MOVEFILE_WRITE_THROUGH),"private file rename");
}
template<class Cond> static void until(Cond cond,const char* what) {
    const ULONGLONG end=GetTickCount64()+7000;
    do {
        if(cond()){check(true,what);return;}
        Sleep(10);
    } while(GetTickCount64()<end);
    check(false,what);
}
template<class Watch> static DownloadItem waiting(Watch& watch,const char* what) {
    std::vector<DownloadItem> items;
    until([&]{items=watch.take();return !items.empty();},what);
    check(items.size()==1,"one coalesced update per file");
    return items[0];
}

static void rate() {
    TransferRate history;
    DownloadItem d;
    d.total=16000;
    d.bytes=500;
    d.changedAt=1000;
    history.sample(d,1000);
    check(!d.rate(1000) && d.remaining(1000)==-1,"first sample does not invent a speed");
    d.bytes+=500;
    d.changedAt=1500;
    history.sample(d,1500);
    check(d.rate(1500)==1000 && d.remaining(1500)==15 && d.fraction()==.0625f,"known speed/remaining/fraction");
    check(d.remaining(8000)==-1 && !d.rate(8000),"stale speed expires");
    TransferSummary summary;
    summary.add(d,1500);
    check(summary.known() && summary.rate==1000 && summary.fraction()==.0625f,"sum");
    d.total=0;summary.add(d,1500);
    check(!summary.known() && !summary.fraction() && d.remaining(1500)<0,"one unknown hides aggregate percentage");
    d.bytes=0;history.sample(d,2000);
    check(!d.rate(2000),"reset on truncation");
    d.total=d.bytes=UINT64_MAX;
    summary.add(d,2000);
    check(!summary.known() && summary.bytes==UINT64_MAX,"overflow cannot wrap");
    for(int i=1;i<=20000;++i) {
        d.bytes=1000ull*i;
        d.changedAt=2000ull+250ull*i;
        history.sample(d,d.changedAt);
        check(d.rate(d.changedAt)==4000 && d.remaining(d.changedAt)<0,"constant rate stays stable and extreme ETA hidden");
    }
}
static void browser() {
    const auto root=testData+L"\\Downloads";
    check(CreateDirectoryW(root.c_str(),nullptr)!=0,"test downloads");
    const auto path=[&](const std::wstring& part){return root+L"\\"+part;};
    DownloadWatcher w;
    check(write(path(L"Old.mp4.part"),"leftover"),"seed");
    w.testStart(root);
    check(w.take().empty(),"silent browser baseline");
    w.testChange(FILE_ACTION_ADDED,L"..\\Old.mp4.part");
    w.testRescan(true);
    check(w.take().empty(),"no traversal");
    check(write(path(L"Old.mp4.part"),"leftover + more"),"growing");
    w.testChange(FILE_ACTION_MODIFIED,L"Old.mp4.part");w.testRescan(true);
    auto event=waiting(w,"leftover resumed");
    check(event.name==L"Old.mp4" && event.bytes==15 && !event.done,"resumed details");
    check(write(path(L"Unconfirmed 7.crdownload"),"a"),"unconfirmed temp");
    w.testChange(FILE_ACTION_ADDED,L"Unconfirmed 7.crdownload");
    w.testRescan(true);
    auto d=waiting(w,"temp created");
    check(d.name.empty() && !d.path.size() && d.changedAt,"unconfirmed is unnamed");
    const auto change=[&](const std::wstring& from,const std::wstring& to) {
        rename(path(from),path(to));w.testChange(FILE_ACTION_RENAMED_OLD_NAME,from);w.testChange(FILE_ACTION_RENAMED_NEW_NAME,to);
    };
    change(L"Unconfirmed 7.crdownload",L"Мой файл.txt.crdownload");
    w.testRescan(true);
    auto named=waiting(w,"renamed");
    check(named.key==d.key && named.name==L"Мой файл.txt" && !named.done,"relabel keeps identity");
    change(L"Мой файл.txt.crdownload",L"Мой файл.txt");
    w.testRescan(true);
    auto final=waiting(w,"completed");
    check(final.key==d.key && final.path==path(L"Мой файл.txt") && final.done && !final.gone && final.bytes==1,"one completion");
    check(write(path(L"X.part"),"123"),"fast temp");
    w.testChange(FILE_ACTION_ADDED,L"X.part");
    change(L"X.part",L"X.zip.crdownload");
    change(L"X.zip.crdownload",L"X.zip");
    w.testRescan(true);
    auto fast=waiting(w,"fast rename chain within a single batch");
    check(fast.name==L"X.zip" && fast.done && fast.bytes==3,"true name preserved");
    check(DeleteFileW(path(L"Old.mp4.part").c_str())!=0,"remove own temp");
    w.testChange(FILE_ACTION_REMOVED,L"Old.mp4.part");w.testRescan(true);
    auto removed=waiting(w,"cancel");
    check(removed.key==event.key && removed.gone && !removed.done,"no success on cancellation");
    for(int i=0;i<8192;++i) w.testChange(FILE_ACTION_MODIFIED,std::to_wstring(i)+L".part");
    check(write(path(L"found-after-overflow.part"),"abc"),"overflow test");
    w.testRescan(true);
    auto recovered=waiting(w,"resync overflow");
    check(recovered.bytes==3 && recovered.name==L"found-after-overflow","baseline repaired after overflow");
    w.watchFolder(nullptr,root);
    until([&]{return w.ready();},"real Windows change watcher");
    check(w.take().empty(),"new baseline is still silent");
    check(write(path(L"Live.part"),"abc"),"live temp");
    auto live=waiting(w,"first real update");
    check(live.bytes==3 && !live.done,"real progress");
    check(write(path(L"Live.part"),std::string(32768,'d')),"live growth");
    auto growing=waiting(w,"second real update");
    check(growing.bytes==32768 && growing.perSecond>0 && !growing.known(),"actual growth with unknown total");
    rename(path(L"Live.part"),path(L"Live.mp4"));
    auto closed=waiting(w,"real rename event");
    check(closed.key==live.key && closed.path==path(L"Live.mp4") && closed.done && !closed.gone,"real file completed");
    w.stop();
    check(w.take().empty() && !w.ready(),"watcher stopped");
}
static void steam() {
    using Reader=SteamTransfers;
    const std::string base="\"AppState\" { \"appid\" \"42\" \"name\" \"Test + игра\" \"StateFlags\" \"1026\" ";
    const auto acf=[&](int downloaded) {
        return base+"\"BytesToDownload\" \"5000\" \"BytesDownloaded\" \""+std::to_string(downloaded)+"\" "
              "\"Nested\" {\"name\" \"fake\" \"BytesDownloaded\" \"12\"} }";
    };
    auto record=Reader::manifest(acf(500));
    check(record && record->bytes==500 && record->total==5000 && record->app==42 && record->name==L"Test + игра","ACF nested keys ignored");
    auto corrupt=acf(200);
    corrupt[10]='\0';
    for(const auto& input:{acf(-1),acf(5001),base+"}",base+"\"BytesDownloaded\" \"18446744073709551616\" }",corrupt,
        acf(1)+"x",acf(21).substr(0,110),base+"\"appid\" \"43\" }",std::string(2400000,'x')})
        check(!Reader::manifest(input),"invalid ACF ignored");
    const std::string vdf=R"VDF("libraryfolders" { "0" {"path" "C:\\Test" "apps" {"path" "C:\\Fake"}} "1" {"path" "\\\\s\\share"} "2" {"path" "D:/../Bad"} "3" {"path" "E:/Games"} })VDF";
    auto dirs=Reader::folders(vdf);
    check(dirs.size()==2 && dirs[0]==L"C:\\Test" && dirs[1]==L"E:\\Games","only direct local absolute paths");
    auto folder=testData+L"\\SteamFixture",other=testData+L"\\Library2";
    check(std::filesystem::create_directories(folder+L"\\steamapps") && std::filesystem::create_directories(other+L"\\steamapps"),"private libraries");
    auto nested=other;
    std::replace(nested.begin(),nested.end(),L'\\',L'/');
    check(write(folder+L"\\steamapps\\libraryfolders.vdf","\"libraryfolders\" { \"1\" { \"path\" \""+narrow(nested)+"\" } }"),"two library VDF");
    auto path=other+L"\\steamapps\\appmanifest_42.acf";
    check(write(path,acf(300)),"seed Steam");
    Reader service;
    service.start(nullptr,folder);
    until([&]{return service.ready();},"watch both Steam directories");
    check(service.take().empty(),"do not replay static Steam partials");
    check(write(path,acf(999)),"update Steam");
    auto first=waiting(service,"secondary library update");
    check(first.steam && first.bytes==999 && first.known() && !first.done && first.path.empty(),"first progress");
    check(write(path,base),"incomplete write");
    Sleep(600);
    check(service.take().empty(),"no termination half-way through an atomic replacement");
    check(write(path,acf(1500)),"second update");
    auto second=waiting(service,"secondary resume");
    check(second.key==first.key && second.perSecond>0 && second.remaining(GetTickCount64())>0,"speed after interrupted write");
    check(write(path,"\"AppState\" {\"appid\" \"42\" \"StateFlags\" \"4\"}"),"Steam ready state");
    auto final=waiting(service,"installed flag");
    check(final.done && !final.gone && final.bytes==5000,"only ready state finishes");
    check(write(path,acf(301)),"another update");
    check(!waiting(service,"new session").done,"reset after install");
    check(DeleteFileW(path.c_str())!=0,"remove synthetic manifest");
    auto gone=waiting(service,"removal");
    check(gone.gone && !gone.done,"missing is not done");
    service.stop();
    DWORD initial=0,last=0;
    GetProcessHandleCount(GetCurrentProcess(),&initial);
    for(int i=0;i<30;++i) {
        service.start(nullptr,folder);
        until([&]{return service.ready();},"Steam restart");
        service.stop();
    }
    check(GetProcessHandleCount(GetCurrentProcess(),&last) && last<=initial+2,"change handles released");
    std::printf("STEAM OK two local test libraries, partial/stale/cancel/finish, 30 restarts, handles %lu -> %lu\n",initial,last);
}
static void run() {
    rate();
    browser();
    steam();
    std::printf("DOWNLOADS OK 20000 speed samples, real directory changes, chained renames, cancellation, overflow\n");
    std::fflush(stdout);
}
} // namespace tahoe::transferfixture
