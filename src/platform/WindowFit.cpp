#include "platform/WindowFit.h"
#include "core/Log.h"

#include <atomic>
#include <mutex>
#include <thread>
#include <unordered_map>

namespace tahoe::windowfit {

namespace {

struct Band {
    RECT monitor{};
    int thickness = 0;
    bool suspended = false;
};

std::mutex g_mx;
std::vector<Band> g_bands;
std::atomic<bool> g_started{false};
std::atomic<int> g_corrections{0};

// Только из потока подгонки
HWND g_dragging = nullptr; // окно тянут мышью — не мешаем, подгоним, когда отпустят
struct Count {
    ULONGLONG since = 0;
    int n = 0;
    bool logged = false;
};
std::unordered_map<HWND, Count> g_counts;
// Программа упорно возвращает окно под строку — после стольких подгонок за kWindowMs оставляем его в покое
constexpr int kMaxFixes = 3;
constexpr ULONGLONG kWindowMs = 10000;

bool bandFor(const RECT& r, Band& out) {
    HMONITOR mon = MonitorFromRect(&r, MONITOR_DEFAULTTONULL);
    if (!mon) return false;
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi)) return false;
    std::lock_guard lk(g_mx);
    for (const Band& b : g_bands)
        if (EqualRect(&b.monitor, &mi.rcMonitor)) {
            out = b;
            return b.thickness > 0 && !b.suspended;
        }
    return false;
}

void check(HWND h, const char* why) {
    if (!h || GetAncestor(h, GA_ROOT) != h || !IsWindowVisible(h) || IsIconic(h)) return;
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pid == GetCurrentProcessId()) return; // свои окна (и окно самопроверки appbar) — не наше дело
    const LONG st = GetWindowLongW(h, GWL_STYLE), ex = GetWindowLongW(h, GWL_EXSTYLE);
    if (st & WS_CHILD) return;
    const bool caption = (st & WS_CAPTION) == WS_CAPTION, frame = (st & WS_THICKFRAME) != 0;
    if (!caption && !frame) return;                                                // не окно программы с рамкой
    if (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT)) return;     // панели, подсказки, накладки
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return;
    RECT r{}, vis{};
    if (!GetWindowRect(h, &r)) return;
    if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &vis, sizeof(vis)))) vis = r;
    Band band;
    if (!bandFor(vis, band)) return;
    const RECT& mon = band.monitor;
    const LONG barBottom = mon.top + band.thickness;
    if (vis.top >= barBottom - 1 || vis.bottom <= barBottom) return;
    const bool zoomed = IsZoomed(h) != 0;
    // Заголовок на другом экране выше нашего — пользователь оставил окно поперёк границы.
    if (!zoomed && vis.top < mon.top &&
        MonitorFromPoint(POINT{vis.left + (vis.right - vis.left) / 2, vis.top}, MONITOR_DEFAULTTONULL)) return;
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(MonitorFromRect(&mon, MONITOR_DEFAULTTONEAREST), &mi)) return;
    const RECT& work = mi.rcWork;
    RECT to = vis;
    if (zoomed) {
        // Развёрнутое — по рабочей области, но не выше строки (у программ, развернувшихся на весь монитор, и когда
        // Проводник не держит резерв). Развёрнутое программой уже экрана — только вниз
        to.top = std::max(work.top, barBottom);
        if (vis.right - vis.left >= (mon.right - mon.left) - 16) to.left = work.left, to.right = work.right;
        to.bottom = vis.bottom - vis.top >= (mon.bottom - mon.top) * 3 / 4 ? work.bottom : to.top + (vis.bottom - vis.top);
    } else {
        // Обычное — вниз под строку; не влезает в рабочую область по высоте — короче, если размер меняется
        const LONG dy = barBottom - vis.top;
        OffsetRect(&to, 0, dy);
        if (frame && to.bottom > work.bottom && work.bottom - to.top >= 200) to.bottom = work.bottom;
    }
    if (EqualRect(&to, &vis)) return;
    if (g_counts.size() > 256) std::erase_if(g_counts, [](const auto& p) { return !IsWindow(p.first); });
    Count& c = g_counts[h];
    const ULONGLONG now = GetTickCount64();
    if (now - c.since > kWindowMs) c = Count{now, 0, false};
    if (c.n >= kMaxFixes) {
        if (!c.logged) {
            wchar_t cls[64]{};
            GetClassNameW(h, cls, 64);
            TLOG("windowfit: %ls keeps going under the menu bar — left alone", cls);
            c.logged = true;
        }
        return;
    }
    ++c.n;
    // Невидимые рамки изменения размера — те же, что были, за краями видимой части
    const RECT out{to.left - (vis.left - r.left), to.top - (vis.top - r.top), to.right + (r.right - vis.right), to.bottom + (r.bottom - vis.bottom)};
    SetWindowPos(h, nullptr, out.left, out.top, out.right - out.left, out.bottom - out.top,
                 SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS);
    ++g_corrections;
    wchar_t cls[64]{};
    GetClassNameW(h, cls, 64);
    TLOG("windowfit: %ls %s under the menu bar (top %ld, bar to %ld, work area top %ld, %s) — %ld,%ld %ldx%ld", cls,
         zoomed ? "maximized" : "window", vis.top - mon.top, barBottom - mon.top, work.top - mon.top, why, to.left, to.top, to.right - to.left,
         to.bottom - to.top);
}

