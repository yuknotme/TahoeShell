// Прототип «светофор Tahoe у всех программ». Режимы:
//   --run [--side right|left] [--only a.exe,b.exe] [--seconds N] [--no-patch] [--child] [--hook pid|global] [--log файл]
//         накладки на все подходящие окна; выход — Ctrl+Alt+Shift+T, --seconds или traffic-lights.exe --stop
//   --stop                               закрыть запущенный --run
//   --probe out.txt [--only …] [--all]   где у окон кнопки заголовка (WM_NCHITTEST, UI Automation, DWM)
//   --test <exe> close|min|max|hover|active   щелчок/наведение по накладке без мыши (у запущенного --run)
//   --shot out.png x y w h [--zoom k]    снимок части экрана (WGC — видно накладки)
//   --shot-window <exe> out.png [--band N] [--zoom k] [--full]   снимок заголовка (или всего окна) программы
//   --lagtest helper|<exe> --out <папка> [--side …] [--speed пикс/с] [--1ms] [--cycles n] [--range n] [--child]
//             [--hook pid|global] [--real-drag]   замер отставания накладки при перетаскивании
#include "Capture.h"
#include "Common.h"
#include "Modes.h"
#include "Overlay.h"
#include "Probe.h"

#include <dbghelp.h>
#include <fcntl.h>
#include <io.h>
#include <winrt/base.h>

#include <map>
#include <memory>
#include <set>

using namespace tl;

namespace {

std::vector<std::wstring> splitList(const std::wstring& s) {
    std::vector<std::wstring> out;
    size_t p = 0;
    while (p <= s.size()) {
        size_t q = s.find(L',', p);
        if (q == std::wstring::npos) q = s.size();
        if (q > p) out.push_back(lower(s.substr(p, q - p)));
        p = q + 1;
    }
    return out;
}

struct Args {
    std::vector<std::wstring> v;
    bool has(const wchar_t* k) const {
        for (auto& a : v)
            if (a == k) return true;
        return false;
    }
    std::wstring get(const wchar_t* k, const std::wstring& def = L"") const {
        for (size_t i = 0; i + 1 < v.size(); ++i)
            if (v[i] == k) return v[i + 1];
        return def;
    }
    std::wstring at(const wchar_t* k, int n) const { // n-й аргумент после ключа
        for (size_t i = 0; i < v.size(); ++i)
            if (v[i] == k && i + n < v.size()) return v[i + n];
        return L"";
    }
};

// ---------- --run ----------

struct Manager {
    Filter filter;
    OverlayOptions opt;
    std::map<HWND, std::unique_ptr<Overlay>> overlays;
    std::map<HWND, double> rejected;
    std::set<HWND> loggedSkip;
    DWORD tid = 0;

