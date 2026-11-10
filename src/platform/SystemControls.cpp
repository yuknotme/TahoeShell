#include "platform/SystemControls.h"
#include "core/Log.h"
#include "platform/Launcher.h"
#include "platform/WindowTracker.h"
#include "ui/MenuActions.h"

#define SECURITY_WIN32
#include <powrprof.h>
#include <security.h>
#include <tlhelp32.h>
#include <winspool.h>
#include <wtsapi32.h>

#include <thread>

namespace tahoe::sys {

namespace {

std::wstring regString(HKEY root, const wchar_t* key, const wchar_t* name) {
    wchar_t buf[MAX_PATH * 2]{};
    DWORD size = sizeof(buf);
    if (RegGetValueW(root, key, name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, buf, &size) != ERROR_SUCCESS) return {};
    return buf;
}

DWORD regDword(const wchar_t* key, const wchar_t* name, DWORD def) {
    DWORD v = def, size = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, nullptr, &v, &size) != ERROR_SUCCESS) return def;
    return v;
}

std::wstring systemPath(const wchar_t* file) {
    wchar_t dir[MAX_PATH];
    GetSystemDirectoryW(dir, MAX_PATH);
    return std::wstring(dir) + L"\\" + file;
}

bool fileExists(const std::wstring& path) {
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

} // namespace

// ───────────────────────────── экран и сеанс ─────────────────────────────

bool lockScreen() { return LockWorkStation() != FALSE; }

bool startScreenSaver() {
    // Заставка, выбранная в настройках Windows; если её нет — «Мистификатор» (macOS заставку не выключает)
    std::wstring scr = regString(HKEY_CURRENT_USER, L"Control Panel\\Desktop", L"SCRNSAVE.EXE");
    if (scr.empty() || !fileExists(scr)) scr = systemPath(L"Mystify.scr");
    if (!fileExists(scr)) scr = systemPath(L"scrnsave.scr");
    if (!fileExists(scr)) return false;
    launchApp(scr, L"/s");
    return true;
}

void displaySleep(HWND appWindow) {
    // Сразу нельзя: отпускание кнопки мыши тут же разбудит мониторы. SC_MONITORPOWER обрабатывает DefWindowProc
    // любого окна верхнего уровня — шлём его своему окну приложения
    std::thread([appWindow] {
        Sleep(600);
        PostMessageW(appWindow, WM_SYSCOMMAND, SC_MONITORPOWER, 2);
    }).detach();
}

bool switchUser() {
    // Как «Сменить пользователя» в «Пуске»: экран входа, программы продолжают работать
    return WTSDisconnectSession(WTS_CURRENT_SERVER_HANDLE, WTS_CURRENT_SESSION, FALSE) != FALSE;
}

std::wstring userDisplayName() {
    wchar_t buf[256]{};
    ULONG size = (ULONG)std::size(buf);
    if (GetUserNameExW(NameDisplay, buf, &size) && buf[0]) return buf;
    DWORD n = (DWORD)std::size(buf);
    if (GetUserNameW(buf, &n)) return buf;
    return L"Пользователь";
}

// ───────────────────────────── питание ─────────────────────────────

PowerState powerState() {
    PowerState s;
    SYSTEM_POWER_STATUS ps{};
    if (!GetSystemPowerStatus(&ps)) return s;
    s.onAC = ps.ACLineStatus != 0;
    s.hasBattery = ps.BatteryFlag != 128 && ps.BatteryFlag != 255 && ps.BatteryLifePercent <= 100;
    s.charging = s.hasBattery && (ps.BatteryFlag & 8) != 0;
    s.saver = ps.SystemStatusFlag != 0;
    s.percent = s.hasBattery ? ps.BatteryLifePercent : -1;
    return s;
}

std::vector<PowerPlan> powerPlans() {
    std::vector<PowerPlan> out;
    GUID* active = nullptr;
    PowerGetActiveScheme(nullptr, &active);
    for (ULONG i = 0;; ++i) {
        GUID g{};
        DWORD size = sizeof(g);
        if (PowerEnumerate(nullptr, nullptr, nullptr, ACCESS_SCHEME, i, reinterpret_cast<UCHAR*>(&g), &size) != ERROR_SUCCESS) break;
        PowerPlan p;
        p.guid = g;
        DWORD bytes = 0;
        if (PowerReadFriendlyName(nullptr, &g, nullptr, nullptr, nullptr, &bytes) == ERROR_SUCCESS && bytes > 0) {
            std::wstring name(bytes / sizeof(wchar_t), L'\0');
            if (PowerReadFriendlyName(nullptr, &g, nullptr, nullptr, reinterpret_cast<UCHAR*>(name.data()), &bytes) == ERROR_SUCCESS) {
                name.resize(wcsnlen(name.c_str(), name.size()));
                p.name = name;
            }
        }
        p.active = active && IsEqualGUID(*active, g);
        if (!p.name.empty()) out.push_back(std::move(p));
    }
    if (active) LocalFree(active);
    return out;
}