void CALLBACK onEvent(HWINEVENTHOOK, DWORD event, HWND h, LONG obj, LONG child, DWORD, DWORD) {
    if (obj != OBJID_WINDOW || child != CHILDID_SELF || !h) return;
    switch (event) {
    case EVENT_SYSTEM_MOVESIZESTART: g_dragging = h; break;
    case EVENT_SYSTEM_MOVESIZEEND:
        if (g_dragging == h) g_dragging = nullptr;
        check(h, "dropped");
        break;
    case EVENT_OBJECT_SHOW: check(h, "shown"); break;
    case EVENT_OBJECT_LOCATIONCHANGE:
        if (h != g_dragging) check(h, "moved");
        break;
    case EVENT_OBJECT_DESTROY: g_counts.erase(h); break;
    }
}

void run() {
    for (auto [from, to] : {std::pair{EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND},
                            std::pair{EVENT_OBJECT_DESTROY, EVENT_OBJECT_SHOW}, std::pair{EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE}})
        SetWinEventHook(from, to, nullptr, onEvent, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    // Окна, которые уже под строкой (открыты до оболочки) — один проход сразу
    for (HWND h = GetTopWindow(nullptr); h; h = GetWindow(h, GW_HWNDNEXT)) check(h, "start");
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) DispatchMessageW(&m);
}

void ensureStarted() {
    bool expected = false;
    if (g_started.compare_exchange_strong(expected, true)) std::thread(run).detach();
}

} // namespace

void setBand(const RECT& monitor, int thickness) {
    {
        std::lock_guard lk(g_mx);
        auto it = std::find_if(g_bands.begin(), g_bands.end(), [&](const Band& b) { return EqualRect(&b.monitor, &monitor); });
        if (it == g_bands.end()) {
            if (thickness <= 0) return;
            g_bands.push_back(Band{monitor, thickness, false});
        } else if (thickness <= 0) {
            g_bands.erase(it);
        } else {
            it->thickness = thickness;
        }
    }
    if (thickness > 0) ensureStarted();
}

void setSuspended(const RECT& monitor, bool suspended) {
    std::lock_guard lk(g_mx);
    for (Band& b : g_bands)
        if (EqualRect(&b.monitor, &monitor)) b.suspended = suspended;
}

int corrections() { return g_corrections; }

} // namespace tahoe::windowfit