    void consider(HWND h) {
        if (!h || overlays.count(h)) return;
        if (auto it = rejected.find(h); it != rejected.end() && nowMs() - it->second < 15000) return;
        if (const wchar_t* why = skipReason(h, filter)) {
            const std::wstring w = why;
            // Видимые окна с заголовком, которые пропускаем по существу, — в журнал (один раз)
            if ((w == L"elevated" || w == L"game") && loggedSkip.insert(h).second)
                logf(L"пропуск %s «%s»: %s", baseName(exeOfWindow(h)).c_str(), titleOf(h).c_str(), why);
            return;
        }
        OverlayOptions o = opt;
        o.notifyThread = tid;
        auto ov = std::make_unique<Overlay>(h, o);
        ov->start();
        overlays[h] = std::move(ov);
    }
};
Manager* g_mgr = nullptr;

void CALLBACK managerEvent(HWINEVENTHOOK, DWORD, HWND h, LONG obj, LONG child, DWORD, DWORD) {
    if (g_mgr && obj == OBJID_WINDOW && child == CHILDID_SELF && h && GetAncestor(h, GA_ROOT) == h) g_mgr->consider(h);
}

int runOverlays(const Args& a) {
    Manager m;
    g_mgr = &m;
    m.tid = GetCurrentThreadId();
    m.filter.only = splitList(a.get(L"--only"));
    m.opt.side = a.get(L"--side") == L"left" ? Side::Left : Side::Right;
    m.opt.leftPatch = !a.has(L"--no-patch");
    m.opt.child = a.has(L"--child");
    m.opt.hookGlobal = a.get(L"--hook", L"global") != L"pid";
    m.opt.forceHover = a.has(L"--force-hover");
    m.opt.forceActive = a.has(L"--force-active");
    const double seconds = _wtof(a.get(L"--seconds", L"0").c_str());
    HANDLE quit = CreateEventW(nullptr, TRUE, FALSE, L"Local\\TrafficLightsProtoQuit");
    ResetEvent(quit);
    RegisterHotKey(nullptr, 1, MOD_CONTROL | MOD_ALT | MOD_SHIFT | MOD_NOREPEAT, 'T');
    logf(L"накладки: %s%s, фильтр: %s", m.opt.side == Side::Right ? L"справа" : L"слева", m.opt.child ? L", дочерние окна" : L"",
         a.get(L"--only", L"все").c_str());
    std::vector<HWINEVENTHOOK> hooks;
    for (DWORD e : {EVENT_OBJECT_SHOW, EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_MINIMIZEEND, EVENT_OBJECT_UNCLOAKED})
        hooks.push_back(SetWinEventHook(e, e, nullptr, managerEvent, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS));
    EnumWindows([](HWND h, LPARAM) -> BOOL { g_mgr->consider(h); return TRUE; }, 0);
    const double end = seconds > 0 ? nowMs() + seconds * 1000 : 0;
    bool running = true;
    while (running) {
        DWORD wait = INFINITE;
        if (end) {
            const double left = end - nowMs();
            if (left <= 0) break;
            wait = (DWORD)left + 1;
        }
        const DWORD r = MsgWaitForMultipleObjects(1, &quit, FALSE, wait, QS_ALLINPUT);
        if (r == WAIT_OBJECT_0) break;
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_HOTKEY || msg.message == WM_QUIT) running = false;
            if (msg.message == WM_APP + 50) {
                HWND h = (HWND)msg.lParam;
                if (auto it = m.overlays.find(h); it != m.overlays.end()) {
                    const int st = it->second->state();
                    it->second->join();
                    if (st == 2) m.rejected[h] = nowMs();
                    m.overlays.erase(it);
                }
            }
            DispatchMessageW(&msg);
        }
    }
    logf(L"выход: %zu накладок", m.overlays.size());
    for (auto& [h, ov] : m.overlays) logf(L"  %s", ov->summary().c_str());
    for (auto& [h, ov] : m.overlays) ov->stop();
    for (auto& [h, ov] : m.overlays) ov->join();
    for (HWINEVENTHOOK h : hooks) UnhookWinEvent(h);
    g_mgr = nullptr;
    return 0;
}

// ---------- --probe ----------

int runProbe(const Args& a) {
    const std::wstring out = a.get(L"--probe");
    Filter f;
    f.only = splitList(a.get(L"--only"));
    const bool all = a.has(L"--all");
    std::vector<HWND> wins;
    EnumWindows([](HWND h, LPARAM lp) -> BOOL { ((std::vector<HWND>*)lp)->push_back(h); return TRUE; }, (LPARAM)&wins);
    FILE* fo = nullptr;
    _wfopen_s(&fo, out.c_str(), L"w, ccs=UTF-8");
    for (HWND h : wins) {
        const wchar_t* why = skipReason(h, f);
        if (why) {
            const std::wstring w = why;
            if (!all || w == L"hidden" || w == L"child" || w == L"toolwindow" || w == L"cloaked" || w == L"own" || w == L"filtered") continue;
        }
        if (titleOf(h).empty() && !all) continue;
        const RECT fb = frameBounds(h);
        RECT wr;
        GetWindowRect(h, &wr);
        const Buttons ht = probeHitTest(h);
        const Buttons ua = probeUia(h);
        const RECT dw = dwmCaptionBounds(h);
        const LONG st = GetWindowLongW(h, GWL_STYLE);
        wchar_t head[1200];
        swprintf_s(head, L"%s «%.70s» [%s] %p%s\n  окно %ldx%ld в (%ld,%ld), рамка: слева %ld справа %ld сверху %ld; %s, DPI %u, стиль%s%s%s",
                   baseName(exeOfWindow(h)).c_str(), titleOf(h).c_str(), classOf(h).c_str(), (void*)h, why ? (std::wstring(L" — пропуск: ") + why).c_str() : L"",
                   fb.right - fb.left, fb.bottom - fb.top, fb.left, fb.top, fb.left - wr.left, wr.right - fb.right, fb.top - wr.top,
                   IsZoomed(h) ? L"развёрнуто" : L"обычное", GetDpiForWindow(h), (st & WS_CAPTION) == WS_CAPTION ? L" CAPTION" : L"",
                   st & WS_SYSMENU ? L" SYSMENU" : L"", st & WS_MAXIMIZEBOX ? L" MAXBOX" : L"");
        wchar_t dws[200] = L"нет";
        if (dw.right > dw.left) swprintf_s(dws, L"(%ld,%ld %ldx%ld) от правого верхнего угла", dw.left - (wr.right - wr.left), dw.top, dw.right - dw.left, dw.bottom - dw.top);
        const Buttons all = probeAll(h);
        const RECT u = all.unionRect();
        wchar_t mask[120];
        swprintf_s(mask, L"; подложка (%ld,%ld %ldx%ld)", u.left - all.window.right, u.top - all.window.top, u.right - u.left, u.bottom - u.top);
        std::wstring text = std::wstring(head) + L"\n  WM_NCHITTEST: " + describe(ht) + L"\n  UI Automation: " + describe(ua) +
                            L"\n  DWM caption bounds: " + dws + L"\n  Итог для накладки: " + describe(all) + (all.any() ? mask : L"") + L"\n";
        logf(L"%s", text.c_str());
        if (fo) fwprintf(fo, L"%s\n", text.c_str());
    }
    if (fo) fclose(fo);
    return 0;
}