bool setPowerPlan(const GUID& guid) { return PowerSetActiveScheme(nullptr, &guid) == ERROR_SUCCESS; }

// ───────────────────────────── универсальный доступ ─────────────────────────────

bool processRunning(const wchar_t* exeName) {
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return false;
    PROCESSENTRY32W pe{sizeof(pe)};
    bool found = false;
    for (BOOL ok = Process32FirstW(snap, &pe); ok && !found; ok = Process32NextW(snap, &pe))
        found = _wcsicmp(pe.szExeFile, exeName) == 0;
    CloseHandle(snap);
    return found;
}

bool magnifierOn() { return processRunning(L"Magnify.exe"); }

void setMagnifier(bool on) {
    if (on) {
        launchApp(systemPath(L"Magnify.exe"));
        return;
    }
    // Окно лупы закрывается как обычное; не нашли — Win+Esc (стандартное сочетание выхода из лупы)
    if (HWND w = FindWindowW(L"MagUIClass", nullptr)) PostMessageW(w, WM_CLOSE, 0, 0);
    else sendKeys(parseKeys(L"Win+Esc"));
}

bool narratorOn() { return processRunning(L"Narrator.exe"); }
void toggleNarrator() { sendKeys(parseKeys(L"Win+Ctrl+Enter")); }

bool onscreenKeyboardOn() { return FindWindowW(L"OSKMainClass", nullptr) != nullptr || processRunning(L"osk.exe"); }

void setOnscreenKeyboard(bool on) {
    if (on) {
        launchApp(systemPath(L"osk.exe"));
        return;
    }
    if (HWND w = FindWindowW(L"OSKMainClass", nullptr)) PostMessageW(w, WM_CLOSE, 0, 0);
}

bool liveCaptionsOn() { return processRunning(L"LiveCaptions.exe"); }
void toggleLiveCaptions() { sendKeys(parseKeys(L"Win+Ctrl+L")); }

bool colorFiltersOn() { return regDword(L"Software\\Microsoft\\ColorFiltering", L"Active", 0) != 0; }

bool toggleColorFilters() {
    // Фильтры цвета переключает только сочетание Win+Ctrl+C, и то если оно разрешено в настройках
    if (regDword(L"Software\\Microsoft\\ColorFiltering", L"HotkeyEnabled", 0) == 0) return false;
    sendKeys(parseKeys(L"Win+Ctrl+C"));
    return true;
}

bool stickyKeysOn() {
    STICKYKEYS sk{sizeof(sk)};
    return SystemParametersInfoW(SPI_GETSTICKYKEYS, sizeof(sk), &sk, 0) && (sk.dwFlags & SKF_STICKYKEYSON);
}

void setStickyKeys(bool on) {
    STICKYKEYS sk{sizeof(sk)};
    if (!SystemParametersInfoW(SPI_GETSTICKYKEYS, sizeof(sk), &sk, 0)) return;
    sk.dwFlags = on ? (sk.dwFlags | SKF_STICKYKEYSON) : (sk.dwFlags & ~SKF_STICKYKEYSON);
    SystemParametersInfoW(SPI_SETSTICKYKEYS, sizeof(sk), &sk, SPIF_SENDCHANGE);
}

// ───────────────────────────── окна ─────────────────────────────

std::vector<HWND> visibleWindowsInZOrder(HMONITOR monitor) {
    struct Ctx {
        HMONITOR monitor;
        std::vector<HWND> out;
    } ctx{monitor, {}};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto& c = *reinterpret_cast<Ctx*>(lp);
            if (!IsWindowVisible(h) || IsIconic(h) || !WindowTracker::isTaskbarWindow(h)) return TRUE;
            DWORD cloaked = 0;
            if (SUCCEEDED(DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked) return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid == GetCurrentProcessId()) return TRUE; // свои окна (настройки, галерея) не раскладываем
            if (c.monitor && MonitorFromWindow(h, MONITOR_DEFAULTTONEAREST) != c.monitor) return TRUE;
            c.out.push_back(h);
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&ctx));
    return ctx.out;
}

