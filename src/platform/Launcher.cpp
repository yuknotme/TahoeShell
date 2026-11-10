#include "platform/Launcher.h"
#include "core/Log.h"

#include <shlobj.h>
#include <thread>

namespace tahoe {

namespace prefs {
std::string pageForUri(const std::wstring& uri); // settings/PrefsApp.cpp: страница «Системных настроек» для ms-settings:…
}

namespace {

std::wstring g_settingsExe, g_settingsArgs;
std::function<void(HWND)> g_beforeMinimize;
std::function<bool(HWND)> g_restoreHook;
std::function<void(const std::vector<HWND>&)> g_hideHook;
std::function<void()> g_showHiddenHook;

void shellExecuteAsync(std::wstring file, std::wstring args);

// ms-settings:… с нашей страницей — в «Системные настройки» TahoeShell
bool routeToSettings(const std::wstring& target) {
    if (g_settingsExe.empty() || _wcsnicmp(target.c_str(), L"ms-settings:", 12) != 0) return false;
    if (prefs::pageForUri(target).empty()) return false; // такой страницы у нас нет — пусть открывает Windows
    return openSettingsApp(target);
}

void shellExecuteAsync(std::wstring file, std::wstring args) {
    // Запускаем по щелчку (Dock, меню, Spotlight): право выйти на передний план есть у нас (щелчок получили мы), а не у
    // нового процесса — Windows открыла бы его окно неактивным, и первый щелчок в нём только активировал бы окно.
    // Передаём право сейчас, пока оно наше (в отдельном потоке запуск может начаться позже)
    AllowSetForegroundWindow(ASFW_ANY);
    std::thread([file = std::move(file), args = std::move(args)] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        SHELLEXECUTEINFOW sei{sizeof(sei)};
        sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
        sei.lpVerb = L"open";
        sei.lpFile = file.c_str();
        sei.lpParameters = args.empty() ? nullptr : args.c_str();
        sei.nShow = SW_SHOWNORMAL;
        if (!ShellExecuteExW(&sei)) TLOG("launch: failed %s (%lu)", narrow(file).c_str(), GetLastError());
        CoUninitialize();
    }).detach();
}

} // namespace

void setSettingsApp(const std::wstring& exe, const std::wstring& args) {
    g_settingsExe = exe;
    g_settingsArgs = args;
}

const std::wstring& settingsAppExe() { return g_settingsExe; }
const std::wstring& settingsAppArgs() { return g_settingsArgs; }

bool openSettingsApp(const std::wstring& pane) {
    if (g_settingsExe.empty()) return false;
    std::wstring args = g_settingsArgs;
    if (!pane.empty()) args += L" --pane \"" + pane + L"\"";
    // Уже открытое окно приложение поднимет само (второй запуск передаёт ему страницу и право выйти вперёд)
    shellExecuteAsync(g_settingsExe, args);
    return true;
}

void launchApp(const std::wstring& source, const std::wstring& args) {
    if (args.empty() && routeToSettings(source)) return;
    if (source.rfind(L"aumid:", 0) == 0)
        shellExecuteAsync(L"shell:AppsFolder\\" + source.substr(6), args);
    else
        shellExecuteAsync(source, args);
}

void openShellPath(const std::wstring& path) {
    if (routeToSettings(path)) return;
    shellExecuteAsync(path, {});
}

void revealInExplorer(const std::wstring& path) {
    shellExecuteAsync(L"explorer.exe", L"/select,\"" + path + L"\"");
}

void setRestoreHook(std::function<bool(HWND)> fn) { g_restoreHook = std::move(fn); }

void activateWindow(HWND hwnd) {
    if (!IsWindow(hwnd)) return;
    if (IsIconic(hwnd) && g_restoreHook && g_restoreHook(hwnd)) return; // обратный «Джинн»: развернётся в его конце
    activateWindowNow(hwnd);
}

bool showWindowCommand(HWND hwnd, int cmd) {
    if (!IsWindow(hwnd)) return false;
    if (ShowWindowAsync(hwnd, cmd)) return true;
    // Своё окно ShowWindowAsync показывает сразу и возвращает «было ли видно» — FALSE там не отказ
    if (GetWindowThreadProcessId(hwnd, nullptr) == GetCurrentThreadId()) return true;
    const WPARAM sc = cmd == SW_MINIMIZE || cmd == SW_SHOWMINIMIZED || cmd == SW_SHOWMINNOACTIVE ? SC_MINIMIZE
                      : cmd == SW_MAXIMIZE                                                       ? SC_MAXIMIZE
                                                                                                 : SC_RESTORE;
    // SC_RESTORE у развёрнутого (не свёрнутого) окна вернуло бы ему обычный размер — только свёрнутому
    if (sc == SC_RESTORE && !IsIconic(hwnd)) return false;
    TLOG("window %p does not take ShowWindow (elevated?) - system command %s", (void*)hwnd,
         sc == SC_MINIMIZE ? "minimize" : sc == SC_MAXIMIZE ? "maximize" : "restore");
    return PostMessageW(hwnd, WM_SYSCOMMAND, sc, 0) != FALSE;
}

