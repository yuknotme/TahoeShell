#include "finder/FileInternal.h"
#include "platform/Zip.h"

namespace tahoe::finder::files {
// Метка зоны сохраняется при извлечении. При сжатии не вносим в ZIP
// личные адреса загрузки из потока исходного файла.
std::string origin(const std::wstring& path) {
    Handle h(CreateFileW((nativePath(path)+L":Zone.Identifier").c_str(),GENERIC_READ,FILE_SHARE_READ,nullptr,
                         OPEN_EXISTING,FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    if(!h) {
        DWORD e=GetLastError();
        if(e==ERROR_FILE_NOT_FOUND || e==ERROR_INVALID_NAME || e==ERROR_NOT_SUPPORTED) return {};
        fail(L"Не удалось проверить метку загрузки",path);
    }
    LARGE_INTEGER size{};
    if(!GetFileSizeEx(h.value,&size) || size.QuadPart<0 || size.QuadPart>65536)
        fail(L"Не удалось проверить метку загрузки",path);
    std::string zone(size_t(size.QuadPart),'\0');
    DWORD read=0;
    if(!ReadFile(h.value,zone.data(),DWORD(zone.size()),&read,nullptr) || read!=zone.size())
        fail(L"Не удалось проверить метку загрузки",path);
    return zone;
}
void markOrigin(const std::wstring& path,const std::string& zone) {
    if(zone.empty()) return;
    Handle h(CreateFileW((nativePath(path)+L":Zone.Identifier").c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,
                         FILE_FLAG_OPEN_REPARSE_POINT,nullptr));
    DWORD n=0;
    if(!h || !WriteFile(h.value,zone.data(),DWORD(zone.size()),&n,nullptr) || n!=zone.size())
        fail(L"На этом диске не удалось сохранить метку загрузки",path);
}
namespace {
constexpr uint64_t unpackLimit=uint64_t{8}<<30;
using ZipItem=zip::Reader::Item;
using Contents=std::map<std::wstring,const ZipItem*,Less>;
std::wstring decode(const ZipItem& entry) {
    const auto& raw=entry.name;
    if(raw.empty() || raw.size()>8192 || raw.find('\0')!=raw.npos) fail(L"Недопустимое имя в архиве");
    std::wstring name(raw.size(),0);
    auto n=MultiByteToWideChar(CP_UTF8,MB_ERR_INVALID_CHARS,raw.data(),int(raw.size()),name.data(),int(name.size()));
    if(!n && !entry.utf8) n=MultiByteToWideChar(CP_OEMCP,MB_ERR_INVALID_CHARS,raw.data(),int(raw.size()),name.data(),int(name.size()));
    if(!n) fail(L"Недопустимое имя в архиве");
    name.resize(n);
    std::replace(name.begin(),name.end(),L'/',L'\\');
    if(entry.dir && name.ends_with(L'\\')) name.pop_back();
    if(name.empty() || name.ends_with(L'\\') || std::count(name.begin(),name.end(),L'\\')>=96)
        fail(L"Недопустимое имя в архиве");
    return name;
}
Contents indexArchive(Context& ctx,zip::Reader& reader) {
    Contents nodes;
    uint64_t total=0;
    for(const auto& entry:reader.items()) {
        ctx.report();
        if(entry.encrypted) fail(L"Для защищённого архива используйте другую программу");
        if(entry.link || (entry.method!=0 && entry.method!=8) || (entry.dir && entry.size))
            fail(L"ZIP содержит неподдерживаемые объекты");
        if(entry.size>unpackLimit-total || entry.packed>unpackLimit+(64u<<20)) fail(L"Распакованный архив больше 8 ГиБ");
        if(entry.method==0 && entry.packed!=entry.size) fail(L"архив повреждён.");
        total+=entry.size;
        auto path=decode(entry);
        for(size_t begin=0;begin<path.size();) {
            const auto end=path.find(L'\\',begin);
            auto segment=std::wstring_view(path).substr(begin,end-begin);
            if(!validName(segment)) fail(L"Недопустимое имя в архиве");
            const auto prefix=path.substr(0,end);
            const bool final=end==path.npos;
            auto [pos,inserted]=nodes.emplace(prefix,final?&entry:nullptr);
            if(inserted) ctx.account(prefix);
            else if(pos->first!=prefix || (final && (pos->second || !entry.dir)) ||
                    (!final && pos->second && !pos->second->dir))
                fail(L"Имена в архиве совпадают",prefix);
            else if(final) pos->second=&entry;
            if(final) break;
            begin=end+1;
        }
    }
    return nodes;
}
void extractFile(Context& ctx,Stage& stage,zip::Reader& reader,const ZipItem& member,
                 const std::wstring& target,const std::string& zone) {
    if(!containsPath(stage.path,target) || !localPath(target)) fail(L"Слишком длинный путь");
    validateDir(parentOf(target));
    Handle stream(CreateFileW(nativePath(target).c_str(),GENERIC_WRITE|FILE_READ_ATTRIBUTES,0,nullptr,CREATE_NEW,
                              FILE_ATTRIBUTE_NORMAL|FILE_FLAG_SEQUENTIAL_SCAN,nullptr));
    if(!stream) ioError(target);
    stage.created.push_back({target,stamp(stream.value)});
    const bool ok=reader.stream(member,[&](const uint8_t* bytes,size_t size) {
        DWORD n=0;
        if(!WriteFile(stream.value,bytes,DWORD(size),&n,nullptr) || n!=size) ioError(target);
        ctx.progress.done+=n;
        ctx.report(true);
        return true;
    },[&]{ctx.report();return false;});
    if(!ok) fail(L"Не удалось проверить файл в архиве",target);
    stream.close();
    markOrigin(target,zone);
    stage.created.back().expected=info(target);
}
void unpack(Context& ctx,zip::Reader& reader,const Contents& files,const Source& zip) {
    const auto& request=ctx.request;
    ctx.allow(request.folder,true);
    const auto& selected=request.member;
    if(!selected.empty() && !files.contains(selected)) fail(L"Объект больше не доступен");
    auto name=leafOf(zip.path);
    if(name.size()>4) name.resize(name.size()-4);
    if(!validName(name)) name=lang::tr(L"Архив");
    const auto destination=spareName(request.folder,name,true);
    const auto zone=origin(zip.path);
    auto include=[&](const std::wstring& key){return selected.empty() || containsPath(selected,key);};
    for(const auto& [key,member]:files) if(include(key)) {
        ctx.progress.total+=member?member->size:0;
        ++ctx.progress.count;
    }
    ULARGE_INTEGER space{};
    if(GetDiskFreeSpaceExW(request.folder.c_str(),&space,nullptr,nullptr) && space.QuadPart<ctx.progress.total)
        fail(L"На диске недостаточно места");
    ctx.progress.planning=false;
    Stage stage(request.folder);
    const auto output=join(stage.path,L"content");
    stage.folder(output);
    const size_t trim=selected.find_last_of(L'\\')+1;
    for(auto& [key,member]:files) if(include(key)) {
        const auto target=join(output,key.substr(trim));
        ctx.progress.name=leafOf(target);
        ctx.report();
        if(!member || member->dir) stage.folder(target);
        else extractFile(ctx,stage,reader,*member,target,zone);
        ++ctx.progress.files;
    }
    publish(ctx,stage,output,destination);
}

void compress(Context& ctx,const std::vector<Source>& sources) {
    const auto& r=ctx.request;
    ctx.allow(r.folder,true);
    std::vector<Source> tree;
    std::vector<std::wstring> paths;
    for(const auto& s:sources) {
        auto data=ctx.verify(s);
        if(data.folder() && containsPath(s.path,r.folder)) fail(L"Нельзя поместить папку внутрь себя",s.path);
        visitTree(ctx,{s.path,data},tree);
        paths.push_back(s.path);
    }
    std::string zone;
    for(auto& s:tree) if(!s.expected.folder()) {
        auto one=origin(s.path);
        if(!one.empty()) {
            if(one.find("ZoneId=4")!=one.npos) zone="[ZoneTransfer]\r\nZoneId=4\r\n";
            else if(zone.empty()) zone="[ZoneTransfer]\r\nZoneId=3\r\n";
        }
        ctx.report();
    }
    ctx.progress.planning=false;
    ctx.progress.count=tree.size();
    const auto dest=spareName(r.folder,r.name,false);
    Stage stage(r.folder);
    auto output=join(stage.path,L"content.zip");
    zip::Progress z;
    z.requireNew=z.plainOnly=true;
    // Freeze the accepted tree. A second enumeration must not pick up new children or
    // silently include a different file that was substituted after the origin scan.
    std::map<std::wstring_view,const Stamp*> planned;
    for(const auto& s:tree) planned.emplace(s.path,&s.expected);
    size_t checked=0;
    z.verify=[&](const std::wstring& path,HANDLE opened) {
        const auto it=planned.find(path);
        if(it==planned.end()) return false;
        if(opened) return matches(stamp(opened),*it->second);
        validateDir(parentOf(path));
        ++checked;
        return matches(info(path),*it->second);
    };
    z.update=[&](uint64_t done,uint64_t total,const std::wstring& name) {
        ctx.progress.done=done;ctx.progress.total=total;ctx.progress.name=name;
    };
    z.cancelled=[&] {
        try {ctx.report();return false;} catch(...) {return true;}
    };
    std::wstring error;
    ctx.report(true);
    if(!zip::create(output,paths,z,error)) throw Failure{error};
    stage.add(output);
    if(checked!=tree.size()) fail(L"Объект изменился. Обновите список");
    markOrigin(output,zone);
    for(auto& s:tree) {
        if(!matches(info(s.path),s.expected)) fail(L"Объект изменился. Обновите список",s.path);
        ctx.report();
    }
    publish(ctx,stage,output,dest);
}
}
void archive(Context& ctx,const std::vector<Source>& sources) {
    if(ctx.request.kind==Kind::Compress) return compress(ctx,sources);
    if(sources.size()!=1) fail(L"Выберите один ZIP-архив");
    Source zip=sources.front();
    zip.expected=ctx.verify(zip);
    if(zip.expected.folder() || zip.path.size()<5 || _wcsicmp(zip.path.c_str()+zip.path.size()-4,L".zip"))
        fail(L"Выберите один ZIP-архив");
    auto keep=openPlain(zip.path,GENERIC_READ,FILE_SHARE_READ);
    if(!matches(stamp(keep.value),zip.expected)) fail(L"Объект изменился. Обновите список",zip.path);
    zip::Reader reader;
    std::wstring error;
    if(!reader.open(zip.path,error,true)) throw Failure{error};
    const auto contents=indexArchive(ctx,reader);
    if(ctx.request.kind==Kind::Extract) return unpack(ctx,reader,contents,zip);
    auto catalog=std::make_shared<Catalog>();
    catalog->archive=zip;
    for(const auto& [path,item]:contents) {
        const auto bytes=item?item->size:0;
        catalog->items.push_back({path,bytes,!item || item->dir});
        catalog->bytes+=bytes;
    }
    ctx.result.catalog=std::move(catalog);
}
} // namespace tahoe::finder::files
