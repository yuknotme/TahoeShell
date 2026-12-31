#pragma once
#include "finder/FileInternal.h"
#include "finder/FileTask.h"
#include "platform/Zip.h"
#include "platform/FileTags.h"
#include <filesystem>

namespace tahoe::finder::files::fixture {
namespace fs=std::filesystem;
struct Test {
    std::wstring root,src,out,bin,store;
    unsigned recycled=0;
    Request make(Kind kind,std::initializer_list<std::wstring> input={},std::wstring name={}) {
        Request r;
        r.kind=kind;r.folder=out;r.storage=store;r.name=name;r.sandbox=root;
        for(auto& s:input) r.inputs.push_back({s});
        r.testBin=[this](const auto& paths){
            for(auto& p:paths) {
                check(containsPath(root,p) && !containsPath(bin,p),"fake bin isolated");
                transferfixture::rename(p,join(bin,std::to_wstring(++recycled)));
            }
            return true;
        };
        return r;
    }
    Result run(Request req,const char* what,Observer callback={}) {
        auto reply=perform(req,callback);
        if(!reply.ok) std::printf("FILE WORK error=%s\n",narrow(reply.error).c_str());
        check(reply.ok && !reply.partial && !reply.cancelled,what);
        return reply;
    }
    Request back(const Result& receipt) {
        check(receipt.undo && receipt.undo->cost()<=maxHistoryBytes,"bounded undo");
        auto r=make(Kind::Undo);r.undo=receipt.undo;return r;
    }
    void noParts() {
        for(auto& i:fs::recursive_directory_iterator(root)) {
            check(!i.path().filename().wstring().starts_with(L".Tahoe-"),"no abandoned staging");
        }
    }
    void init() {
        root=join(testData,L"Работа с файлами");
        src=join(root,L"Оригиналы");out=join(root,L"Получатель");bin=join(root,L"Тестовая корзина");store=join(root,L"Метки");
        for(auto& path:{root,src,out,bin,store}) check(CreateDirectoryW(path.c_str(),nullptr)!=FALSE,"file test directories");
    }
    void basic() {
        for(auto name:{L"",L" ",L"con",L"PRn.md",L"NUL.bin.dat",L"aux ",L"COM1",L"lpt¹.log",L"CONIN$",L".",L"..",L"foo ",
                       L"x..",L"путь:поток",L"a/b",L"a\\b",L"x\n",L"a\u202eb",L"q?",L"*.zip",L"a|b",L"a<b",L"a>b",L"\""})
            check(!validName(name) && !perform(make(Kind::Folder,{},name)).ok,"Windows invalid filename rejected");
        check(!validName(std::wstring(256,L'a')) && !validName(std::wstring(1,0xd800)) &&
              !validName(std::wstring(L"A\0B",3)),"invalid UTF16 or name length");
        for(auto n:{L"untitled",L"Новая папка",L"🏔️.txt",L".config",L"conscious",L" x",L"a..b",L"LPT10.txt"})
            check(validName(n),"legal filename");
        check(!localPath(L"C:folder") && !localPath(L"\\\\server\\file") && !localPath(L"\\\\?\\C:\\local") &&
            !localPath(out+L"\\..") && !localPath(out+L"\\\\a") && !localPath(out+L"\\x\\"),"local path grammar");
        auto outside=make(Kind::Folder,{},L"X");outside.folder=testData;
        check(!perform(outside).ok && !fs::exists(join(testData,L"X")),"sandbox does not write into parent");
        auto folder=join(out,L"Уикенд");
        auto made=run(make(Kind::Folder,{},L"Уикенд"),"create new folder");
        check(fs::is_directory(folder) && !perform(make(Kind::Folder,{},L"Уикенд")).ok,"folder exists and protected");
        run(back(made),"undo creation");
        check(!fs::exists(folder) && recycled==1,"undo creation uses bin");
        auto f=join(src,L"Туман.txt"),m=join(src,L"Лето.md"),other=join(src,L"Занято.md");
        check(transferfixture::write(f,"Text") && transferfixture::write(other,"Original"),"file test samples");
        filetags::Records tags;
        check(filetags::update(store,f,1,tags),"tag before rename");
        auto identity=filetags::identity(f);
        auto renamed=run(make(Kind::Rename,{f},L"Лето.md"),"rename unicode");
        check(!fs::exists(f) && readFileUtf8(m)=="Text" && filetags::identity(m)==identity &&
             filetags::read(store,tags) && filetags::mask(tags,m)==2,"tag followed rename with identity");
        check(!perform(make(Kind::Rename,{m},leafOf(other))).ok && readFileUtf8(other)=="Original","no replace on rename");
        auto undo=back(renamed);
        check(transferfixture::write(f,"New") && !perform(undo).ok && readFileUtf8(f)=="New","undo stops on collision");
        transferfixture::rename(f,join(src,L"Новое.txt"));
        run(undo,"undo rename");
        check(readFileUtf8(f)=="Text" && filetags::read(store,tags) && filetags::mask(tags,f)==2,"undo follows tag");
        auto upper=run(make(Kind::Rename,{f},L"ТУМАН.txt"),"case only rename");
        check(upper.changes.front().after==join(src,L"ТУМАН.txt"),"requested case");
        run(back(upper),"case only undo");
        auto same=make(Kind::Move,{f});same.folder=src;
        check(!perform(same).ok && !perform(make(Kind::Move,{f,f})).ok,"same folder and duplicate input refused");
        auto move=run(make(Kind::Move,{f,other}),"move group");
        check(!fs::exists(f) && !fs::exists(other) && move.changes.size()==2,"both items moved");
        run(back(move),"undo move");
        check(fs::exists(f) && fs::exists(other),"both items back");
        auto stale=make(Kind::Trash,{f});stale.inputs[0].expected=info(f);
        transferfixture::rename(f,m);
        check(transferfixture::write(f,"Text") && !perform(stale).ok && fs::exists(f),"stale trash request cannot delete a replacement");
        auto shown=make(Kind::Trash,{f});
        auto& expected=shown.inputs.front().expected;
        expected=info(f);expected.index=0;
        check(matches(info(f),expected),"display metadata matches file");
        ++expected.created;
        check(!perform(shown).ok && fs::exists(f),"same size and write time are not sufficient after replacement");
        auto directory=make(Kind::Rename,{out},L"Other");
        auto& folderExpected=directory.inputs.front().expected;
        folderExpected=info(out);folderExpected.index=0;
        ++folderExpected.written;
        check(!perform(directory).ok && fs::exists(out),"stale folder prompt cannot rename modified directory");
        auto newer=make(Kind::Trash,{f});newer.testBin={};
        check(!perform(newer).ok && fs::exists(f),"missing mock never talks to real recycle bin");
        auto copy=run(make(Kind::Duplicate,{f}),"duplicate");
        auto copy2=run(make(Kind::Duplicate,{f}),"duplicate with suffix");
        check(copy.changes.front().after==join(src,L"Туман (2).txt") && copy2.changes.front().after==join(src,L"Туман (3).txt") &&
              readFileUtf8(copy.changes.front().after)=="Text","unique names and exact bytes");
        run(back(copy),"undo duplicate");
        check(transferfixture::write(copy2.changes.front().after,"Added text") && !perform(back(copy2)).ok &&
              readFileUtf8(copy2.changes.front().after)=="Added text","changed copy survives undo");
        {
            auto exclusive=openPlain(other,GENERIC_READ,0);
            check(!perform(make(Kind::Copy,{other})).ok && !fs::exists(join(out,leafOf(other))),"locked file cannot leave target");
        }
        run(make(Kind::Trash,{f,m,other}),"trash guarded group in test bin");
        check(!fs::exists(f) && !fs::exists(m) && !fs::exists(other) && recycled==5,"only explicit trash");
        noParts();
    }
    void trees() {
        auto p=join(src,L"Лес"),sub=join(p,L"Зима"),inside=join(sub,L"План.txt"),empty=join(sub,L"Пусто");
        check(fs::create_directories(empty) && transferfixture::write(inside,"Forest"),"nested files plus empty directory");
        filetags::Records tags;
        check(filetags::update(store,inside,4,tags) && filetags::update(store,p,2,tags),"inner and outer tags");
        auto relabeled=run(make(Kind::Rename,{p},L"Горы"),"rename tagged parent");
        auto child=join(src,L"Горы\\Зима\\План.txt");
        check(filetags::read(store,tags) && std::any_of(tags.begin(),tags.end(),[&](auto& t){
            return t.path==child && t.mask==16;
        }),"descendant tags moved together");
        run(back(relabeled),"rename back with nested tags");
        check(filetags::read(store,tags) && std::any_of(tags.begin(),tags.end(),[&](auto& t){
            return t.path==inside && t.mask==16;
        }),"descendant tag paths restored");
        auto copy=make(Kind::Copy,{p});
        auto nested=copy;nested.folder=sub;
        check(!perform(nested).ok && !perform(make(Kind::Copy,{p,inside})).ok && !perform(make(Kind::Copy,{p,sub})).ok,
              "prevent cycles and overlapping roots");
        auto c=run(copy,"copy tree");
        auto folder=join(out,L"Лес"),dest=join(folder,L"Зима");
        check(fs::is_directory(join(dest,L"Пусто")) && readFileUtf8(join(dest,L"План.txt"))=="Forest","copy exact structure");
        run(back(c),"undo copy folder");
        check(!fs::exists(folder) && fs::exists(inside),"original still there");
        c=run(copy,"copy once more");
        check(transferfixture::write(join(dest,L"Добавили.txt"),"New") && !perform(back(c)).ok &&
            fs::exists(inside) && fs::exists(join(dest,L"Добавили.txt")),"extra entry protects copy");
        auto clash=join(out,L"Лес (2)");
        bool created=false;
        auto conflict=perform(copy,[&](const Progress& n){
            if(!n.planning && n.files && !created) created=transferfixture::write(clash,"External");
            return true;
        });
        check(created && !conflict.ok && readFileUtf8(clash)=="External" && fs::is_directory(p),"collision right before publish");
        auto original=join(src,L"Поток.bin");
        std::string blob(3*1024*1024+3,'\0');
        uint32_t seed=7819;
        for(auto& b:blob) {seed=seed*1664525+1013904223;b=char(seed>>24);}
        check(transferfixture::write(original,blob),"incompressible fixture");
        const std::string zone="[ZoneTransfer]\r\nZoneId=3\r\n";
        markOrigin(original,zone);
        auto cancelled=perform(make(Kind::Copy,{original}),[](const auto& v){return v.done==0;});
        check(!cancelled.ok && cancelled.cancelled && !fs::exists(join(out,leafOf(original))) &&
              readFileUtf8(original)==blob,"cancel before publish");
        auto both=make(Kind::Copy,{inside,original});
        auto interrupted=perform(both,[](const auto& v){return v.files==0 || v.name!=L"Поток.bin";});
        check(interrupted.cancelled && interrupted.partial && interrupted.changes.size()==1 && !interrupted.undo &&
              readFileUtf8(join(out,L"План.txt"))=="Forest" && !fs::exists(join(out,leafOf(original))),
              "partial copy has precise list and no ambiguous undo");
        auto streamed=run(make(Kind::Copy,{original}),"copy multiblock");
        check(readFileUtf8(streamed.changes[0].after)==blob && origin(streamed.changes[0].after)==zone,"copy preserves alternate streams");
        run(back(streamed),"undo large copy");
        noParts();
        auto zip=make(Kind::Compress,{p,original},L"Список.zip");
        auto stop=perform(zip,[](const auto& v){return v.done==0;});
        check(stop.cancelled && !stop.ok && !fs::exists(join(out,L"Список.zip")),"zip cancellation");
        auto changed=join(src,L"Changed"), addition=join(changed,L"Unexpected.txt");
        check(fs::create_directory(changed),"empty source before ZIP");
        auto plan=make(Kind::Compress,{changed},L"Changed.zip");
        bool lateChild=false;
        auto stale=perform(plan,[&](const auto& progress){
            if(!progress.planning && !lateChild) lateChild=transferfixture::write(addition,"Other");
            return true;
        });
        check(lateChild && !stale.ok && !fs::exists(join(out,L"Changed.zip")) && readFileUtf8(addition)=="Other",
              "ZIP refuses a child that appeared after the plan");
        auto packed=run(zip,"archive files");
        auto file=packed.changes[0].after;
        check(fs::is_regular_file(file) && origin(file)==zone,"archive carries download mark");
        auto listing=run(make(Kind::Inspect,{file}),"inspect without extraction");
        check(listing.catalog && listing.catalog->items.size()==5 && listing.catalog->bytes==blob.size()+6 &&
              !fs::exists(join(out,L"Список")),"metadata listing");
        auto unpack=make(Kind::Extract,{file});
        unpack.inputs[0]=listing.catalog->archive;
        bool halfway=false;
        auto interruptedRead=perform(unpack,[&](const auto& v){
            if(v.done>65536 && v.done<blob.size()) {halfway=true;return false;}
            return true;
        });
        check(halfway && interruptedRead.cancelled && !interruptedRead.ok && !fs::exists(join(out,L"Список")),
              "extraction cancelled in stream");
        auto extracted=run(unpack,"extract");
        auto extractedFolder=extracted.changes[0].after;
        auto item=join(extractedFolder,L"Поток.bin");
        check(fs::is_directory(join(extractedFolder,L"Лес\\Зима\\Пусто")) && readFileUtf8(item)==blob &&
              origin(item)==zone && origin(join(extractedFolder,L"Лес\\Зима\\План.txt"))==zone,"ZIP exact content, empty folders, origin");
        auto pick=unpack;pick.member=L"Лес\\Зима";
        auto branch=run(pick,"select only folder");
        auto subset=branch.changes.front().after;
        check(subset==join(out,L"Список (2)") && !fs::exists(join(subset,L"Поток.bin")) &&
              readFileUtf8(join(subset,L"Зима\\План.txt"))=="Forest","selected folder only");
        run(back(branch),"undo extraction safely");
        pick.member=L"Лес\\Зима\\План.txt";
        auto single=run(pick,"extract single member");
        check(readFileUtf8(join(single.changes.front().after,L"План.txt"))=="Forest","selected file alone");
        pick.member=L"Архив\\Отсутствует";
        check(!perform(pick).ok,"unknown selection");
        run(back(extracted),"undo full extract");
        check(!fs::exists(item) && fs::exists(original) && fs::exists(file),"undo extract leaves inputs");
        noParts();
        std::printf("FILE TRANSFER OK: tree, cancel, partial, collision, ZIP, zone and %llu random bytes\n",
                    static_cast<unsigned long long>(blob.size()));
    }
    void integrity() {
        // Независимый образец из Python zipfile. Deflate и Store, UTF-8,
        // родительская папка не записана отдельной строкой каталога.
        constexpr char external[]=
            "\x50\x4b\x03\x04\x14\x00\x00\x08\x08\x00\x30\x90\x9e\x5d\x2d\xe4"
            "\xdf\x8a\x0a\x00\x00\x00\x3c\x00\x00\x00\x19\x00\x00\x00\x46\x6f"
            "\x6c\x64\x65\x72\x2f\xd0\xbe\xd0\xb1\xd1\x8b\xd1\x87\xd0\xbd\xd1"
            "\x8b\xd0\xb9\x2e\x74\x78\x74\x0b\x29\x4a\xcc\xcc\x0b\x21\x8f\x00"
            "\x00\x50\x4b\x03\x04\x14\x00\x00\x00\x00\x00\x30\x90\x9e\x5d\x70"
            "\x6f\xed\xdd\x03\x00\x00\x00\x03\x00\x00\x00\x12\x00\x00\x00\x46"
            "\x6f\x6c\x64\x65\x72\x2f\x41\x6e\x6f\x74\x68\x65\x72\x2e\x74\x78"
            "\x74\x44\x61\x79\x50\x4b\x01\x02\x14\x00\x14\x00\x00\x08\x08\x00"
            "\x30\x90\x9e\x5d\x2d\xe4\xdf\x8a\x0a\x00\x00\x00\x3c\x00\x00\x00"
            "\x19\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x00\x80\x01\x00\x00"
            "\x00\x00\x46\x6f\x6c\x64\x65\x72\x2f\xd0\xbe\xd0\xb1\xd1\x8b\xd1"
            "\x87\xd0\xbd\xd1\x8b\xd0\xb9\x2e\x74\x78\x74\x50\x4b\x01\x02\x14"
            "\x00\x14\x00\x00\x00\x00\x00\x30\x90\x9e\x5d\x70\x6f\xed\xdd\x03"
            "\x00\x00\x00\x03\x00\x00\x00\x12\x00\x00\x00\x00\x00\x00\x00\x00"
            "\x00\x00\x00\x80\x01\x41\x00\x00\x00\x46\x6f\x6c\x64\x65\x72\x2f"
            "\x41\x6e\x6f\x74\x68\x65\x72\x2e\x74\x78\x74\x50\x4b\x05\x06\x00"
            "\x00\x00\x00\x02\x00\x02\x00\x87\x00\x00\x00\x74\x00\x00\x00\x00"
            "\x00";
        const std::string good(external,sizeof(external)-1);
        const auto cd=good.find("PK\x01\x02"),end=good.find("PK\x05\x06");
        auto zip=join(src,L"External.zip");
        check(transferfixture::write(zip,good),"zip from independent writer");
        auto request=make(Kind::Extract,{zip});
        auto result=run(request,"zipfile interoperability");
        auto dest=result.changes[0].after;
        std::string train;
        for(int i=0;i<12;++i) train+="Train";
        check(readFileUtf8(join(dest,L"Folder\\обычный.txt"))==train && readFileUtf8(join(dest,L"Folder\\Another.txt"))=="Day",
              "deflated and stored files, implicit shared parent, UTF-8");
        run(back(result),"independent archive undo");
        auto reject=[&](const std::string& bytes) {
            check(transferfixture::write(zip,bytes),"zip damaged sample");
            auto item=perform(request);
            check(!item.ok && !fs::exists(dest) && !item.undo && !item.error.empty(),"invalid ZIP declined with no output");
        };
        for(size_t i=0;i<good.size();++i) reject(good.substr(0,i));
        for(auto bad:{"../a/z","foo/..","../..\\",":/test","NUL.md","con/yz","D:/tmp","/e/n/t","orig. ","a:bdef","a//foo"}) {
            std::string part=good;
            part.replace(cd+46,6,bad);reject(part);
        }
        for(size_t i:{cd+8,cd+10,cd+16,cd+24,cd+34,cd+42,cd+51,end+4,end+8,end+10,end+12,end+16,end+20}) {
            auto part=good;part[i]^=1;reject(part);
        }
        {auto part=good;part[cd+41]=char(0xa0);reject(part);}
        {auto part=good;part[cd+39]=4;reject(part);}
        {auto part=good;part[cd+46]=0;reject(part);}
        for(size_t i:{size_t(0),size_t(6),size_t(8),size_t(14),size_t(18),size_t(22),size_t(26),size_t(30),size_t(55),
                      size_t(56),size_t(61),cd-1}) {
            auto part=good;part[i]^=1;reject(part);
        }
        check(transferfixture::write(zip,good),"restore valid archive");
        auto outside=join(testData,L"External.zip");
        check(!fs::exists(outside),"archive did not escape test");
        {
            zip::Reader r;
            std::wstring reason;
            DWORD a=0,b=0;
            check(r.open(zip,reason,true) && GetProcessHandleCount(GetCurrentProcess(),&a),"first archive read");
            for(int i=0;i<200;++i)
                check(r.open(zip,reason,true) && r.items().size()==2,"reopening reuses reader");
            check(GetProcessHandleCount(GetCurrentProcess(),&b) && b<=a+4,"reopening releases previous handle");
        }
        auto catalog=run(make(Kind::Inspect,{zip}),"external directory");
        request.inputs[0]=catalog.catalog->archive;
        transferfixture::rename(zip,join(src,L"Earlier.zip"));
        check(transferfixture::write(zip,good) && !perform(request).ok,"archive replaced since catalog");
        noParts();
    }
    void tasks() {
        auto one=make(Kind::Folder,{},L"Успешно");
        auto two=make(Kind::Folder,{},L"Не начато");
        Task a,b,c;
        check(a.start(one,nullptr,0,true) && !a.start(one,nullptr,0),"one job per window");
        check(b.start(two,nullptr,0,true) && !c.start(two,nullptr,0),"two jobs per process");
        Sleep(75);
        check(a.paused() && b.paused() && !a.ready() && !fs::exists(join(out,one.name)),"pause stops writes");
        b.cancel();a.setPause(false);
        transferfixture::until([&]{return a.ready() && b.ready();},"resume and cancel wake sleepers");
        auto res=a.take(),aborted=b.take();
        check(res.ok && !aborted.ok && aborted.cancelled && !fs::exists(join(out,two.name)) &&
              fs::exists(join(out,one.name)) && !a.active() && !b.active(),"worker stopped cleanly");
        run(back(res),"undo after task ends");
        for(int i=0;i<12;++i) {
            Task late;
            check(late.start(two,nullptr,0,true),"new paused task");
        }
        check(!fs::exists(join(out,two.name)),"destroy cancels pending task");
    }
};
inline void run() {
    int first=countChecks;
    Test t;t.init();t.basic();t.trees();t.integrity();t.tasks();
    std::printf("FILE WORK OK %d checks\n",countChecks-first);std::fflush(stdout);
}
} // namespace tahoe::finder::files::fixture
