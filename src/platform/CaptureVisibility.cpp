#include "platform/CaptureVisibility.h"

namespace tahoe::capture {

namespace {
bool g_visible = true;
std::vector<HWND> g_windows;
}

void setVisible(bool visible) {
    g_visible = visible;
    g_windows.erase(std::remove_if(g_windows.begin(), g_windows.end(), [](HWND h) { return !IsWindow(h); }), g_windows.end());
    for (HWND h : g_windows) SetWindowDisplayAffinity(h, visible ? WDA_NONE : WDA_EXCLUDEFROMCAPTURE);
}

bool visible() { return g_visible; }

void protect(HWND hwnd) {
    if (!hwnd) return;
    if (std::find(g_windows.begin(), g_windows.end(), hwnd) == g_windows.end()) g_windows.push_back(hwnd);
    SetWindowDisplayAffinity(hwnd, g_visible ? WDA_NONE : WDA_EXCLUDEFROMCAPTURE);
}

} // namespace tahoe::capture
