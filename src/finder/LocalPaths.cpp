#include "finder/FileInternal.h"
#include "platform/FileTags.h"

namespace tahoe::finder::files {
namespace {
uint64_t ticks(FILETIME t) {return (uint64_t(t.dwHighDateTime)<<32)|t.dwLowDateTime;}
bool missing(DWORD error) {return error==ERROR_FILE_NOT_FOUND || error==ERROR_PATH_NOT_FOUND;}
constexpr DWORD avoid=FILE_ATTRIBUTE_REPARSE_POINT|FILE_ATTRIBUTE_OFFLINE|
    FILE_ATTRIBUTE_RECALL_ON_OPEN|FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;
bool vacant(const std::wstring& path) {
    if(GetFileAttributesW(nativePath(path).c_str())!=INVALID_FILE_ATTRIBUTES) return false;
    const DWORD error=GetLastError();
    if(missing(error)) return true;
    ioError(path,error);
}
void removeOwned(const Source& source) noexcept {
    try {
        validateDir(parentOf(source.path));
        auto h=openPlain(source.path,DELETE|FILE_WRITE_ATTRIBUTES,FILE_SHARE_READ|FILE_SHARE_WRITE);
        const auto s=stamp(h.value);
        if(!source.expected.index || s.index!=source.expected.index || s.volume!=source.expected.volume ||
           s.created!=source.expected.created || s.folder()!=source.expected.folder()) return;
        if((s.attrs&FILE_ATTRIBUTE_READONLY)!=0) {
            BY_HANDLE_FILE_INFORMATION data{};
            if(!GetFileInformationByHandle(h.value,&data) || data.nNumberOfLinks!=1) return;
            FILE_BASIC_INFO basic{};
            basic.FileAttributes=s.attrs&~FILE_ATTRIBUTE_READONLY;
            if(!basic.FileAttributes) basic.FileAttributes=FILE_ATTRIBUTE_NORMAL;
            if(!SetFileInformationByHandle(h.value,FileBasicInfo,&basic,sizeof(basic))) return;
        }
        FILE_DISPOSITION_INFO erase{TRUE};
        SetFileInformationByHandle(h.value,FileDispositionInfo,&erase,sizeof(erase));
    } catch(...) {} // Оставить непризнанный объект на диске.
}
}

bool validName(std::wstring_view n) {
    if(n.empty() || n.size()>255 || n.back()==L' ' || n.back()==L'.' ||
        n.find_first_of(L"<>:\"/\\|?*")!=n.npos) return false;
    for(size_t i=0;i<n.size();++i) {
        wchar_t c=n[i];
        if(c<32 || c==127 || (c>=0x202a && c<=0x202e) || (c>=0x2066 && c<=0x2069)) return false;
        if(c>=0xd800 && c<=0xdbff) {
            if(++i==n.size() || n[i]<0xdc00 || n[i]>0xdfff) return false;
        } else if(c>=0xdc00 && c<=0xdfff) return false;
    }
    auto part=n.substr(0,n.find(L'.'));
    while(!part.empty() && part.back()==L' ') part.remove_suffix(1);
    if(part.size()>7) return true;
    std::wstring s(part);
    for(auto& c:s) if(c>=L'a' && c<=L'z') c=wchar_t(c-L'a'+L'A');
    if(s==L"NUL" || s==L"AUX" || s==L"PRN" || s==L"CON" || s==L"CONIN$" || s==L"CONOUT$" || s==L"CLOCK$") return false;
    return !(s.size()==4 && (s.starts_with(L"COM")||s.starts_with(L"LPT")) &&
             std::wstring_view(L"0123456789¹²³").find(s[3])!=s.npos);
}
bool localPath(const std::wstring& p) {
    if(p.size()>8192 || !filetags::local(p) || (p.size()>3 && p.back()==L'\\')) return false;
    size_t depth=0;
    for(size_t i=3;i<p.size();) {
        auto end=p.find(L'\\',i);
        if(++depth>128 || !validName(std::wstring_view(p).substr(i,end-i))) return false;
        if(end==p.npos) break;
        i=end+1;
    }
    return true;
}
bool containsPath(const std::wstring& parent,const std::wstring& path) {
    if(parent.empty() || path.size()<parent.size()) return false;
    return (parent.ends_with(L'\\') || parent.size()==path.size() || path[parent.size()]==L'\\') &&
        CompareStringOrdinal(parent.c_str(),int(parent.size()),path.c_str(),int(parent.size()),TRUE)==CSTR_EQUAL;
}
[[noreturn]] void fail(const wchar_t* message,const std::wstring& path) {
    auto text=lang::tr(message);
    if(!path.empty()) text+=L" · "+leafOf(path).substr(0,120);
    throw Failure{std::move(text)};
}
[[noreturn]] void ioError(const std::wstring& path,DWORD code) {
    if(missing(code)) fail(L"Объект больше не доступен",path);
    if(code==ERROR_FILE_EXISTS || code==ERROR_ALREADY_EXISTS) fail(L"Имя уже занято",path);
    if(code==ERROR_DISK_FULL || code==ERROR_HANDLE_DISK_FULL) fail(L"На диске недостаточно места",path);
    if(code==ERROR_ACCESS_DENIED || code==ERROR_WRITE_PROTECT) fail(L"Нет прав на изменение",path);
    if(code==ERROR_SHARING_VIOLATION || code==ERROR_LOCK_VIOLATION) fail(L"Объект занят другой программой",path);
    if(code==ERROR_NOT_SAME_DEVICE) fail(L"Между дисками доступно копирование",path);
    fail(L"Операция с файлом не удалась",path);
}
Handle openPlain(const std::wstring& path,DWORD access,DWORD sharing) {
    Handle h(CreateFileW(nativePath(path).c_str(),access|FILE_READ_ATTRIBUTES,sharing,nullptr,OPEN_EXISTING,
                         FILE_FLAG_BACKUP_SEMANTICS|FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!h) ioError(path);
    if(GetFileType(h.value)!=FILE_TYPE_DISK || (stamp(h.value).attrs&avoid))
        fail(L"Для ссылок и облачных файлов используйте Проводник",path);
    return h;
}
Stamp stamp(HANDLE h) {
    BY_HANDLE_FILE_INFORMATION data{};
    if(!GetFileInformationByHandle(h,&data)) fail(L"Невозможно проверить файл");
    return {(uint64_t(data.nFileIndexHigh)<<32)|data.nFileIndexLow,ticks(data.ftCreationTime),ticks(data.ftLastWriteTime),
            (uint64_t(data.nFileSizeHigh)<<32)|data.nFileSizeLow,data.dwVolumeSerialNumber,data.dwFileAttributes};
}
Stamp info(const std::wstring& p) {return stamp(openPlain(p).value);}
bool matches(const Stamp& data,const Stamp& expected) {
    if(!expected.attrs) return true; // явный ввод пути, например из CF_HDROP
    if(expected.index) return data==expected;
    return data.folder()==expected.folder() && !(expected.attrs&avoid) &&
           (!expected.created || data.created==expected.created) &&
           (!expected.written || data.written==expected.written) &&
           (data.folder() || data.bytes==expected.bytes);
}
void validateDir(const std::wstring& p) {
    if(!localPath(p)) fail(L"Укажите папку на локальном диске");
    for(size_t i=3;i<p.size();) {
        const auto end=p.find(L'\\',i);
        const auto path=p.substr(0,end);
        const auto a=GetFileAttributesW(nativePath(path).c_str());
        if(a==INVALID_FILE_ATTRIBUTES) ioError(path);
        if((a&(avoid|FILE_ATTRIBUTE_DIRECTORY))!=FILE_ATTRIBUTE_DIRECTORY)
            fail(L"Для ссылок и облачных файлов используйте Проводник",path);
        if(end==p.npos) break;
        i=end+1;
    }
}
void Context::allow(const std::wstring& path,bool folder) const {
    if(!localPath(path) || (!folder && path.size()<=3) ||
       (!request.sandbox.empty() && (!containsPath(request.sandbox,path) ||
        (!folder && equalPath(request.sandbox,path))))) fail(L"Укажите папку на локальном диске");
    validateDir(folder?path:parentOf(path));
}
Stamp Context::verify(const Source& s) const {
    allow(s.path);
    auto data=info(s.path);
    if(!matches(data,s.expected)) fail(L"Объект изменился. Обновите список",s.path);
    return data;
}
void checkVacant(const std::wstring& p) {
    if(!vacant(p)) fail(L"Имя уже занято",p);
}
std::wstring spareName(const std::wstring& base,const std::wstring& name,bool directory,
                       const std::set<std::wstring,Less>& reserved) {
    if(!validName(name)) fail(L"Недопустимое имя файла");
    auto dot=name.find_last_of(L'.');
    if(directory || dot==name.npos || !dot) dot=name.size();
    const auto ext=name.substr(dot);
    for(unsigned i=1;i<=10000;++i) {
        std::wstring candidate=name;
        if(i!=1) {
            auto suffix=L" ("+std::to_wstring(i)+L")";
            if(ext.size()+suffix.size()>=255) break;
            auto stem=name.substr(0,std::min(dot,255-ext.size()-suffix.size()));
            if(!stem.empty() && stem.back()>=0xd800 && stem.back()<=0xdbff) stem.pop_back();
            candidate=stem+suffix+ext;
        }
        auto path=join(base,candidate);
        if(path.size()>8192) break;
        if(!reserved.contains(path) && vacant(path)) return path;
    }
    fail(L"Выберите другое имя",name);
}

Stamp relocate(const Source& from,const std::wstring& to) {
    if(!localPath(to) || to.size()<=3 || !validName(leafOf(to))) fail(L"Недопустимое имя файла");
    validateDir(parentOf(from.path));
    validateDir(parentOf(to));
    auto h=openPlain(from.path,DELETE,FILE_SHARE_READ|FILE_SHARE_WRITE);
    const auto before=stamp(h.value);
    if(!matches(before,from.expected)) fail(L"Объект изменился. Обновите список",from.path);
    if(from.path==to) fail(L"Выберите другое имя",to);
    if(!equalPath(from.path,to)) checkVacant(to);
    const auto bytes=DWORD(to.size()*sizeof(wchar_t));
    std::vector<BYTE> buf(sizeof(FILE_RENAME_INFO)+bytes);
    auto* rename=reinterpret_cast<FILE_RENAME_INFO*>(buf.data());
    rename->ReplaceIfExists=FALSE;
    rename->FileNameLength=bytes;
    std::memcpy(rename->FileName,to.data(),bytes);
    if(!SetFileInformationByHandle(h.value,FileRenameInfo,rename,DWORD(buf.size()))) ioError(to);
    BY_HANDLE_FILE_INFORMATION data{};
    if(!GetFileInformationByHandle(h.value,&data)) return before;
    return stamp(h.value);
}

Stage::Stage(const std::wstring& base) {
    validateDir(base);
    GUID id{};
    wchar_t unique[40]{};
    if(FAILED(CoCreateGuid(&id)) || !StringFromGUID2(id,unique,40)) fail(L"Невозможно создать временную папку");
    path=join(base,std::wstring(L".Tahoe-")+unique);
    if(!localPath(path)) fail(L"Слишком длинный путь");
    created.reserve(32);
    if(!CreateDirectoryW(nativePath(path).c_str(),nullptr)) ioError(path);
    auto h=openPlain(path,DELETE,FILE_SHARE_READ|FILE_SHARE_WRITE);
    lock.value=std::exchange(h.value,INVALID_HANDLE_VALUE);
    FILE_BASIC_INFO basic{};
    basic.FileAttributes=FILE_ATTRIBUTE_HIDDEN;
    SetFileInformationByHandle(lock.value,FileBasicInfo,&basic,sizeof(basic));
}
Stage::~Stage() {
    if(!published) for(auto i=created.rbegin();i!=created.rend();++i) removeOwned(*i);
    if(lock) {
        FILE_DISPOSITION_INFO erase{TRUE};
        SetFileInformationByHandle(lock.value,FileDispositionInfo,&erase,sizeof(erase));
    }
}
void Stage::add(const std::wstring& p) {
    created.push_back({p,info(p)});
}
void Stage::folder(const std::wstring& p) {
    if(!containsPath(path,p) || !localPath(p)) fail(L"Слишком длинный путь");
    validateDir(parentOf(p));
    if(!CreateDirectoryW(nativePath(p).c_str(),nullptr)) ioError(p);
    add(p);
}
Stamp Stage::publish(const std::wstring& output,const std::wstring& to) {
    if(created.empty() || output!=created.front().path) fail(L"Невозможно проверить файл");
    const auto ready=info(output);
    const auto& owner=created.front().expected;
    if(!owner.index || ready.index!=owner.index || ready.volume!=owner.volume || ready.created!=owner.created)
        fail(L"Объект изменился. Обновите список",output);
    const auto data=relocate({output,ready},to);
    published=true;
    return data;
}
} // namespace tahoe::finder::files
