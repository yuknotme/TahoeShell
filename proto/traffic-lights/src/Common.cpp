#include "Common.h"

#include <dwmapi.h>

#include <algorithm>
#include <cstdarg>
#include <cstdio>
#include <share.h>
#include <mutex>

namespace tl {

static FILE* g_log = nullptr;
static std::mutex g_logMx;
static LARGE_INTEGER g_freq{}, g_t0{};

void logInit(const std::wstring& path) {
    QueryPerformanceFrequency(&g_freq);
    QueryPerformanceCounter(&g_t0);
    if (!path.empty()) g_log = _wfsopen(path.c_str(), L"w, ccs=UTF-8", _SH_DENYNO); // журнал читается и во время работы
}

int64_t qpcNow() {
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    return t.QuadPart;
}

double qpcToMs(int64_t qpc) {
    if (!g_freq.QuadPart) QueryPerformanceFrequency(&g_freq);
    return (qpc - g_t0.QuadPart) * 1000.0 / (double)g_freq.QuadPart;
}

double nowMs() { return qpcToMs(qpcNow()); }

void logf(const wchar_t* fmt, ...) {
    wchar_t buf[4096];
    va_list ap;
    va_start(ap, fmt);
    _vsnwprintf_s(buf, _TRUNCATE, fmt, ap);
    va_end(ap);
    std::lock_guard lk(g_logMx);
    wchar_t line[4200];
    swprintf_s(line, L"%9.1f %s\n", nowMs(), buf);
    if (g_log) {
        fputws(line, g_log);
        fflush(g_log);
    }
    fputws(line, stdout);
    fflush(stdout);
}

std::wstring exeOfWindow(HWND h, DWORD* pidOut) {
    DWORD pid = 0;
    GetWindowThreadProcessId(h, &pid);
    if (pidOut) *pidOut = pid;
    std::wstring path;
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t buf[MAX_PATH * 2];
        DWORD n = (DWORD)std::size(buf);
        if (QueryFullProcessImageNameW(p, 0, buf, &n)) path.assign(buf, n);
        CloseHandle(p);
    }
    return path;
}

std::wstring baseName(const std::wstring& path) {
    auto p = path.find_last_of(L"\\/");
    return p == std::wstring::npos ? path : path.substr(p + 1);
}

std::wstring lower(std::wstring s) {
    CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}

std::wstring classOf(HWND h) {
    wchar_t buf[256] = {};
    GetClassNameW(h, buf, 256);
    return buf;
}

std::wstring titleOf(HWND h) {
    wchar_t buf[512] = {};
    // Заголовок читаем без ожидания программы: у зависшей GetWindowText ждал бы ответа
    InternalGetWindowText(h, buf, 512);
    return buf;
}

bool isCloaked(HWND h) {
    DWORD c = 0;
    return SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &c, sizeof(c))) && c != 0;
}

RECT frameBounds(HWND h) {
    RECT r{};
    if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) GetWindowRect(h, &r);
    return r;
}

bool isElevated(DWORD pid) {
    HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!p) return true;
    bool elevated = false;
    HANDLE tok = nullptr;
    if (OpenProcessToken(p, TOKEN_QUERY, &tok)) {
        TOKEN_ELEVATION te{};
        DWORD n = 0;
        if (GetTokenInformation(tok, TokenElevation, &te, sizeof(te), &n)) elevated = te.TokenIsElevated != 0;
        CloseHandle(tok);
    } else {
        elevated = GetLastError() == ERROR_ACCESS_DENIED; // токен администратора обычному процессу не открыть
    }
    CloseHandle(p);
    return elevated;
}

bool coversMonitor(HWND h) {
    if (IsZoomed(h)) return false;
    RECT r;
    GetWindowRect(h, &r);
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST), &mi)) return false;
    return r.left <= mi.rcMonitor.left && r.top <= mi.rcMonitor.top && r.right >= mi.rcMonitor.right &&
           r.bottom >= mi.rcMonitor.bottom;
}

const wchar_t* skipReason(HWND h, const Filter& f) {
    if (!IsWindow(h)) return L"gone";
    if (!IsWindowVisible(h)) return L"hidden";
    if (GetAncestor(h, GA_ROOT) != h) return L"child";
    const LONG st = GetWindowLongW(h, GWL_STYLE), ex = GetWindowLongW(h, GWL_EXSTYLE);
    if (st & WS_CHILD) return L"child";
    if (ex & WS_EX_TOOLWINDOW) return L"toolwindow";
    if (isCloaked(h)) return L"cloaked";
    DWORD pid = 0;
    const std::wstring exe = exeOfWindow(h, &pid);
    if (pid == GetCurrentProcessId()) return L"own";
    const std::wstring name = lower(baseName(exe));
    if (name == L"tahoeshell.exe" || name.starts_with(L"tahoehookhost") || name == L"traffic-lights.exe") return L"tahoeshell";
    const std::wstring cls = classOf(h);
    if (cls == L"Progman" || cls == L"WorkerW" || cls == L"Shell_TrayWnd" || cls == L"Shell_SecondaryTrayWnd")
        return L"shell";
    if (!f.only.empty() && std::find(f.only.begin(), f.only.end(), name) == f.only.end()) return L"filtered";
    // Игры не трогаем совсем (античиты): папки магазинов игр
    const std::wstring lp = lower(exe);
    if (!f.allowGames && (lp.find(L"\\steamapps\\") != std::wstring::npos || lp.find(L"\\epic games\\") != std::wstring::npos ||
                          lp.find(L"\\riot games\\") != std::wstring::npos || lp.find(L"\\battle.net\\") != std::wstring::npos ||
                          lp.find(L"\\xboxgames\\") != std::wstring::npos))
        return L"game";
    const RECT r = frameBounds(h);
    if (r.right - r.left < 160 || r.bottom - r.top < 60) return L"small";
    if (IsIconic(h)) return L"minimized";
    if (isElevated(pid)) return L"elevated";
    return nullptr;
}

float luma(Color c) { return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b; }

Color mix(Color a, Color b, float t) {
    return Color{a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}

} // namespace tl
