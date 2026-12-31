#include "finder/FinderWindow.h"
#include "finder/FinderDrop.h"
#include "finder/FinderLink.h"
#include "platform/ShellOps.h"
#include "core/Lang.h"

namespace tahoe::finder {
namespace files {
namespace {
struct Block {
    STGMEDIUM media{};
    const BYTE* bytes=nullptr;
    SIZE_T size=0;
    Block(IDataObject* data,CLIPFORMAT format) {
        FORMATETC f{format,nullptr,DVASPECT_CONTENT,-1,TYMED_HGLOBAL};
        if(!data || !format || FAILED(data->GetData(&f,&media))) {media={};return;}
        if(media.tymed==TYMED_HGLOBAL && media.hGlobal) {
            size=GlobalSize(media.hGlobal);
            bytes=static_cast<BYTE*>(GlobalLock(media.hGlobal));
        }
    }
    ~Block() {
        if(bytes) GlobalUnlock(media.hGlobal);
        if(media.tymed) ReleaseStgMedium(&media);
    }
};
}
bool offered(IDataObject* data) {
    FORMATETC f{CF_HDROP,nullptr,DVASPECT_CONTENT,-1,TYMED_HGLOBAL};
    return data && data->QueryGetData(&f)==S_OK;
}
bool crossesDrives(const std::vector<Source>& items,const std::wstring& destination) {
    if(destination.size()<3 || destination[1]!=L':') return true;
    return std::any_of(items.begin(),items.end(),[&](const Source& item) {
        return item.path.size()<3 || item.path[1]!=L':' || towupper(item.path.front())!=towupper(destination.front());
    });
}
bool transferData(IDataObject* data,std::vector<Source>& items,bool& cut) {
    items.clear();cut=false;
    Block files(data,CF_HDROP);
    if(!files.bytes || files.size<sizeof(DROPFILES)+4 || files.size>(12u<<20)) return false;
    DROPFILES desc{};
    std::memcpy(&desc,files.bytes,sizeof(desc));
    if(!desc.fWide || desc.pFiles<sizeof(desc) || desc.pFiles>files.size-4 || desc.pFiles%sizeof(wchar_t)) return false;
    std::wstring_view lines(reinterpret_cast<const wchar_t*>(files.bytes+desc.pFiles),(files.size-desc.pFiles)/sizeof(wchar_t));
    std::vector<Source> found;
    size_t names=0;
    while(!lines.empty() && lines.front()) {
        const auto n=lines.find(L'\0');
        if(n==lines.npos || n<4 || n>8192 || found.size()==maxSelection || (names+=n)>maxNames) return false;
        std::wstring path(lines.substr(0,n));
        if(path[1]!=L':' || !validAddress(path)) return false;
        found.push_back({std::move(path)});
        lines.remove_prefix(n+1);
    }
    if(lines.empty() || found.empty()) return false;
    Block intent(data,CLIPFORMAT(RegisterClipboardFormatW(CFSTR_PREFERREDDROPEFFECT)));
    DWORD effect=0;
    if(intent.bytes && intent.size>=sizeof(effect)) std::memcpy(&effect,intent.bytes,sizeof(effect));
    cut=effect==DROPEFFECT_MOVE;
    items=std::move(found);
    return true;
}
} // namespace files
bool FinderWindow::copySelection(bool cut,bool paths) {
    std::vector<std::wstring> selected;
    auto snapshot=sources();
    for(auto& entry:snapshot) selected.push_back(entry.path);
    if(selected.empty()) return false;
    if(paths) {
        std::wstring lines;
        for(const auto& path:selected) {if(!lines.empty()) lines+=L"\r\n";lines+=path;}
        if(fe_.test) testPathText_=lines;
        else if(!shellops::copyText(lines,hwnd_)) return false;
        *fe_.transfer={};
        status(lang::tr(L"Путь скопирован"));return true;
    }
    if(fe_.test) {
        testClipboard_=shellops::fileData(selected,cut);
        if(!testClipboard_) return false;
    } else if(!shellops::copyToClipboard(selected,cut)) return false;
    *fe_.transfer={fe_.test?1u:GetClipboardSequenceNumber(),cut,std::move(snapshot)};
    status(lang::tr(cut?L"Выберите папку для переноса":L"Скопировано"));
    return true;
}
void FinderWindow::pasteSelection() {
    if(!canWriteFolder()) return;
    auto r=job(files::Kind::Copy);
    DWORD sequence=fe_.test?1u:GetClipboardSequenceNumber();
    ComPtr<IDataObject> object;
    if(fe_.test) object=testClipboard_;
    else if(FAILED(OleGetClipboard(&object))) {status(lang::tr(L"Буфер обмена недоступен"));return;}
    bool move=false;
    if(!files::transferData(object.Get(),r.inputs,move)) {
        status(lang::tr(L"В буфере нет локальных файлов"));return;
    }
    auto sameItems=[](const auto& a,const auto& b) {
        return std::equal(a.begin(),a.end(),b.begin(),b.end(),
                          [](const auto& x,const auto& y){return samePath(x.path,y.path);});
    };
    if(!fe_.test && sequence && sequence!=GetClipboardSequenceNumber()) {
        // Delayed rendering can advance the number during GetData. Only accept one stable
        // reread of exactly the same selection and intent. Never clear a later clipboard.
        ComPtr<IDataObject> again;
        std::vector<files::Source> check;
        bool cut=false;
        sequence=GetClipboardSequenceNumber();
        if(!sequence || FAILED(OleGetClipboard(&again)) || !files::transferData(again.Get(),check,cut) ||
           sequence!=GetClipboardSequenceNumber() || cut!=move || !sameItems(r.inputs,check)) {
            status(lang::tr(L"Буфер обмена изменился. Повторите вставку."));return;
        }
    }
    if(!samePath(r.folder,folder_) || sheetOpen() || !canWriteFolder() || work_.active()) return;
    const auto& saved=*fe_.transfer;
    if(saved.sequence && saved.sequence==sequence && saved.cut==move &&
       sameItems(r.inputs,saved.items)) {
        r.inputs=saved.items;
    } else *fe_.transfer={};
    if(move) {
        const bool across=files::crossesDrives(r.inputs,r.folder);
        r.kind=across?files::Kind::Copy:files::Kind::Move;
        clearCut_=across?0:sequence;
        prompt(std::move(r));
    } else submit(std::move(r));
}
void FinderWindow::clearMoved() {
    if(!clearCut_) return;
    if(fe_.transfer->sequence==clearCut_) *fe_.transfer={};
    if(fe_.test) {testClipboard_.Reset();return;}
    // Если пользователь успел скопировать что-то ещё, не трогаем новый буфер.
    if(OpenClipboard(hwnd_)) {
        if(GetClipboardSequenceNumber()==clearCut_) EmptyClipboard();
        CloseClipboard();
    }
}
} // namespace tahoe::finder
