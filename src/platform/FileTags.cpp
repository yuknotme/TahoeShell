#include "platform/FileTags.h"
#include "core/Config.h"
#include "core/Lang.h"
#include <chrono>
#include <set>
#include <deque>
#include <shlobj.h>

namespace tahoe {
namespace {
bool readState(const std::wstring& path,Json& doc,unsigned bound) {
    WIN32_FILE_ATTRIBUTE_DATA attr{};
    if(!GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&attr)) return GetLastError()==ERROR_FILE_NOT_FOUND;
    if(attr.nFileSizeHigh || !attr.nFileSizeLow || attr.nFileSizeLow>bound ||
        (attr.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))) return false;
    bool ok=false;
    doc=Json::parse(readFileUtf8(path,&ok));
    return ok && doc["version"].num()==1 && doc["items"].isArray();
}
bool writeState(const std::wstring& path,Json items,unsigned bound) {
    Json root=Json::object();
    root.set("version",Json(1));root.set("items",std::move(items));
    auto bytes=root.dump(0);
    return bytes.size()<=bound && writeFileUtf8(path,bytes);
}
}
namespace filetags {
namespace {
constexpr unsigned bytes=4u<<20;
constexpr unsigned all=(1u<<std::size(palette))-1;
struct WriteGuard {
    HANDLE h{};
    bool held=false;
    WriteGuard() {
        h=CreateMutexW(nullptr,FALSE,L"Local\\TahoeShell.UserFileTags.v1");
        if(h) {auto result=WaitForSingleObject(h,900);held=result==WAIT_OBJECT_0 || result==WAIT_ABANDONED;}
    }
    ~WriteGuard(){if(h){if(held) ReleaseMutex(h);CloseHandle(h);}}
};
bool store(const std::wstring& root,const Records& rows) {
    if(root.empty() || rows.size()>limit) return false;
    auto items=Json::array();
    for(const auto& e:rows) {
        auto obj=Json::object();
        obj.set("path",Json(narrow(e.path)));obj.set("key",Json(narrow(e.key)));obj.set("mask",Json(int(e.mask)));
        items.push(std::move(obj));
    }
    return writeState(root+L"\\file-tags.json",std::move(items),bytes);
}
}
bool local(const std::wstring& path) {
    if(path.size()<3 || path.size()>32767 || !((path.front()>=L'A' && path.front()<=L'Z') ||
        (path.front()>=L'a' && path.front()<=L'z')) || path[1]!=L':' || path[2]!=L'\\' ||
        path.find_first_of(L"/:*?<>\"\n\r|",2)!=path.npos || path.find(L'\0')!=path.npos ||
        path.find(L"\\..\\")!=path.npos || path.ends_with(L"\\..")) return false;
    const wchar_t drive[]{path.front(),L':',L'\\',0};
    const UINT kind=GetDriveTypeW(drive);
    return kind==DRIVE_FIXED || kind==DRIVE_REMOVABLE || kind==DRIVE_RAMDISK;
}
std::wstring identity(const std::wstring& path) {
    if(!local(path)) return {};
    HANDLE f=CreateFileW(path.c_str(),FILE_READ_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,
                         OPEN_EXISTING,FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr);
    if(f==INVALID_HANDLE_VALUE) return {};
    FILE_ATTRIBUTE_TAG_INFO tag{};
    FILE_ID_INFO id{};
    BY_HANDLE_FILE_INFORMATION info{};
    const bool allowed=GetFileInformationByHandle(f,&info) &&
        (!(info.dwFileAttributes&FILE_ATTRIBUTE_REPARSE_POINT) ||
          (GetFileInformationByHandleEx(f,FileAttributeTagInfo,&tag,sizeof(tag)) && !IsReparseTagNameSurrogate(tag.ReparseTag)));
    const bool full=allowed && GetFileInformationByHandleEx(f,FileIdInfo,&id,sizeof(id)) &&
        std::any_of(std::begin(id.FileId.Identifier),std::end(id.FileId.Identifier),[](auto n){return n!=0;});
    CloseHandle(f);
    if(!allowed) return {};
    wchar_t key[96]{};
    if(!full) {
        // Use the volume index and creation time where FILE_ID_INFO is unavailable.
        swprintf_s(key,L"V%08X%08X%08X%08X%08X",info.dwVolumeSerialNumber,info.nFileIndexHigh,info.nFileIndexLow,
                   info.ftCreationTime.dwHighDateTime,info.ftCreationTime.dwLowDateTime);
        if(!info.nFileIndexHigh && !info.nFileIndexLow) return std::wstring(key)+L"-"+toLower(path);
        return key;
    }
    swprintf_s(key,L"I%016llX",static_cast<unsigned long long>(id.VolumeSerialNumber));
    std::wstring result=key;
    constexpr wchar_t hex[]=L"0123456789ABCDEF";
    for(auto b:id.FileId.Identifier) {result+=hex[b>>4];result+=hex[b&15];}
    return result;
}
bool read(const std::wstring& root,Records& records) {
    records.clear();
    Json doc;
    if(root.empty() || !readState(root+L"\\file-tags.json",doc,bytes) || doc["items"].size()>limit) return false;
    Records parsed;
    std::set<std::wstring> seen;
    for(const auto& item:doc["items"].items()) {
        const auto n=item["mask"].num();
        Record r{widen(item["path"].str()),widen(item["key"].str())};
        if(r.path.empty() || r.path.size()>32767 || r.key.size()<32 || r.key.size()>32820 ||
            !seen.insert(r.key).second || !(n>=1 && n<=all && int(n)==n)) return false;
        r.mask=unsigned(n);parsed.push_back(std::move(r));
    }
    records=std::move(parsed);
    return true;
}
unsigned mask(const Records& rows,const std::wstring& path) {
    if(rows.empty()) return 0;
    const auto key=identity(path);
    if(!key.empty()) for(auto& row:rows) if(row.key==key) return row.mask;
    return 0;
}
unsigned matching(std::wstring_view filter) {
    auto word=spot::normalized(filter);
    if(word==L"grey") word=L"gray";
    unsigned value=0;
    for(unsigned i=0;i<std::size(palette);++i) {
        const auto& label=palette[i];
        if(std::wstring_view(label.key).starts_with(word) || spot::normalized(label.label).starts_with(word)) value|=1u<<i;
    }
    return value;
}
bool update(const std::wstring& root,const std::wstring& path,int index,Records& result) {
    if(index< -1 || index>=int(std::size(palette))) return false;
    const auto key=identity(path);
    if(key.empty()) return false;
    WriteGuard lock;
    Records rows;
    if(!lock.held || !read(root,rows)) return false;
    auto it=std::find_if(rows.begin(),rows.end(),[&](const auto& r){return r.key==key;});
    const auto old=it==rows.end()?0:it->mask;
    const auto keep=index<0?0:old^(1u<<index);
    std::erase_if(rows,[&](const auto& r){return r.key==key || !_wcsicmp(path.c_str(),r.path.c_str());});
    if(keep) rows.push_back({path,key,keep});
    if(!store(root,rows)) return false;
    result=std::move(rows);return true;
}
bool followMoves(const std::wstring& root,const std::vector<Moved>& moves) {
    if(moves.empty()) return true;
    Records snapshot;
    if(!read(root,snapshot)) return false;
    std::unordered_map<std::wstring,Moved> changed;
    for(auto& row:snapshot) for(auto& m:moves) {
        auto length=m.from.size();
        if(!length || row.path.size()<length || (row.path.size()!=length && row.path[length]!=L'\\') ||
           CompareStringOrdinal(row.path.data(),int(length),m.from.data(),int(length),TRUE)!=CSTR_EQUAL) continue;
        auto next=m.to+row.path.substr(length);
        if(identity(next)==row.key) changed.emplace(row.key,Moved{row.path,std::move(next)});
        break;
    }
    if(changed.empty()) return true;
    // Проверка файла на диске уже завершена. Держим межпроцессную блокировку
    // только для записи путей, сохраняя параллельные изменения тегов.
    WriteGuard lock;
    Records rows;
    if(!lock.held || !read(root,rows)) return false;
    bool dirty=false;
    for(auto& row:rows) if(auto it=changed.find(row.key);it!=changed.end() && row.path==it->second.from) {
        row.path=std::move(it->second.to);dirty=true;
    }
    return !dirty || store(root,rows);
}
bool follow(const std::wstring& root,const std::wstring& oldPath,const std::wstring& newPath) {
    const auto key=identity(newPath);
    if(key.empty()) return false;
    WriteGuard lock;
    Records rows;
    if(!lock.held || !read(root,rows)) return false;
    for(auto& row:rows) if(row.key==key && !_wcsicmp(row.path.c_str(),oldPath.c_str())) {
        row.path=newPath;
        return store(root,rows);
    }
    return true;
}
} // namespace filetags

