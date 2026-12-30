#pragma once
#include "common.h"
#include <shlobj.h>

namespace tahoe::filedrag {
// A shell data object carries the original paths, independent of the clipboard.
// Do not allow a target to remove the desktop originals after the drop.
inline ComPtr<IDataObject> data(const std::wstring& path) {
    ComPtr<IDataObject> object;
    ComPtr<IShellItem> item;
    if(!path.empty() && SUCCEEDED(SHCreateItemFromParsingName(path.c_str(),nullptr,IID_PPV_ARGS(&item))))
        item->BindToHandler(nullptr,BHID_DataObject,IID_PPV_ARGS(&object));
    return object;
}
template<class Drag=decltype(&SHDoDragDrop)>
bool copy(const std::wstring& path,Drag drag=&SHDoDragDrop) {
    auto object=data(path);
    if(!object) return false;
    DWORD effect=DROPEFFECT_NONE;
    return drag(nullptr,object.Get(),nullptr,DROPEFFECT_COPY,&effect)==DRAGDROP_S_DROP && effect==DROPEFFECT_COPY;
}
} // namespace tahoe::filedrag
