#include "platform/SteamTransfers.h"
#include <charconv>
#include <set>

namespace tahoe {
namespace {
constexpr size_t maxManifest=2u<<20, maxLibraries=12, maxApps=4096;
bool decimal(std::string_view input,uint64_t& number) {
    if(input.empty() || input.size()>20) return false;
    auto end=input.data()+input.size();
    auto result=std::from_chars(input.data(),end,number);
    return result.ec==std::errc() && result.ptr==end;
}
bool same(std::string_view a,std::string_view b) {
    return a.size()==b.size() && !a.empty() && !_strnicmp(a.data(),b.data(),a.size());
}
// Подмножество текстового KeyValues. Не принимаем обрыв документа,
// дубликаты известных полей и попытки подменить поля из вложенного раздела.
struct Reader {
    std::string_view data;
    size_t i=0;
    std::string parts[12];
    void spaces() {
        for(;;) {
            while(i<data.size() && (data[i]==' ' || data[i]=='\t' || data[i]=='\r' || data[i]=='\n')) ++i;
            if(data.substr(i,2)!="//") return;
            while(i<data.size() && data[i]!='\n') ++i;
        }
    }
    bool value(std::string& out) {
        spaces();
        out.clear();
        if(i>=data.size() || data[i++]!='"') return false;
        while(i<data.size()) {
            char c=data[i++];
            if(c=='"') return true;
            if(c=='\\' && i<data.size() && (data[i]=='\\' || data[i]=='"')) c=data[i++];
            if(static_cast<unsigned char>(c)<32 || out.size()>=4096) return false;
            out.push_back(c);
        }
        return false;
    }
    template<class Visitor> bool block(unsigned depth, Visitor& visit) {
        if(depth>=std::size(parts)) return false;
        spaces();
        if(i==data.size() || data[i++]!='{') return false;
        std::string v;
        for (;;) {
            spaces();
            if(i==data.size()) return false;
            if(data[i]=='}') {++i;return true;}
            if(!value(parts[depth])) return false;
            spaces();
            if(i<data.size() && data[i]=='{') {
                if(!block(depth+1,visit)) return false;
            } else if(!value(v) || !visit(depth,parts,v)) return false;
        }
    }
    template<class Visitor> bool read(const char* name, Visitor visit) {
        if(data.size()>maxManifest || data.find('\0')!=data.npos) return false;
        if(data.starts_with("\xef\xbb\xbf")) i=3;
        if(!value(parts[0]) || !same(parts[0],name) || !block(1,visit)) return false;
        spaces();
        return i==data.size();
    }
};
bool absoluteLocalName(std::wstring_view folder) {
    if(folder.size()<3 || folder.size()>1024 || folder[1]!=L':' || folder[2]!=L'\\' ||
       !((folder[0]>=L'A' && folder[0]<=L'Z') || (folder[0]>=L'a' && folder[0]<=L'z')) ||
       folder.find_first_of(L":/*?\"<>|",2)!=folder.npos) return false;
    for(size_t i=3;i<folder.size();) {
        size_t slash=folder.find(L'\\',i);
        auto part=folder.substr(i,slash-i);
        if (part.empty() || part.back()==L'.' || part.back()==L' ') return false;
        if (slash==folder.npos) break;
        i=slash+1;
    }
    return true;
}
bool localDirectory(const std::wstring& directory) {
    if(!absoluteLocalName(directory) || GetDriveTypeW(directory.substr(0,3).c_str())!=DRIVE_FIXED) return false;
    for(size_t i=3;i<directory.size();) {
        auto n=directory.find(L'\\',i);
        auto attr=GetFileAttributesW(directory.substr(0,n).c_str());
        if (attr==INVALID_FILE_ATTRIBUTES || !(attr&FILE_ATTRIBUTE_DIRECTORY) || (attr&FILE_ATTRIBUTE_REPARSE_POINT)) return false;
        if(n==directory.npos) break;
        i=n+1;
    }
    return true;
}
std::string readSmall(const std::wstring& path) {
    HANDLE h=CreateFileW(path.c_str(),GENERIC_READ,FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE,nullptr,OPEN_EXISTING,
                         FILE_FLAG_OPEN_REPARSE_POINT|FILE_FLAG_SEQUENTIAL_SCAN,nullptr);
    if(h==INVALID_HANDLE_VALUE) return {};
    struct Guard {HANDLE h; ~Guard(){CloseHandle(h);}} guard{h};
    BY_HANDLE_FILE_INFORMATION info{};
    if (!GetFileInformationByHandle(h,&info) || (info.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) ||
        info.nFileSizeHigh || info.nFileSizeLow>maxManifest || !info.nFileSizeLow) return {};
    std::string data(info.nFileSizeLow,'\0');
    DWORD n=0;
    if(!ReadFile(h,data.data(),info.nFileSizeLow,&n,nullptr) || n!=info.nFileSizeLow) return {};
    return data;
}
std::wstring root() {
    wchar_t folder[1025]{};
    DWORD size=sizeof(folder);
    if(RegGetValueW(HKEY_CURRENT_USER,L"Software\\Valve\\Steam",L"SteamPath",RRF_RT_REG_SZ,nullptr,folder,&size)!=ERROR_SUCCESS) return {};
    return folder;
}
std::wstring clean(std::wstring s) {
    std::replace(s.begin(),s.end(),L'/',L'\\');
    while (s.size()>3 && s.back()==L'\\') s.pop_back();
    return s;
}
} // namespace

std::optional<SteamTransfers::Manifest> SteamTransfers::manifest(std::string_view input) {
    Manifest m;
    unsigned used=0;
    const bool ok=Reader{input}.read("AppState",[&](unsigned depth, const auto& keys,const std::string& value) {
        if(depth!=1) return true;
        const auto& k=keys[1];
        const unsigned bit=same(k,"appid")?1:same(k,"StateFlags")?2:same(k,"BytesDownloaded")?4:
                           same(k,"BytesToDownload")?8:same(k,"name")?16:0;
        if(!bit) return true;
        if(used&bit) return false;
        used|=bit;
        if(bit==16) {
            if(value.size()<=512) m.name=widen(value);
            return true;
        }
        uint64_t v=0;
        if(!decimal(value,v)) return false;
        if(bit==4) m.bytes=v;
        else if(bit==8) m.total=v;
        else if(v>UINT32_MAX) return false;
        else if(bit==1) m.app=uint32_t(v);
        else m.flags=uint32_t(v);
        return true;
    });
    if(!ok || !m.app || !(used&2) || (m.flags!=4 && ((used&12)!=12 || m.bytes>m.total))) return {};
    if(m.name.empty()) m.name=L"Steam "+std::to_wstring(m.app);
    return m;
}
std::vector<std::wstring> SteamTransfers::folders(std::string_view input) {
    std::vector<std::wstring> result;
    if(!Reader{input}.read("libraryfolders",[&](unsigned depth,const auto& keys,const std::string& value){
        uint64_t index=0;
        if(depth==2 && decimal(keys[1],index) && same(keys[2],"path") && result.size()<maxLibraries) {
            auto folder=clean(widen(value));
            if(absoluteLocalName(folder)) result.push_back(std::move(folder));
        }
        return true;
    })) result.clear();
    return result;
}

void SteamTransfers::start(HWND target,std::wstring folder) {
    stop();
    target_=target;
    stop_=CreateEventW(nullptr,TRUE,FALSE,nullptr);
    if(!stop_) return;
    try {
        worker_=std::thread([this,dir=std::move(folder)]() mutable {
            SetThreadDescription(GetCurrentThread(),L"TahoeShell Steam libraries");
            try {run(std::move(dir));} catch (...) {}
            ready_=false;
        });
    } catch (...) {stop();}
}
void SteamTransfers::stop() {
    if(stop_) SetEvent(stop_);
    if(worker_.joinable()) worker_.join();
    if(stop_) CloseHandle(stop_);
    stop_=nullptr; target_=nullptr;
    std::lock_guard lock(mutex_);
    queue_.clear();posted_=false;
}
void SteamTransfers::publish(const DownloadItem& d) {
    std::lock_guard lock(mutex_);
    auto existing=std::find_if(queue_.begin(),queue_.end(),[&](auto& x){return x.key==d.key;});
    if(existing!=queue_.end()) *existing=d;
    else {
        if(queue_.size()>=128) queue_.erase(queue_.begin());
        queue_.push_back(d);
    }
    if(!posted_ && target_) posted_=PostMessageW(target_,WM_APP_DOWNLOAD,1,0)!=FALSE;
}
std::vector<DownloadItem> SteamTransfers::take() {
    std::lock_guard lock(mutex_);
    posted_=false;
    return std::move(queue_);
}
void SteamTransfers::scan(const std::wstring& path,Library& lib,unsigned epoch) {
    if(!localDirectory(path)) return;
    WIN32_FIND_DATAW info{};
    HANDLE h=FindFirstFileExW((path+L"\\appmanifest_*.acf").c_str(),FindExInfoBasic,&info,FindExSearchNameMatch,nullptr,FIND_FIRST_EX_LARGE_FETCH);
    if(h!=INVALID_HANDLE_VALUE) {
        struct Guard {HANDLE h;~Guard(){FindClose(h);}} guard{h};
        do {
            if(WaitForSingleObject(stop_,0)==WAIT_OBJECT_0) return;
            if((info.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) ||
               info.nFileSizeHigh || info.nFileSizeLow>maxManifest) continue;
            const std::wstring file=info.cFileName;
            if(file.size()<17 || file.size()>26 || !file.starts_with(L"appmanifest_") || !file.ends_with(L".acf")) continue;
            if(!lib.contains(file) && lib.size()>=maxApps) continue;
            auto& st=lib[file];
            st.epoch=epoch;
            const auto stamp=(uint64_t(info.ftLastWriteTime.dwHighDateTime)<<32)|info.ftLastWriteTime.dwLowDateTime;
            if(st.stamp==stamp && st.size==info.nFileSizeLow) continue;
            const auto raw=readSmall(path+L"\\"+file);
            auto parsed=manifest(raw);
            if(!parsed || file!=L"appmanifest_"+std::to_wstring(parsed->app)+L".acf") continue;
            const auto& m=*parsed;
            auto& item=st.item;
            const auto now=GetTickCount64();
            auto previous=item.bytes;
            if(item.key.empty()) {
                item.key=L"steam:"+std::to_wstring(m.app);
                item.steam=true;
            }
            st.size=info.nFileSizeLow;
            st.stamp=stamp;
            if(m.flags==4 || !m.total) {
                if(st.active) {
                    DownloadItem final=item;
                    final.done=m.flags==4;
                    final.gone=!final.done;
                    if(final.done) final.bytes=final.total;
                    publish(final);
                }
                item.bytes=item.total=item.changedAt=0;
                st.speed={};st.active=false;
                continue;
            }
            if(m.bytes<previous || (item.total && item.total!=m.total)) {
                st.speed={};
                if(st.active) {
                    auto gone=item;gone.gone=true;publish(gone);
                    st.active=false;
                }
            }
            item.name=m.name;item.bytes=m.bytes;item.total=m.total;
            st.speed.sample(item,now);
            if(epoch>1 && m.bytes>previous) {
                item.changedAt=now;
                st.active=true;
                publish(item);
            }
        } while(FindNextFileW(h,&info));
        if(GetLastError()!=ERROR_NO_MORE_FILES) return;
    } else if(GetLastError()!=ERROR_FILE_NOT_FOUND) return;
    std::erase_if(lib,[&](const auto& pair) {
        auto& t=pair.second;
        if(t.epoch==epoch) return false;
        if(t.active) {auto gone=t.item;gone.gone=true;publish(gone);}
        return true;
    });
}
void SteamTransfers::run(std::wstring folder) {
    if(folder.empty()) folder=root();
    folder=clean(std::move(folder));
    if (!localDirectory(folder+L"\\steamapps")) return;
    auto libraries=folders(readSmall(folder+L"\\steamapps\\libraryfolders.vdf"));
    libraries.insert(libraries.begin(),folder);
    struct Waits {
        HANDLE values[maxLibraries+1]{};
        DWORD count=1;
        ~Waits(){for(DWORD i=1;i<count;++i) FindCloseChangeNotification(values[i]);}
    } waits;
    waits.values[0]=stop_;
    struct Dir { std::wstring path; Library files; unsigned epoch=0; };
    std::vector<Dir> dirs;
    std::set<std::wstring> seen;
    for(auto& dir:libraries) {
        if(WaitForSingleObject(stop_,0)==WAIT_OBJECT_0) return;
        if(dirs.size()==maxLibraries) break;
        auto path=dir+L"\\steamapps";
        if(!seen.insert(toLower(path)).second || !localDirectory(path)) continue;
        HANDLE watch=FindFirstChangeNotificationW(path.c_str(),FALSE,FILE_NOTIFY_CHANGE_FILE_NAME|FILE_NOTIFY_CHANGE_SIZE|FILE_NOTIFY_CHANGE_LAST_WRITE);
        if(watch==INVALID_HANDLE_VALUE) continue;
        waits.values[waits.count++]=watch;
        dirs.push_back({path});
    }
    if(dirs.empty()) return;
    auto refresh=[&](Dir& dir) {scan(dir.path,dir.files,++dir.epoch);};
    for(auto& dir:dirs) refresh(dir);
    ready_=true;
    for (;;) {
        const DWORD index=WaitForMultipleObjects(waits.count,waits.values,FALSE,INFINITE);
        if(!index || index>=waits.count) return;
        // Склеиваем серию атомарных замен, перевзводим до чтения, чтобы не пропустить следующий пакет.
        if(WaitForSingleObject(stop_,400)!=WAIT_TIMEOUT) return;
        for(DWORD i=1;i<waits.count;++i) {
            if(i!=index && WaitForSingleObject(waits.values[i],0)!=WAIT_OBJECT_0) continue;
            if(!FindNextChangeNotification(waits.values[i])) return;
            refresh(dirs[i-1]);
        }
    }
}
} // namespace tahoe