namespace spot {
namespace {
const char* opKey(Op op) {
    switch(op) {
    case Op::Volume:return "volume";
    case Op::Brightness:return "brightness";
    case Op::Focus:return "focus";
    case Op::Timer:return "timer";
    case Op::Watch:return "watch";
    case Op::Mute:return "mute";
    case Op::Unmute:return "unmute";
    case Op::Move:return "move";
    default:return "";
    }
}
}
bool loadRecipes(const std::wstring& root,std::vector<Recipe>& recipes) {
    recipes.clear();
    Json doc;
    if(root.empty() || !readState(root+L"\\spotlight-workflows.json",doc,64u<<10) || doc["items"].size()>maxRecipes) return false;
    std::vector<Recipe> list;
    std::set<std::wstring> names;
    for(const auto& row:doc["items"].items()) {
        Recipe r{widen(row["name"].str())};
        if(!validName(r.name) || !names.insert(r.name).second || row["steps"].size()>maxSteps) return false;
        for(const auto& v:row["steps"].items()) {
            Step s;
            for(auto op:{Op::Volume,Op::Brightness,Op::Focus,Op::Timer,Op::Watch,Op::Mute,Op::Unmute,Op::Move})
                if(v["op"].str()==opKey(op)) s.op=op;
            const auto n=v["value"].num();
            if(v["relative"].type()!=Json::Type::Bool || !v["value"].isNumber() || !(n>=-100 && n<=86400 && int(n)==n)) return false;
            s.amount=int(n);s.relative=v["relative"].boolean();
            r.steps.push_back(s);
        }
        if(!safeRecipe(r.steps)) return false;
        list.push_back(std::move(r));
    }
    recipes=std::move(list);return true;
}
bool writeRecipes(const std::wstring& root,const std::vector<Recipe>& recipes) {
    if(root.empty() || recipes.size()>maxRecipes) return false;
    std::set<std::wstring> names;
    auto list=Json::array();
    for(const auto& r:recipes) {
        if(!validName(r.name) || !safeRecipe(r.steps) || !names.insert(r.name).second) return false;
        Json row=Json::object(),steps=Json::array();
        row.set("name",Json(narrow(r.name)));
        for(const auto& s:r.steps) {
            Json item=Json::object();
            item.set("op",Json(opKey(s.op)));item.set("value",Json(s.amount));item.set("relative",Json(s.relative));
            steps.push(std::move(item));
        }
        row.set("steps",std::move(steps));list.push(std::move(row));
    }
    return writeState(root+L"\\spotlight-workflows.json",std::move(list),64u<<10);
}

namespace {
using Day=std::chrono::sys_days;
Day day(const SYSTEMTIME& t) {
    using namespace std::chrono;
    return sys_days{year{int(t.wYear)}/month{unsigned(t.wMonth)}/std::chrono::day{unsigned(t.wDay)}};
}
bool matchesDate(const FILETIME& ft,Day today,When when) {
    if(when==When::Recent) return true;
    SYSTEMTIME utc{},local{};
    if(!FileTimeToSystemTime(&ft,&utc) || !SystemTimeToTzSpecificLocalTimeEx(nullptr,&utc,&local)) return false;
    const auto ago=(today-day(local)).count();
    return when==When::Today?ago==0:when==When::Yesterday?ago==1:ago>=0 && ago<7;
}
struct File {
    uint64_t time{};
    std::wstring path;
    bool folder=false;
    unsigned tags=0;
};
bool temporary(const std::wstring& name) {
    for(auto ext:{L".crdownload",L".download",L".partial",L".part",L".tmp",L".opdownload",L".!qb",L".aria2",L".temp"})
        if(name.ends_with(ext)) return true;
    return name.starts_with(L"~$");
}
std::wstring symbols(unsigned bits) {
    std::wstring label;
    for(unsigned i=0;i<std::size(filetags::palette);++i) if(bits&(1u<<i))
        label+=(label.empty()?L"#":L"  #")+lang::tr(filetags::palette[i].label);
    return label;
}
} // namespace
Found find(const Plan& p,QueryContext c,const std::function<bool()>& cancel) {
    Found result;
    if(!p.isSearch() || cancel()) return result;
    if(!c.local.wYear) GetLocalTime(&c.local);
    const auto today=day(c.local);
    std::vector<File> best;
    constexpr size_t outputLimit=40;
    auto better=[](const File& a,const File& b){return a.time!=b.time?a.time>b.time:a.path<b.path;};
    auto add=[&](const std::wstring& path,FILETIME ft,bool dir,unsigned tags=0u) {
        File f{(uint64_t(ft.dwHighDateTime)<<32)+ft.dwLowDateTime,path,dir,tags};
        if(best.size()>=outputLimit && !better(f,best.back())) return;
        const auto pos=std::lower_bound(best.begin(),best.end(),f,better);
        if(pos!=best.end() && pos->path==path) return;
        best.insert(pos,std::move(f));
        if(best.size()>outputLimit) best.pop_back();
    };
    auto started=GetTickCount64();
    auto budget=[&]{return GetTickCount64()-started<850;};
    if(p.op==Op::Tag) {
        filetags::Records rows;
        if(!filetags::read(c.storage,rows)) {result.unavailable=true;return result;}
        const auto bits=filetags::matching(p.name);
        for(auto it=rows.rbegin();it!=rows.rend();++it) {
            if(cancel()) return {};
            if(!budget()) {result.limited=true;break;}
            if(!(it->mask&bits) || filetags::identity(it->path)!=it->key) continue;
            WIN32_FILE_ATTRIBUTE_DATA attr{};
            if(!GetFileAttributesExW(it->path.c_str(),GetFileExInfoStandard,&attr) ||
                (attr.dwFileAttributes&(FILE_ATTRIBUTE_HIDDEN|FILE_ATTRIBUTE_SYSTEM))) continue;
            add(it->path,attr.ftLastWriteTime,(attr.dwFileAttributes&FILE_ATTRIBUTE_DIRECTORY)!=0,it->mask);
        }
    } else {
        if(!c.isolated) {
            auto root=[&](const GUID& id) {
                PWSTR raw=nullptr;
                if(SUCCEEDED(SHGetKnownFolderPath(id,KF_FLAG_DONT_VERIFY,nullptr,&raw)) && raw) c.roots.emplace_back(raw);
                CoTaskMemFree(raw);
            };
            if(!p.downloads) {
                if(p.kind==Kind::Images || p.kind==Kind::Any) root(FOLDERID_Pictures);
                if(p.kind==Kind::Video || p.kind==Kind::Any) root(FOLDERID_Videos);
                if(p.kind==Kind::Audio || p.kind==Kind::Any) root(FOLDERID_Music);
            }
            root(FOLDERID_Downloads);
            if(!p.downloads){root(FOLDERID_Desktop);root(FOLDERID_Documents);}
        }
        std::deque<std::pair<std::wstring,int>> pending;
        std::set<std::wstring> visited;
        for(auto& path:c.roots) if(filetags::local(path)) pending.emplace_back(path,0);
        int scanned=0;
        while(!pending.empty() && scanned<60000 && budget()) {
            if(cancel()) return {};
            auto [dir,depth]=std::move(pending.front());pending.pop_front();
            if(dir.size()>16384 || !visited.insert(toLower(dir)).second) continue;
            WIN32_FIND_DATAW fd{};
            HANDLE cursor=FindFirstFileExW((dir+L"\\*").c_str(),FindExInfoBasic,&fd,FindExSearchNameMatch,nullptr,FIND_FIRST_EX_LARGE_FETCH);
            if(cursor==INVALID_HANDLE_VALUE) continue;
            struct End {HANDLE cursor;~End(){FindClose(cursor);}} scope{cursor};
            do {
                if(cancel()) return {};
                if(++scanned>60000 || !budget()){result.limited=true;break;}
                const auto attributes=fd.dwFileAttributes;
                if(fd.cFileName[0]==L'.' || (attributes&(FILE_ATTRIBUTE_HIDDEN|FILE_ATTRIBUTE_SYSTEM|FILE_ATTRIBUTE_OFFLINE)) ||
                   ((attributes&FILE_ATTRIBUTE_REPARSE_POINT) && IsReparseTagNameSurrogate(fd.dwReserved0))) continue;
                if(attributes&FILE_ATTRIBUTE_DIRECTORY) {
                    if(p.downloads || depth>=12) continue;
                    const auto name=toLower(fd.cFileName);
                    if(name==L"node_modules" || name==L"build" || name==L"__pycache__" || name==L"venv" || name==L"obj" || name==L"$recycle.bin") continue;
                    if(pending.size()<3072 && visited.size()<4096) pending.emplace_back(dir+L"\\"+fd.cFileName,depth+1);
                    else result.limited=true;
                    continue;
                }
                if(!matchesKind(fd.cFileName,p.kind) || !matchesDate(fd.ftLastWriteTime,today,p.when)) continue;
                const auto name=normalized(fd.cFileName);
                if(temporary(name) || (!p.name.empty() && name.find(p.name)==name.npos)) continue;
                add(dir+L"\\"+fd.cFileName,fd.ftLastWriteTime,false);
            } while(FindNextFileW(cursor,&fd));
        }
        if(!pending.empty()) result.limited=true;
    }
    for(const auto& file:best) {
        if(cancel()) return {};
        SearchItem item;
        item.kind=file.folder?SearchItem::Kind::Folder:SearchItem::Kind::File;
        item.title=file.path.substr(file.path.find_last_of(L"\\")+1);item.target=item.icon=file.path;item.system=true;
        const auto parent=file.path.substr(0,file.path.find_last_of(L"\\"));
        auto name=parent.substr(parent.find_last_of(L"\\")+1);
        FILETIME ft{DWORD(file.time),DWORD(file.time>>32)};
        SYSTEMTIME utc{},local{};
        wchar_t stamp[32]{};
        if(FileTimeToSystemTime(&ft,&utc) && SystemTimeToTzSpecificLocalTimeEx(nullptr,&utc,&local))
            swprintf_s(stamp,L"%02d.%02d.%04d  %02d:%02d",local.wDay,local.wMonth,local.wYear,local.wHour,local.wMinute);
        item.subtitle=(file.tags?symbols(file.tags)+L"   ·   ":L"")+name+L"   ·   "+stamp;
        item.detail=file.folder?L"Папка":L"Документ";item.score=1000.-result.files.size();
        result.files.push_back(std::move(item));
    }
    return result;
}
} // namespace spot
} // namespace tahoe
