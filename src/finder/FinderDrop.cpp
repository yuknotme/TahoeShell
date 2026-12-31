#include "finder/FinderDrop.h"
#include <wrl/implements.h>

namespace tahoe::finder::files {
namespace {
using Microsoft::WRL::ClassicCom;
using Microsoft::WRL::RuntimeClass;
using Microsoft::WRL::RuntimeClassFlags;
struct FileDrop final : RuntimeClass<RuntimeClassFlags<ClassicCom>,IDropTarget> {
    Receiver* receiver=nullptr;
    std::shared_ptr<std::atomic_bool> live;
    bool accepts=false;
    // Источник сохраняет оригиналы. Никогда не отвечаем MOVE другому
    // процессу до окончания копирования, которое выполняет рабочий поток.
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data,DWORD keys,POINTL p,DWORD* effect) override {
        accepts=offered(data);
        return DragOver(keys,p,effect);
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD keys,POINTL p,DWORD* effect) override {
        if(!effect) return E_POINTER;
        auto allowed=*effect;
        *effect=DROPEFFECT_NONE;
        if(!live || !*live) return S_OK;
        try {
            const bool ok=accepts && (allowed&DROPEFFECT_COPY) && !(keys&(MK_RBUTTON|MK_SHIFT));
            if(receiver->hover && receiver->hover({p.x,p.y},ok) && ok) *effect=DROPEFFECT_COPY;
        } catch(...) {}
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        accepts=false;
        if(live && *live && receiver->leave) receiver->leave();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data,DWORD keys,POINTL p,DWORD* effect) override {
        if(!effect) return E_POINTER;
        const bool allowed=accepts && (*effect&DROPEFFECT_COPY) && !(keys&(MK_RBUTTON|MK_SHIFT));
        *effect=DROPEFFECT_NONE;
        try {
            bool move=false;
            std::vector<Source> paths;
            if(live && *live && allowed && transferData(data,paths,move) && *live && receiver->receive &&
               receiver->receive({p.x,p.y},std::move(paths),keys)) *effect=DROPEFFECT_COPY;
        } catch(...) {}
        return DragLeave();
    }
};
}
bool Receiver::attach(HWND hwnd) {
    detach();
    auto handler=Microsoft::WRL::Make<FileDrop>();
    if(!handler) return false;
    live=std::make_shared<std::atomic_bool>(true);
    handler->live=live;
    handler->receiver=this;
    if(FAILED(RegisterDragDrop(hwnd,handler.Get()))) {*live=false;return false;}
    target=handler;window=hwnd;
    return true;
}
void Receiver::detach() {
    if(live) *live=false;
    if(auto h=std::exchange(window,nullptr)) RevokeDragDrop(h);
    target.Reset();
}
} // namespace tahoe::finder::files
