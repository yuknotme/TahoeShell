#include "platform/CaptureVisibility.h"

namespace tahoe::capture {

namespace {
bool g_visible = true;
std::vector<HWND> g_windows;
bool owned(HWND h) {
    DWORD pid=0;
    return h && GetWindowThreadProcessId(h,&pid) && pid==GetCurrentProcessId();
}
void prune() {
    std::erase_if(g_windows,[](HWND h){return !owned(h);});
}
}

void setVisible(bool visible) {
    g_visible = visible;
    prune();
    for (HWND h : g_windows) SetWindowDisplayAffinity(h, visible ? WDA_NONE : WDA_EXCLUDEFROMCAPTURE);
}

bool visible() { return g_visible; }

void protect(HWND hwnd) {
    if (!owned(hwnd)) return;
    // Overviews, popups and recreated displays can create many successive handles.
    prune();
    if (std::find(g_windows.begin(), g_windows.end(), hwnd) == g_windows.end()) g_windows.push_back(hwnd);
    SetWindowDisplayAffinity(hwnd, g_visible ? WDA_NONE : WDA_EXCLUDEFROMCAPTURE);
}

} // namespace tahoe::capture