// ---------- --test ----------

int runTest(const Args& a) {
    const std::wstring exe = lower(a.at(L"--test", 1)), what = a.at(L"--test", 2);
    WPARAM wp = what == L"close" ? 0 : what == L"min" ? 1 : what == L"max" ? 2 : what == L"hover" ? 10 : what == L"active" ? 11 : 99;
    if (wp == 99) return 1;
    struct C {
        std::wstring exe;
        WPARAM wp;
        int n = 0;
    } c{exe, wp};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto& c = *(C*)lp;
            if (classOf(h) != L"TLProtoOverlay" || titleOf(h) != L"TL lights") return TRUE;
            HWND owner = GetWindow(h, GW_OWNER);
            if (!owner || lower(baseName(exeOfWindow(owner))) != c.exe) return TRUE;
            PostMessageW(h, Overlay::testMessage(), c.wp, 0);
            logf(L"--test: %s → накладка %p (окно %p «%s»)", c.exe.c_str(), (void*)h, (void*)owner, titleOf(owner).c_str());
            ++c.n;
            return TRUE;
        },
        (LPARAM)&c);
    return c.n ? 0 : 2;
}

// ---------- --shot ----------

int runShot(const Args& a) {
    const std::wstring out = a.at(L"--shot", 1);
    RECT r{_wtoi(a.at(L"--shot", 2).c_str()), _wtoi(a.at(L"--shot", 3).c_str()), 0, 0};
    r.right = r.left + _wtoi(a.at(L"--shot", 4).c_str()), r.bottom = r.top + _wtoi(a.at(L"--shot", 5).c_str());
    Image img;
    if (!grabRect(r, img)) return 2;
    const int z = _wtoi(a.get(L"--zoom", L"1").c_str());
    return savePng(z > 1 ? zoomNearest(img, z) : img, out) ? 0 : 3;
}

HWND findWindowOf(const std::wstring& exe) {
    struct C {
        std::wstring exe;
        HWND best = nullptr;
        LONG area = 0;
    } c{lower(exe)};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto& c = *(C*)lp;
            Filter f;
            if (skipReason(h, f) || lower(baseName(exeOfWindow(h))) != c.exe) return TRUE;
            const RECT r = frameBounds(h);
            const LONG ar = (r.right - r.left) * (r.bottom - r.top);
            if (ar > c.area) c.area = ar, c.best = h;
            return TRUE;
        },
        (LPARAM)&c);
    return c.best;
}

int runShotWindow(const Args& a) {
    const std::wstring exe = a.at(L"--shot-window", 1), out = a.at(L"--shot-window", 2);
    HWND h = findWindowOf(exe);
    if (!h) {
        logf(L"окно %s не найдено", exe.c_str());
        return 2;
    }
    const RECT fb = frameBounds(h);
    const int band = _wtoi(a.get(L"--band", L"56").c_str());
    RECT r = a.has(L"--full") ? RECT{fb.left - 12, fb.top - 12, fb.right + 12, fb.bottom + 12} : RECT{fb.left - 12, fb.top - 8, fb.right + 12, fb.top + band};
    // Только угол заголовка: --corner right|left (230 пикс)
    if (a.get(L"--corner") == L"right") r.left = fb.right - 230;
    if (a.get(L"--corner") == L"left") r.right = fb.left + 230;
    Image img;
    if (!grabRect(r, img)) return 3;
    const int z = _wtoi(a.get(L"--zoom", L"1").c_str());
    logf(L"снимок %s «%s»: %ldx%ld в (%ld,%ld)", exe.c_str(), titleOf(h).c_str(), r.right - r.left, r.bottom - r.top, r.left, r.top);
    return savePng(z > 1 ? zoomNearest(img, z) : img, out) ? 0 : 4;
}

} // namespace