// Чужое окно программы «поверх всех» выше hwnd, которое заходит на него (самое верхнее такое). Не в счёт: подсказки и
// панели инструментов (WS_EX_TOOLWINDOW), окна без активации и прозрачные для мыши (оверлеи), свёрнутые и скрытые
// системой (cloaked), а также накрывающие весь монитор — полноэкранное (Dock тогда и так прячется) и оверлеи игр
static HWND appTopmostAbove(HWND hwnd) {
    RECT mine{};
    if (!GetWindowRect(hwnd, &mine)) return nullptr;
    const DWORD self = GetCurrentProcessId();
    HWND found = nullptr;
    for (HWND p = GetWindow(hwnd, GW_HWNDPREV); p; p = GetWindow(p, GW_HWNDPREV)) {
        if (!IsWindowVisible(p) || IsIconic(p)) continue;
        const LONG ex = GetWindowLongW(p, GWL_EXSTYLE);
        if (!(ex & WS_EX_TOPMOST) || (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT))) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(p, &pid);
        if (pid == self) continue;
        BOOL cloaked = FALSE;
        DwmGetWindowAttribute(p, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
        RECT r{}, x{};
        if (cloaked || !GetWindowRect(p, &r) || !IntersectRect(&x, &r, &mine)) continue;
        MONITORINFO mi{sizeof(mi)};
        constexpr LONG kSlackPx = 2;
        if (GetMonitorInfoW(MonitorFromRect(&r, MONITOR_DEFAULTTONEAREST), &mi) && r.left <= mi.rcMonitor.left + kSlackPx &&
            r.top <= mi.rcMonitor.top + kSlackPx && r.right >= mi.rcMonitor.right - kSlackPx && r.bottom >= mi.rcMonitor.bottom - kSlackPx)
            continue;
        found = p; // идём вверх — нужен самый верхний
    }
    return found;
}

bool keepTopmost(HWND hwnd) {
    if (!hwnd || !IsWindow(hwnd)) return false;
    // Выше в порядке окон есть видимое окно без «поверх всех» — значит, окно выпало из своего слоя
    bool below = false;
    for (HWND p = GetWindow(hwnd, GW_HWNDPREV); p && !below; p = GetWindow(p, GW_HWNDPREV))
        below = IsWindowVisible(p) && !(GetWindowLongW(p, GWL_EXSTYLE) & WS_EX_TOPMOST);
    if (below) {
        SetWindowPos(hwnd, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        return true;
    }
    // [M] У Mac Dock и строка меню выше окон программ, даже «поверх всех» (их уровень выше плавающих окон). Windows ставит
    // такое окно (Claude), когда оно становится активным, наверх слоя «поверх всех» — над нашими, и его край накрывал
    // подписи над значками Dock (снимок пользователя). Встаём сразу над ним: наши меню и окна, что выше, остаются выше
    HWND app = appTopmostAbove(hwnd);
    if (!app) return false;
    HWND over = GetWindow(app, GW_HWNDPREV);
    SetWindowPos(hwnd, over && over != hwnd ? over : HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    return true;
}

bool isElevatedWindow(HWND hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid || pid == GetCurrentProcessId()) return false;
    static DWORD lastPid = 0;
    static bool lastResult = false;
    if (pid == lastPid) return lastResult;
    bool elevated = false;
    if (HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        HANDLE token = nullptr;
        if (OpenProcessToken(proc, TOKEN_QUERY, &token)) {
            // Уровень целостности окна выше нашего — Windows не даёт нам его двигать и сворачивать
            auto level = [](HANDLE t) -> DWORD {
                BYTE buf[64];
                DWORD n = 0;
                if (!GetTokenInformation(t, TokenIntegrityLevel, buf, sizeof(buf), &n)) return 0;
                PSID sid = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buf)->Label.Sid;
                return *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - 1);
            };
            HANDLE self = nullptr;
            if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &self)) {
                elevated = level(token) > level(self);
                CloseHandle(self);
            }
            CloseHandle(token);
        } else {
            elevated = GetLastError() == ERROR_ACCESS_DENIED; // маркер процесса администратора нам не открыть
        }
        CloseHandle(proc);
    }
    lastPid = pid;
    lastResult = elevated;
    return elevated;
}