int tileWindows(TileLayout layout) {
    HWND fg = GetForegroundWindow();
    HMONITOR mon = MonitorFromWindow(fg ? fg : GetDesktopWindow(), MONITOR_DEFAULTTOPRIMARY);
    std::vector<HWND> wins = visibleWindowsInZOrder(mon);
    // Активное окно — первым, остальные — как лежат
    if (fg) {
        auto it = std::find(wins.begin(), wins.end(), fg);
        if (it != wins.end()) std::rotate(wins.begin(), it, it + 1);
    }
    MONITORINFO mi{sizeof(mi)};
    if (wins.empty() || !GetMonitorInfoW(mon, &mi)) return 0;
    const RECT& w = mi.rcWork; // без строки меню и Dock (их место зарезервировано)
    const LONG cx = (w.left + w.right) / 2, cy = (w.top + w.bottom) / 2;
    std::vector<RECT> slots;
    switch (layout) {
    case TileLayout::LeftRight: slots = {{w.left, w.top, cx, w.bottom}, {cx, w.top, w.right, w.bottom}}; break;
    case TileLayout::Quarters:
        slots = {{w.left, w.top, cx, cy}, {cx, w.top, w.right, cy}, {w.left, cy, cx, w.bottom}, {cx, cy, w.right, w.bottom}};
        break;
    case TileLayout::LeftQuarters: slots = {{w.left, w.top, cx, w.bottom}, {cx, w.top, w.right, cy}, {cx, cy, w.right, w.bottom}}; break;
    }
    const size_t n = std::min(slots.size(), wins.size());
    wins.resize(n);
    slots.resize(n);
    // Раскладка — в отдельном потоке. ShowWindow(SW_RESTORE) чужому окну синхронна (ждёт, пока программа обработает
    // восстановление), и у зависшей программы ожидание не кончалось — висел поток окон оболочки. ShowWindowAsync тут
    // не годится: сразу после неё окно ещё «развёрнутое», а толщину невидимых рамок (разница GetWindowRect и
    // EXTENDED_FRAME_BOUNDS) нужно мерить у восстановленного окна — у развёрнутого она другая (сверху рамка уходит за
    // край экрана, у восстановленного её нет), и окно встало бы со щелями. В своём потоке ожидание никому не мешает,
    // а размеры считаются точно, как раньше. Зависшее развёрнутое окно (IsHungAppWindow) пропускаем, чтобы оно не
    // задерживало раскладку остальных.
    std::thread([wins = std::move(wins), slots = std::move(slots)] {
        for (size_t i = 0; i < wins.size(); ++i) {
            HWND h = wins[i];
            if (!IsWindow(h)) continue;
            if (IsZoomed(h)) {
                if (IsHungAppWindow(h)) continue;
                ShowWindow(h, SW_RESTORE);
            }
            // У окон Windows 10/11 невидимые рамки: видимая часть окна — DWMWA_EXTENDED_FRAME_BOUNDS
            RECT rc{}, frame{};
            GetWindowRect(h, &rc);
            if (FAILED(DwmGetWindowAttribute(h, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame)))) frame = rc;
            const RECT& s = slots[i];
            const LONG l = s.left - (frame.left - rc.left), t = s.top - (frame.top - rc.top);
            const LONG r = s.right + (rc.right - frame.right), b = s.bottom + (rc.bottom - frame.bottom);
            SetWindowPos(h, nullptr, l, t, r - l, b - t, SWP_NOZORDER | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
        }
    }).detach();
    return (int)n;
}

// ───────────────────────────── приложения ─────────────────────────────

bool packagedAppInstalled(const wchar_t* aumid) {
    ComPtr<IShellItem> item;
    const std::wstring path = std::wstring(L"shell:AppsFolder\\") + aumid;
    return SUCCEEDED(SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&item)));
}

void openPrintQueue() {
    wchar_t name[512]{};
    DWORD size = (DWORD)std::size(name);
    if (GetDefaultPrinterW(name, &size) && name[0]) {
        launchApp(L"rundll32.exe", std::wstring(L"printui.dll,PrintUIEntry /o /n \"") + name + L"\"");
        return;
    }
    openShellPath(L"ms-settings:printers");
}

} // namespace tahoe::sys