// Падение — в журнал: код, адрес и стек с функциями и строками (символы — рядом с exe)
LONG WINAPI crashFilter(EXCEPTION_POINTERS* ep) {
    HANDLE proc = GetCurrentProcess();
    SymSetOptions(SYMOPT_LOAD_LINES | SYMOPT_UNDNAME);
    SymInitializeW(proc, nullptr, TRUE);
    logf(L"ПАДЕНИЕ: код 0x%08X по адресу %p, поток %lu", ep->ExceptionRecord->ExceptionCode, ep->ExceptionRecord->ExceptionAddress,
         GetCurrentThreadId());
    void* frames[48];
    const USHORT n = RtlCaptureStackBackTrace(0, 48, frames, nullptr);
    for (USHORT i = 0; i < n; ++i) {
        alignas(SYMBOL_INFOW) char buf[sizeof(SYMBOL_INFOW) + 256 * sizeof(wchar_t)] = {};
        auto* si = (SYMBOL_INFOW*)buf;
        si->SizeOfStruct = sizeof(SYMBOL_INFOW);
        si->MaxNameLen = 255;
        DWORD64 disp = 0;
        IMAGEHLP_LINEW64 line{sizeof(line)};
        DWORD ld = 0;
        const bool sym = SymFromAddrW(proc, (DWORD64)frames[i], &disp, si);
        const bool ln = SymGetLineFromAddrW64(proc, (DWORD64)frames[i], &ld, &line);
        logf(L"  #%u %p %s %s:%lu", i, frames[i], sym ? si->Name : L"?", ln ? baseName(line.FileName).c_str() : L"", ln ? line.LineNumber : 0);
    }
    return EXCEPTION_EXECUTE_HANDLER;
}

int wmain(int argc, wchar_t** argv) {
    SetUnhandledExceptionFilter(crashFilter);
    _setmode(_fileno(stdout), _O_U8TEXT);
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    Args a;
    for (int i = 1; i < argc; ++i) a.v.push_back(argv[i]);
    logInit(a.get(L"--log"));
    if (a.has(L"--helper"))
        return runHelper(a.at(L"--helper", 1), _wtoi(a.at(L"--helper", 2).c_str()), _wtoi(a.at(L"--helper", 3).c_str()),
                         _wtoi(a.at(L"--helper", 4).c_str()), _wtoi(a.at(L"--helper", 5).c_str()));
    if (a.has(L"--stop")) {
        HANDLE e = OpenEventW(EVENT_MODIFY_STATE, FALSE, L"Local\\TrafficLightsProtoQuit");
        if (!e) return 1;
        SetEvent(e);
        return 0;
    }
    if (a.has(L"--run")) return runOverlays(a);
    if (a.has(L"--probe")) return runProbe(a);
    if (a.has(L"--test")) return runTest(a);
    if (a.has(L"--shot")) return runShot(a);
    if (a.has(L"--shot-window")) return runShotWindow(a);
    if (a.has(L"--clicktest")) return runClickTest(a.get(L"--clicktest", L"."));
    if (a.has(L"--lagtest")) {
        LagOptions o;
        o.target = a.get(L"--lagtest", L"helper");
        o.outDir = a.get(L"--out", L".");
        o.side = a.get(L"--side") == L"left" ? Side::Left : Side::Right;
        o.speed = _wtof(a.get(L"--speed", L"1500").c_str());
        o.vblank = !a.has(L"--1ms");
        o.cycles = _wtoi(a.get(L"--cycles", L"2").c_str());
        o.range = _wtoi(a.get(L"--range", L"600").c_str());
        o.child = a.has(L"--child");
        o.hookGlobal = a.get(L"--hook", L"global") != L"pid";
        o.follow = a.get(L"--hook", L"global") != L"none";
        o.realDrag = a.has(L"--real-drag");
        return runLagTest(o);
    }
    fputws(L"traffic-lights.exe --run | --stop | --probe out.txt | --test exe what | --shot … | --shot-window … | --lagtest …\n", stdout);
    return 1;
}
