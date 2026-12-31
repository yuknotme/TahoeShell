#include "finder/FileInternal.h"
#include <wrl/implements.h>

namespace tahoe::finder::files {
namespace {
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;
using Microsoft::WRL::ClassicCom;
struct RecycleSink final : RuntimeClass<RuntimeClassFlags<ClassicCom>,IFileOperationProgressSink> {
    Source source;
    bool recycled=false;
    HRESULT STDMETHODCALLTYPE PreDeleteItem(DWORD flags,IShellItem* item) override {
        if(!(flags&TSF_DELETE_RECYCLE_IF_POSSIBLE) || !item) return E_ABORT;
        PWSTR p=nullptr;
        if(FAILED(item->GetDisplayName(SIGDN_FILESYSPATH,&p)) || !p) return E_ABORT;
        HRESULT answer=E_ABORT;
        try {
            validateDir(parentOf(source.path));
            if(equalPath(source.path,p) && matches(info(source.path),source.expected)) answer=S_OK;
        } catch(...) {}
        CoTaskMemFree(p);
        return answer;
    }
    HRESULT STDMETHODCALLTYPE PostDeleteItem(DWORD,IShellItem*,HRESULT status,IShellItem*) override {
        recycled=status==S_OK;
        return recycled?S_OK:E_ABORT;
    }
    HRESULT STDMETHODCALLTYPE StartOperations() override {return S_OK;}
    HRESULT STDMETHODCALLTYPE FinishOperations(HRESULT) override {return S_OK;}
    HRESULT STDMETHODCALLTYPE PreRenameItem(DWORD,IShellItem*,LPCWSTR) override {return E_ABORT;}
    HRESULT STDMETHODCALLTYPE PostRenameItem(DWORD,IShellItem*,LPCWSTR,HRESULT,IShellItem*) override {return E_ABORT;}
    HRESULT STDMETHODCALLTYPE PreMoveItem(DWORD,IShellItem*,IShellItem*,LPCWSTR) override {return E_ABORT;}
    HRESULT STDMETHODCALLTYPE PostMoveItem(DWORD,IShellItem*,IShellItem*,LPCWSTR,HRESULT,IShellItem*) override {return E_ABORT;}
    HRESULT STDMETHODCALLTYPE PreCopyItem(DWORD,IShellItem*,IShellItem*,LPCWSTR) override {return E_ABORT;}
    HRESULT STDMETHODCALLTYPE PostCopyItem(DWORD,IShellItem*,IShellItem*,LPCWSTR,HRESULT,IShellItem*) override {return E_ABORT;}
    HRESULT STDMETHODCALLTYPE PreNewItem(DWORD,IShellItem*,LPCWSTR) override {return E_ABORT;}
    HRESULT STDMETHODCALLTYPE PostNewItem(DWORD,IShellItem*,LPCWSTR,LPCWSTR,DWORD,HRESULT,IShellItem*) override {return E_ABORT;}
    HRESULT STDMETHODCALLTYPE UpdateProgress(UINT,UINT) override {return S_OK;}
    HRESULT STDMETHODCALLTYPE ResetTimer() override {return S_OK;}
    HRESULT STDMETHODCALLTYPE PauseTimer() override {return S_OK;}
    HRESULT STDMETHODCALLTYPE ResumeTimer() override {return S_OK;}
};
}
void recycle(Context& ctx,const std::vector<Source>& sources) {
    const auto& r=ctx.request;
    const bool isolated=!r.sandbox.empty();
    std::vector<ComPtr<RecycleSink>> guards;
    std::vector<std::wstring> paths;
    ComPtr<IFileOperation> op;
    // Windows всё равно должна предупредить при невозможности восстановления.
    // Перед каждым удалением требуем также флаг Корзины в PreDeleteItem.
    constexpr DWORD flags=FOFX_RECYCLEONDELETE|FOF_ALLOWUNDO|FOFX_ADDUNDORECORD|
        FOF_NOCONFIRMATION|FOF_WANTNUKEWARNING|FOF_NOERRORUI|FOFX_EARLYFAILURE|FOF_SILENT;
    if(!isolated) {
        if(!r.owner || !IsWindow(r.owner) ||
           FAILED(CoCreateInstance(CLSID_FileOperation,nullptr,CLSCTX_INPROC_SERVER,IID_PPV_ARGS(&op))) ||
           FAILED(op->SetOperationFlags(flags)) || FAILED(op->SetOwnerWindow(r.owner)))
            fail(L"Корзина Windows недоступна");
    }
    for(const auto& s:sources) {
        auto root=s.path.substr(0,3);
        if(GetDriveTypeW(root.c_str())!=DRIVE_FIXED || s.path.size()>=MAX_PATH ||
            containsPath(root+L"$Recycle.Bin",s.path) || (s.expected.attrs&FILE_ATTRIBUTE_SYSTEM))
            fail(L"Для этого объекта используйте Проводник",s.path);
        ComPtr<IShellItem> item;
        auto sink=Microsoft::WRL::Make<RecycleSink>();
        if(!sink || FAILED(SHCreateItemFromParsingName(s.path.c_str(),nullptr,IID_PPV_ARGS(&item))))
            fail(L"Невозможно проверить файл",s.path);
        sink->source=s;
        if(FAILED(sink->PreDeleteItem(TSF_DELETE_RECYCLE_IF_POSSIBLE,item.Get())) ||
           SUCCEEDED(sink->PreDeleteItem(0,item.Get()))) fail(L"Невозможно проверить файл",s.path);
        if(!isolated && FAILED(op->DeleteItem(item.Get(),sink.Get()))) fail(L"Не удалось переместить в Корзину",s.path);
        guards.push_back(std::move(sink));
        paths.push_back(s.path);
        ctx.report();
    }
    ctx.report(true);
    bool ok=false;
    if(isolated) {
        ok=r.testBin && r.testBin(paths);
        for(auto& g:guards) g->PostDeleteItem(0,nullptr,ok?S_OK:E_ABORT,nullptr);
    } else {
        BOOL aborted=TRUE;
        ok=SUCCEEDED(op->PerformOperations()) && SUCCEEDED(op->GetAnyOperationsAborted(&aborted)) && !aborted;
    }
    for(auto& g:guards) if(g->recycled) ctx.result.changes.push_back({g->source.path,{},g->source.expected});
    if(!ok || ctx.result.changes.size()!=sources.size()) fail(L"Не удалось переместить в Корзину");
}
} // namespace tahoe::finder::files
