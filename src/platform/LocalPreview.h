#pragma once
#include "common.h"

namespace tahoe::preview {
// The thumbnail provider may read the entire file. Resolve only paths from
// a local disk; never ask it to hydrate cloud items or follow links.
inline bool fixedDisk(const std::wstring& path) {
    if(path.size()<4 || path[1]!=L':' || path[2]!=L'\\' ||
       !((path[0]>=L'A' && path[0]<=L'Z') || (path[0]>=L'a' && path[0]<=L'z'))) return false;
    const wchar_t root[]={path[0],L':',L'\\',0};
    return GetDriveTypeW(root)==DRIVE_FIXED;
}
inline bool present(DWORD attributes) {
    return attributes!=INVALID_FILE_ATTRIBUTES &&
        !(attributes & (FILE_ATTRIBUTE_OFFLINE|FILE_ATTRIBUTE_RECALL_ON_OPEN|
                         FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS|FILE_ATTRIBUTE_REPARSE_POINT));
}
inline bool accessible(const std::wstring& path) {
    return fixedDisk(path) && present(GetFileAttributesW(path.c_str()));
}
} // namespace tahoe::preview