void activateWindowNow(HWND hwnd) {
    if (!IsWindow(hwnd)) return;
    if (IsIconic(hwnd)) showWindowCommand(hwnd, SW_RESTORE);
    if (SetForegroundWindow(hwnd)) return;
    // Запасной путь: временно разделяем очередь ввода с текущим активным потоком.
    HWND fg = GetForegroundWindow();
    DWORD fgThread = GetWindowThreadProcessId(fg, nullptr);
    DWORD self = GetCurrentThreadId();
    if (fgThread && fgThread != self && AttachThreadInput(self, fgThread, TRUE)) {
        BringWindowToTop(hwnd);
        SetForegroundWindow(hwnd);
        AttachThreadInput(self, fgThread, FALSE);
    }
    if (GetForegroundWindow() != hwnd && GetAncestor(GetForegroundWindow(), GA_ROOTOWNER) != hwnd) {
        TLOG("activate: window %p not let in front (foreground %p) - raised inactive", (void*)hwnd, (void*)GetForegroundWindow());
        SetWindowPos(hwnd, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    }
}

void allowForegroundDuringDrag() {
    // AllowSetForegroundWindow действует, только если право есть у нас самих — на время берём его у активного окна
    HWND fg = GetForegroundWindow();
    const DWORD fgThread = fg ? GetWindowThreadProcessId(fg, nullptr) : 0, self = GetCurrentThreadId();
    const bool attached = fgThread && fgThread != self && AttachThreadInput(self, fgThread, TRUE);
    AllowSetForegroundWindow(ASFW_ANY);
    if (attached) AttachThreadInput(self, fgThread, FALSE);
}

void activateWindows(const std::vector<HWND>& windows) {
    std::vector<HWND> shown;
    for (HWND w : windows)
        if (IsWindow(w) && !IsIconic(w)) shown.push_back(w);
    if (shown.empty()) {
        // Все окна свёрнуты — как на Mac, возвращаем одно (последнее активное)
        if (!windows.empty()) activateWindow(windows.front());
        return;
    }
    // Нижние окна поднимаем без активации, верхнее — активируем: порядок внутри приложения сохраняется.
    // Без SWP_ASYNCWINDOWPOS SetWindowPos чужому окну ждёт его поток — щелчок по значку занятой программы с
    // несколькими окнами подвешивал Dock. Окна потока верхнего окна — асинхронно: подъёмы и активация встают в одну
    // очередь этого потока и выполняются по порядку. Окна других потоков — как раньше, синхронно (асинхронный подъём
    // мог бы выполниться позже активации и встать над верхним окном), кроме зависших: их ждать бессмысленно
    const DWORD frontThread = GetWindowThreadProcessId(shown.front(), nullptr);
    for (size_t i = shown.size(); i-- > 1;) {
        const bool async = GetWindowThreadProcessId(shown[i], nullptr) == frontThread || IsHungAppWindow(shown[i]);
        SetWindowPos(shown[i], HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | (async ? SWP_ASYNCWINDOWPOS : 0));
    }
    activateWindow(shown.front());
}

void killWindowProcess(HWND hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (!pid || pid == GetCurrentProcessId()) return;
    if (HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, pid)) {
        TerminateProcess(h, 1);
        CloseHandle(h);
    }
}

namespace {
std::wstring loginItemPath(const std::wstring& name) {
    PWSTR folder = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Startup, 0, nullptr, &folder))) return {};
    std::wstring safe = name;
    for (wchar_t& c : safe)
        if (wcschr(L"\\/:*?\"<>|", c)) c = L'_';
    std::wstring path = std::wstring(folder) + L"\\" + safe + L".lnk";
    CoTaskMemFree(folder);
    return path;
}
} // namespace

bool loginItemEnabled(const std::wstring& name) {
    std::wstring path = loginItemPath(name);
    return !path.empty() && GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES;
}

void setLoginItem(const std::wstring& name, const std::wstring& source, const std::wstring& args, bool on) {
    std::wstring path = loginItemPath(name);
    if (path.empty()) return;
    if (!on) {
        DeleteFileW(path.c_str());
        return;
    }
    ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) return;
    if (source.rfind(L"aumid:", 0) == 0) {
        // Приложение из Store запускается через папку приложений оболочки
        link->SetPath(L"explorer.exe");
        link->SetArguments((L"shell:AppsFolder\\" + source.substr(6)).c_str());
    } else {
        link->SetPath(source.c_str());
        if (!args.empty()) link->SetArguments(args.c_str());
    }
    ComPtr<IPersistFile> file;
    if (SUCCEEDED(link.As(&file))) file->Save(path.c_str(), TRUE);
}

void setBeforeMinimize(std::function<void(HWND)> fn) { g_beforeMinimize = std::move(fn); }

void beforeMinimize(HWND hwnd) {
    if (g_beforeMinimize && IsWindow(hwnd)) g_beforeMinimize(hwnd);
}

void minimizeWindow(HWND hwnd) {
    if (!IsWindow(hwnd)) return;
    beforeMinimize(hwnd);
    showWindowCommand(hwnd, SW_MINIMIZE);
}

void setHideHooks(std::function<void(const std::vector<HWND>&)> hide, std::function<void()> showAll) {
    g_hideHook = std::move(hide);
    g_showHiddenHook = std::move(showAll);
}

void hideWindows(const std::vector<HWND>& windows) {
    if (g_hideHook) {
        g_hideHook(windows);
        return;
    }
    for (HWND w : windows) minimizeWindow(w);
}

void showHiddenWindows() {
    if (g_showHiddenHook) g_showHiddenHook();
}

void closeWindow(HWND hwnd) {
    if (IsWindow(hwnd)) PostMessageW(hwnd, WM_CLOSE, 0, 0);
}

} // namespace tahoe
