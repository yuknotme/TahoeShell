#pragma once
#include "finder/FileWork.h"
#include "finder/FolderModel.h"
#include "core/Lang.h"
#include <map>
#include <set>

namespace tahoe::finder::files {
struct Less {
    bool operator()(const std::wstring& a,const std::wstring& b) const {
        return CompareStringOrdinal(a.c_str(),int(a.size()),b.c_str(),int(b.size()),TRUE)==CSTR_LESS_THAN;
    }
};
inline bool equalPath(const std::wstring& a,const std::wstring& b) {
    return a.size()==b.size() && CompareStringOrdinal(a.c_str(),int(a.size()),b.c_str(),int(b.size()),TRUE)==CSTR_EQUAL;
}
inline std::wstring join(const std::wstring& base,const std::wstring& name) {
    return base+(base.ends_with(L'\\')?L"":L"\\")+name;
}
inline std::wstring nativePath(const std::wstring& path) {return L"\\\\?\\"+path;}
struct Handle {
    HANDLE value=INVALID_HANDLE_VALUE;
    Handle()=default;
    explicit Handle(HANDLE h):value(h){}
    Handle(const Handle&)=delete;
    Handle(Handle&& other) noexcept:value(std::exchange(other.value,INVALID_HANDLE_VALUE)){}
    ~Handle(){close();}
    void close() {if(value!=INVALID_HANDLE_VALUE) CloseHandle(std::exchange(value,INVALID_HANDLE_VALUE));}
    explicit operator bool() const {return value!=INVALID_HANDLE_VALUE;}
};
struct Find {
    HANDLE value=INVALID_HANDLE_VALUE;
    ~Find(){if(value!=INVALID_HANDLE_VALUE) FindClose(value);}
};
struct Failure {std::wstring reason;};
[[noreturn]] void fail(const wchar_t* message,const std::wstring& path={});
[[noreturn]] void ioError(const std::wstring& path,DWORD code=GetLastError());
struct Context {
    const Request& request;
    const Observer& observer;
    Result result;
    Progress progress;
    ULONGLONG lastReport=0;
    size_t count=0,names=0;
    bool cancelled=false;
    void report(bool force=false);
    void account(const std::wstring& path);
    void allow(const std::wstring& path,bool folder=false) const;
    Stamp verify(const Source& source) const;
};
Stamp stamp(HANDLE handle);
Stamp info(const std::wstring& path);
bool matches(const Stamp& data,const Stamp& expected);
Handle openPlain(const std::wstring& path,DWORD access=0,DWORD sharing=FILE_SHARE_READ|FILE_SHARE_WRITE|FILE_SHARE_DELETE);
void validateDir(const std::wstring& path);
void checkVacant(const std::wstring& path);
std::wstring spareName(const std::wstring& base,const std::wstring& name,bool directory,
                       const std::set<std::wstring,Less>& reserved={});
Stamp relocate(const Source& from,const std::wstring& to);

// Лишь созданные этой операцией объекты. При ошибке удаление пустых папок
// снизу вверх, никаких рекурсивных удалений по строке пути.
struct Stage {
    std::wstring path;
    std::vector<Source> created;
    Handle lock;
    bool published=false;
    explicit Stage(const std::wstring& folder);
    Stage(const Stage&)=delete;
    ~Stage();
    void add(const std::wstring& p);
    void folder(const std::wstring& p);
    Stamp publish(const std::wstring& output,const std::wstring& to);
};
void publish(Context& ctx,Stage& stage,const std::wstring& output,const std::wstring& path);
void recycle(Context& ctx,const std::vector<Source>& sources);
void archive(Context& ctx,const std::vector<Source>& sources);
void visitTree(Context& ctx,const Source& root,std::vector<Source>& out);
void markOrigin(const std::wstring& path,const std::string& zone);
std::string origin(const std::wstring& path);
} // namespace tahoe::finder::files
