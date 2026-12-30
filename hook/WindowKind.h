#pragma once
#include <windows.h>

namespace tahoehook {
// HWND_MESSAGE has its own parent. It may still carry a caption style and
// satisfy GA_ROOT, but it can never be a visible application window.
inline bool desktopRoot(HWND hwnd) {
    return hwnd && GetAncestor(hwnd,GA_ROOT)==hwnd && GetAncestor(hwnd,GA_PARENT)==GetDesktopWindow();
}
}
