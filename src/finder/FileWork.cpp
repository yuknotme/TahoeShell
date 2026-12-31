#include "finder/FileInternal.h"
#include "platform/FileTags.h"
#include <limits>

namespace tahoe::finder::files {
void Context::report(bool force) {
    if(cancelled) throw Failure{};
    if(!observer) return;
    const auto now=GetTickCount64();
    if(force || now-lastReport>=16) {
        lastReport=now;
        if(!observer(progress)) {cancelled=true;throw Failure{};}
    }
}
void Context::account(const std::wstring& path) {
    if(++count>maxObjects || (names+=path.size())>maxNames) fail(L"Слишком много объектов для одной операции");
}
size_t Receipt::cost() const {
    size_t n=sizeof(Receipt)+proof.capacity()*sizeof(Source)+changes.capacity()*sizeof(Change);
    for(auto& c:changes) n+=sizeof(wchar_t)*(c.before.capacity()+c.after.capacity());
    for(auto& p:proof) n+=sizeof(wchar_t)*p.path.capacity();
    return n;
}
void visitTree(Context& ctx,const Source& root,std::vector<Source>& out) {
    ctx.account(root.path);
    ctx.report();
    auto s=info(root.path);
    if(!matches(s,root.expected)) fail(L"Объект изменился. Обновите список",root.path);
    out.push_back({root.path,s});
    if(!s.folder()) {
        if(s.bytes>UINT64_MAX-ctx.progress.total) fail(L"Слишком большой размер файлов");
        ctx.progress.total+=s.bytes;
        return;
    }
    auto guard=openPlain(root.path,0,FILE_SHARE_READ|FILE_SHARE_WRITE);
    WIN32_FIND_DATAW data{};
    Find found{FindFirstFileExW(nativePath(join(root.path,L"*")).c_str(),FindExInfoBasic,&data,FindExSearchNameMatch,nullptr,0)};
    if(found.value==INVALID_HANDLE_VALUE) {
        if(GetLastError()!=ERROR_FILE_NOT_FOUND) ioError(root.path);
        return;
    }
    do {
        std::wstring name=data.cFileName;
        if(name==L"." || name==L"..") continue;
        const auto path=join(root.path,name);
        if(!localPath(path)) fail(L"Недопустимое имя файла",path);
        visitTree(ctx,{path},out);
    } while(FindNextFileW(found.value,&data));
    if(GetLastError()!=ERROR_NO_MORE_FILES) ioError(root.path);
}
void publish(Context& ctx,Stage& stage,const std::wstring& output,const std::wstring& path) {
    auto& history=ctx.result.undo;
    if(history) {
        if(stage.created.size()>4096 || history->proof.size()+stage.created.size()>4096) history.reset();
        else {
            size_t used=history->cost();
            for(const auto& entry:stage.created) {
                used+=sizeof(Source)+sizeof(wchar_t)*(entry.path.size()+path.size()-output.size());
                if(used>maxHistoryBytes) {history.reset();break;}
                const auto data=info(entry.path);
                if(!data.index || data.index!=entry.expected.index || data.volume!=entry.expected.volume ||
                   data.created!=entry.expected.created) fail(L"Объект изменился. Обновите список",entry.path);
                history->proof.push_back({path+entry.path.substr(output.size()),data});
                ctx.report();
            }
        }
    }
    ctx.report(true);
    auto s=stage.publish(output,path);
    ctx.result.changes.push_back({{},path,s});
    if(history) history->proof[history->proof.size()-stage.created.size()].expected=s;
}
namespace {
struct Transfer {
    Context& ctx;
    uint64_t base,size;
    Stamp output{};
};
DWORD CALLBACK copying(LARGE_INTEGER,LARGE_INTEGER now,LARGE_INTEGER,LARGE_INTEGER,DWORD,DWORD,HANDLE,HANDLE target,LPVOID cookie) {
    auto& job=*static_cast<Transfer*>(cookie);
    try {
        if(!job.output.index && target && target!=INVALID_HANDLE_VALUE) job.output=stamp(target);
        job.ctx.progress.done=job.base+std::min(job.size,uint64_t(now.QuadPart));
        job.ctx.report();
        return PROGRESS_CONTINUE;
    } catch(...) {return PROGRESS_CANCEL;}
}
void copyOne(Context& ctx,Stage& stage,const Source& src,const std::wstring& dst) {
    if(!localPath(dst) || !containsPath(stage.path,dst)) fail(L"Слишком длинный путь");
    validateDir(parentOf(src.path));
    validateDir(parentOf(dst));
    auto read=openPlain(src.path,GENERIC_READ,FILE_SHARE_READ);
    if(!matches(stamp(read.value),src.expected)) fail(L"Объект изменился. Обновите список",src.path);
    Transfer args{ctx,ctx.progress.done,src.expected.bytes};
    if(!CopyFileExW(nativePath(src.path).c_str(),nativePath(dst).c_str(),copying,&args,nullptr,
        COPY_FILE_FAIL_IF_EXISTS|COPY_FILE_COPY_SYMLINK)) {
        auto e=GetLastError();
        if(args.output.index) stage.created.push_back({dst,args.output});
        if(ctx.cancelled) throw Failure{};
        ioError(src.path,e);
    }
    stage.add(dst);
    if(stage.created.back().expected.bytes!=src.expected.bytes || !matches(stamp(read.value),src.expected))
        fail(L"Объект изменился. Обновите список",src.path);
    ctx.progress.done=args.base+args.size;
}
void copyTree(Context& ctx,const std::vector<Source>& tree,const std::wstring& target) {
    Stage stage(parentOf(target));
    auto output=join(stage.path,L"content");
    for(const auto& src:tree) {
        ctx.progress.name=leafOf(src.path);
        ctx.report();
        const auto path=output+src.path.substr(tree.front().path.size());
        if(src.expected.folder()) stage.folder(path);
        else copyOne(ctx,stage,src,path);
        ++ctx.progress.files;
    }
    // Содержимое исходной папки могло измениться во время долгого копирования.
    for(size_t i=tree.size();i--;) if(tree[i].expected.folder()) {
        const auto& s=tree[i];
        if(!matches(info(s.path),s.expected)) fail(L"Объект изменился. Обновите список",s.path);
        const auto dest=output+s.path.substr(tree.front().path.size());
        auto h=openPlain(dest,FILE_WRITE_ATTRIBUTES);
        const FILETIME written{DWORD(s.expected.written),DWORD(s.expected.written>>32)};
        SetFileTime(h.value,nullptr,nullptr,&written);
        ctx.report();
    }
    publish(ctx,stage,output,target);
}
void newFolder(Context& ctx) {
    const auto& r=ctx.request;
    ctx.allow(r.folder,true);
    if(!validName(r.name)) fail(L"Недопустимое имя файла");
    const auto out=join(r.folder,r.name);
    checkVacant(out);
    Stage stage(r.folder);
    auto temp=join(stage.path,L"content");
    stage.folder(temp);
    publish(ctx,stage,temp,out);
}
void checkSelection(Context& ctx,std::vector<Source>& inputs) {
    if(inputs.empty() || inputs.size()>maxSelection) fail(L"Выберите от 1 до 1024 объектов");
    size_t length=0;
    std::set<std::wstring,Less> names;
    for(auto& source:inputs) {
        if((length+=source.path.size())>maxNames) fail(L"Слишком много объектов для одной операции");
        ctx.report();
        source.expected=ctx.verify(source);
        if(!names.emplace(source.path).second) fail(L"Объект выбран дважды",source.path);
    }
    for(auto& path:names) {
        for(auto p=parentOf(path);!p.empty();p=parentOf(p))
            if(names.contains(p)) fail(L"Выберите папку или её содержимое",p);
    }
}

void transfer(Context& ctx,const std::vector<Source>& sources,bool undo=false) {
    const auto& r=ctx.request;
    const bool moving=undo || r.kind==Kind::Move || r.kind==Kind::Rename;
    if(r.kind==Kind::Rename && (sources.size()!=1 || !validName(r.name))) fail(L"Недопустимое имя файла");
    std::set<std::wstring,Less> names;
    std::vector<std::wstring> targets;
    std::vector<std::vector<Source>> trees;
    for(size_t i=0;i<sources.size();++i) {
        const auto& src=sources[i];
        const auto base=undo?parentOf(r.undo->changes[i].before):
            (r.kind==Kind::Duplicate || r.kind==Kind::Rename)?parentOf(src.path):r.folder;
        ctx.allow(base,true);
        if(src.expected.folder() && containsPath(src.path,base)) fail(L"Нельзя поместить папку внутрь себя",src.path);
        if(moving && towupper(base[0])!=towupper(src.path[0])) fail(L"Между дисками доступно копирование");
        if(r.kind==Kind::Move && equalPath(parentOf(src.path),base)) fail(L"Объект уже в этой папке",src.path);
        std::wstring target;
        if(undo || r.kind==Kind::Rename) {
            target=undo?r.undo->changes[i].before:join(base,r.name);
            ctx.allow(target);
            if(!equalPath(target,src.path)) checkVacant(target);
        } else target=spareName(base,leafOf(src.path),src.expected.folder(),names);
        if(!names.emplace(target).second) fail(L"Имя уже занято",target);
        targets.push_back(std::move(target));
        if(!moving) {
            trees.emplace_back();
            visitTree(ctx,src,trees.back());
        }
    }
    ctx.progress.count=moving?sources.size():ctx.count;
    ctx.progress.planning=false;
    for(size_t i=0;i<sources.size();++i) {
        const auto& src=sources[i];
        ctx.progress.name=leafOf(src.path);
        ctx.report(true);
        if(!moving) copyTree(ctx,trees[i],targets[i]);
        else {
            auto data=relocate(src,targets[i]);
            ctx.result.changes.push_back({src.path,targets[i],data});
            ++ctx.progress.files;
        }
    }
}
void undoSaved(Context& ctx) {
    const auto& saved=ctx.request.undo;
    if(!saved || saved->changes.empty() || saved->changes.size()>maxSelection || saved->cost()>maxHistoryBytes)
        fail(L"Отменять нечего");
    std::vector<Source> inputs;
    for(auto& change:saved->changes) {
        if(!change.stamp.index) fail(L"Невозможно проверить файл");
        inputs.push_back({change.after,change.stamp});
    }
    checkSelection(ctx,inputs);
    if(saved->relocating()) return transfer(ctx,inputs,true);
    std::vector<Source> proof;
    for(auto& source:inputs) visitTree(ctx,source,proof);
    if(proof.empty() || proof.size()!=saved->proof.size()) fail(L"Содержимое папки изменилось. Отмена остановлена");
    std::map<std::wstring,Stamp,Less> index;
    for(const auto& src:saved->proof) index.emplace(src.path,src.expected);
    for(const auto& src:proof) {
        auto i=index.find(src.path);
        if(i==index.end() || !src.expected.index || i->second!=src.expected)
            fail(L"Содержимое папки изменилось. Отмена остановлена",src.path);
    }
    ctx.report(true);
    recycle(ctx,inputs);
}
void work(Context& ctx) {
    const auto& r=ctx.request;
    ctx.report(true);
    if(r.kind==Kind::Undo) return undoSaved(ctx);
    if(r.kind!=Kind::Trash && r.kind!=Kind::Inspect) {
        ctx.result.undo=std::make_shared<Receipt>();
        ctx.result.undo->kind=r.kind;
    }
    if(r.kind==Kind::Folder) return newFolder(ctx);
    auto inputs=r.inputs;
    checkSelection(ctx,inputs);
    if(r.kind==Kind::Trash) return recycle(ctx,inputs);
    if(r.kind==Kind::Inspect || r.kind==Kind::Compress || r.kind==Kind::Extract) return archive(ctx,inputs);
    transfer(ctx,inputs);
}
}
Result perform(const Request& request,const Observer& observer) {
    Context ctx{request,observer};
    auto& out=ctx.result;
    try {
        out.changes.reserve(std::min(maxSelection,request.inputs.size()+1));
        work(ctx);
        out.ok=true;
    } catch(Failure& failure) {
        out.error=std::move(failure.reason);
    } catch(...) {out.error=lang::tr(L"Операция с файлом не удалась");}
    out.cancelled=ctx.cancelled;
    out.partial=!out.ok && !out.changes.empty();
    if(out.ok && out.undo && !out.changes.empty()) {
        out.undo->changes=out.changes;
        if(out.undo->cost()>maxHistoryBytes ||
           std::any_of(out.changes.begin(),out.changes.end(),[](auto& c){return !c.stamp.index;})) out.undo.reset();
    } else out.undo.reset();
    if(!request.storage.empty()) {
        try {
            std::vector<filetags::Moved> moved;
            for(auto& c:out.changes) if(!c.before.empty() && !c.after.empty()) moved.push_back({c.before,c.after});
            out.refreshTags=!filetags::followMoves(request.storage,moved);
        } catch(...) {out.refreshTags=true;}
    }
    return std::move(out);
}
} // namespace tahoe::finder::files
