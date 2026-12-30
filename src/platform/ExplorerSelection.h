#pragma once
#include "common.h"
#include <shlobj.h>
namespace tahoe {
// Выполняется на STA. Нулевое число дочерних PIDL — выделить сам элемент в его родителе.
// https://learn.microsoft.com/windows/win32/api/shlobj_core/nf-shlobj_core-shopenfolderandselectitems
template<class Open = decltype(&SHOpenFolderAndSelectItems)>
HRESULT selectInFolder(const std::wstring& path, Open open = SHOpenFolderAndSelectItems) {
    if (path.empty() || path.find_first_of(L"\"\r\n") != std::wstring::npos || path.find(L'\0') != std::wstring::npos) return E_INVALIDARG;
    PIDLIST_ABSOLUTE pidl = nullptr;
    HRESULT hr = SHParseDisplayName(path.c_str(),nullptr,&pidl,0,nullptr);
    if (SUCCEEDED(hr)) hr = pidl ? open(pidl,0,nullptr,0) : E_FAIL;
    CoTaskMemFree(pidl);
    return hr;
}
} // namespace tahoe
