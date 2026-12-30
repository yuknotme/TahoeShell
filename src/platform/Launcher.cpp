#include "platform/Launcher.h"
#include "platform/SteamClient.h"
#include "platform/SerialJobs.h"
#include "platform/ExplorerSelection.h"
#include "core/Log.h"

#include <shlobj.h>
#include <tlhelp32.h>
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

// exe, который запустится по file без аргументов: сам exe или ярлык на него без своих аргументов; иначе пусто
std::wstring plainExe(const std::wstring& file) {
    auto endsWith = [&](const wchar_t* ext) {
        const size_t n = wcslen(ext);
        return file.size() > n && _wcsicmp(file.c_str() + file.size() - n, ext) == 0;
    };
    if (endsWith(L".exe")) return file;
    if (!endsWith(L".lnk")) return {};
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> pf;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || FAILED(link.As(&pf)) ||
        FAILED(pf->Load(file.c_str(), STGM_READ)))
        return {};
    wchar_t path[MAX_PATH]{}, args[1024]{};
    if (FAILED(link->GetPath(path, MAX_PATH, nullptr, 0)) || FAILED(link->GetArguments(args, (int)std::size(args))) || args[0]) return {};
    const size_t n = wcslen(path);
    return n > 4 && _wcsicmp(path + n - 4, L".exe") == 0 ? std::wstring(path) : std::wstring();
}

void shellExecuteAsync(std::wstring file, std::wstring args) {
    // Запускаем по щелчку (Dock, меню, Spotlight): право выйти на передний план есть у нас (щелчок получили мы), а не у
    // нового процесса — Windows открыла бы его окно неактивным, и первый щелчок в нём только активировал бы окно.
    // Передаём право сейчас, пока оно наше (в отдельном потоке запуск может начаться позже)
    AllowSetForegroundWindow(ASFW_ANY);
    std::thread([file = std::move(file), args = std::move(args)] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        launchAppNow(file, args);
        CoUninitialize();
    }).detach();
}

// ───────── повторный запуск фоновой программы (RelaunchGuard) ─────────

// Сколько ждать ответа окна фоновой копии. С SMTO_ABORTIFHUNG Windows сразу отвечает «не отвечает» про окно, которое
// не берёт сообщения 5 с, — дольше ждать незачем
constexpr UINT kHungProbeMs = 5000;
// Сколько вторая копия может жить: обычная передаёт просьбу первой и выходит за доли секунды (Telegram — ~0.5 с).
// Ошибиться в долгую сторону безопасно: сломанной считается, только если у второй на экране окно, а первая так и
// осталась без окон (обычная вторая копия Telegram окон не показывает); всё это время окно ошибки видно
constexpr DWORD kHandoffMs = 2500;

std::wstring processPath(DWORD pid) {
    std::wstring path;
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t buf[MAX_PATH * 2];
        DWORD n = (DWORD)std::size(buf);
        if (QueryFullProcessImageNameW(h, 0, buf, &n)) path.assign(buf, n);
        CloseHandle(h);
    }
    return path;
}

std::wstring fullPath(const std::wstring& p) {
    wchar_t buf[MAX_PATH * 2];
    DWORD n = GetFullPathNameW(p.c_str(), (DWORD)std::size(buf), buf, nullptr);
    if (!n || n >= std::size(buf)) return p;
    // Короткие имена (WHOISL~1) — в полные: так путь отдаёт QueryFullProcessImageName
    wchar_t full[MAX_PATH * 2];
    const DWORD m = GetLongPathNameW(buf, full, (DWORD)std::size(full));
    return m && m < std::size(full) ? std::wstring(full, m) : std::wstring(buf, n);
}

// Путь с регистром букв, как на диске (c:\users\…\telegram.exe → C:\Users\…\Telegram.exe). По частям через
// FindFirstFile, а не GetFinalPathNameByHandle: та раскрыла бы и ссылки на папки — путь стал бы другим не только буквами
std::wstring realCase(const std::wstring& path) {
    if (path.size() < 3 || path[1] != L':' || (path[2] != L'\\' && path[2] != L'/')) return {};
    std::wstring out{(wchar_t)towupper(path[0]), L':'};
    size_t pos = 3;
    while (pos < path.size()) {
        size_t next = path.find_first_of(L"\\/", pos);
        if (next == std::wstring::npos) next = path.size();
        const std::wstring part = path.substr(pos, next - pos);
        pos = next + 1;
        if (part.empty()) continue;
        if (part.find_first_of(L"*?") != std::wstring::npos) return {};
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((out + L"\\" + part).c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) return {};
        FindClose(h);
        out += L"\\";
        out += fd.cFileName;
    }
    return out;
}

// Процессы этого exe (по полному пути), кроме нашего
std::vector<DWORD> processesOf(const std::wstring& exe) {
    std::vector<DWORD> out;
    const std::wstring want = fullPath(exe);
    const size_t slash = want.find_last_of(L"\\/");
    const std::wstring name = slash == std::wstring::npos ? want : want.substr(slash + 1);
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W pe{sizeof(pe)};
    for (BOOL more = Process32FirstW(snap, &pe); more; more = Process32NextW(snap, &pe))
        if (pe.th32ProcessID != GetCurrentProcessId() && _wcsicmp(pe.szExeFile, name.c_str()) == 0 &&
            _wcsicmp(processPath(pe.th32ProcessID).c_str(), want.c_str()) == 0)
            out.push_back(pe.th32ProcessID);
    CloseHandle(snap);
    return out;
}

// Окна процесса верхнего уровня: есть ли видимые и по одному на поток (проверить, отвечает ли поток)
struct ProcessWindows {
    bool visible = false;
    std::vector<HWND> probes;
};
ProcessWindows windowsOf(DWORD pid) {
    struct Ctx {
        DWORD pid;
        ProcessWindows w;
        std::vector<DWORD> threads;
    } ctx{pid, {}, {}};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto& c = *reinterpret_cast<Ctx*>(lp);
            DWORD p = 0;
            const DWORD tid = GetWindowThreadProcessId(h, &p);
            if (p != c.pid) return TRUE;
            if (IsWindowVisible(h)) {
                BOOL cloaked = FALSE;
                DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
                if (!cloaked) c.w.visible = true;
            }
            if (std::find(c.threads.begin(), c.threads.end(), tid) == c.threads.end()) {
                c.threads.push_back(tid);
                c.w.probes.push_back(h);
            }
            return TRUE;
        },
        (LPARAM)&ctx);
    return ctx.w;
}

// Отвечает ли хоть один поток окон (поток окон зависшей программы не берёт даже пустое сообщение)
bool responds(const std::vector<HWND>& probes) {
    for (HWND h : probes) {
        DWORD_PTR r = 0;
        if (SendMessageTimeoutW(h, WM_NULL, 0, 0, SMTO_ABORTIFHUNG | SMTO_BLOCK, kHungProbeMs, &r)) return true;
    }
    return probes.empty(); // окон нет — проверить нечем, считаем живой
}

bool alive(DWORD pid) {
    HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
    if (!h) return false;
    const bool running = WaitForSingleObject(h, 0) == WAIT_TIMEOUT;
    CloseHandle(h);
    return running;
}

void endProcess(DWORD pid) {
    if (HANDLE h = OpenProcess(PROCESS_TERMINATE | SYNCHRONIZE, FALSE, pid)) {
        TerminateProcess(h, 1);
        WaitForSingleObject(h, 3000); // файлы и имя программы освобождаются только с концом процесса
        CloseHandle(h);
    }
}

} // namespace

RelaunchGuard beforeRelaunch(const std::wstring& exe) {
    RelaunchGuard g;
    // Окон у основного процесса Steam обычно нет даже при открытом клиенте.
    // Не считать его зависшей фоновой копией и не завершать идущую игру.
    if (exe.empty() || steam::isClient(exe) || !steam::clientForHelper(exe).empty()) return g;
    // Только единственная копия: у Chrome, Discord и других программ из многих процессов «фоновые» процессы — норма
    const std::vector<DWORD> pids = processesOf(exe);
    if (pids.size() != 1) return g;
    const ProcessWindows w = windowsOf(pids.front());
    if (w.visible) return g; // окна на экране — программа живая, запуск просто покажет её
    if (!responds(w.probes)) {
        // Как «Завершить принудительно» у Mac: окон на экране у неё нет, терять нечего
        TLOG("launch: background %s (pid %lu) not responding - ended before launch", narrow(exe).c_str(), (unsigned long)pids.front());
        endProcess(pids.front());
        return g;
    }
    g.exe = exe;
    g.oldPid = pids.front();
    return g;
}

bool launchAppNow(const std::wstring& file, const std::wstring& args) {
    if (auto client = steam::clientForHelper(file); !client.empty())
        return launchAppNow(client, steam::mainArgs); // старая запись с WebHelper (в том числе в Spotlight)
    // Программа без аргументов, уже работающая в фоне, — со страховкой от сломанной фоновой копии (RelaunchGuard)
    const std::wstring exe = args.empty() ? plainExe(file) : std::wstring();
    const RelaunchGuard guard = exe.empty() ? RelaunchGuard{} : beforeRelaunch(exe);
    // [M 17.11] Telegram узнаёт свою работающую копию по пути к exe с учётом регистра букв (из пути — имя канала связи
    // и AUMID): запущенный «c:\users\…\telegram.exe» (так значок хранил Dock, путь — из MyDockFinder) и «C:\Users\…\
    // Telegram.exe» (меню «Пуск», уведомление) друг друга не видят, вторая падает с «Could not start Telegram Desktop».
    // Запускаем тем же путём, что у работающей копии, буква в букву; копии нет — путём как на диске
    std::wstring target = file;
    if (!exe.empty()) {
        const std::vector<DWORD> running = processesOf(exe);
        const std::wstring same = running.empty() ? realCase(fullPath(exe)) : processPath(running.front());
        if (!same.empty() && same != exe) {
            TLOG("launch: %s - as %s (%s)", narrow(exe).c_str(), narrow(same).c_str(), running.empty() ? "letter case on disk" : "path of running copy");
            target = same;
        }
    }
    bool launched = false;
    auto run = [&](bool watch) {
        SHELLEXECUTEINFOW sei{sizeof(sei)};
        sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI | (watch ? SEE_MASK_NOCLOSEPROCESS : 0);
        sei.lpVerb = L"open";
        sei.lpFile = target.c_str();
        sei.lpParameters = args.empty() ? nullptr : args.c_str();
        sei.nShow = SW_SHOWNORMAL;
        launched = ShellExecuteExW(&sei) != FALSE;
        if (!launched) {
            TLOG("launch: failed %s (%lu)", narrow(target).c_str(), GetLastError());
            return false;
        }
        bool failed = false;
        if (watch) failed = relaunchFailed(guard, sei.hProcess);
        if (sei.hProcess) CloseHandle(sei.hProcess);
        return failed;
    };
    if (run(guard.oldPid != 0)) {
        AllowSetForegroundWindow(ASFW_ANY);
        run(false); // обе копии закрыты — обычный запуск, один раз
    }
    return launched;
}

bool relaunchFailed(const RelaunchGuard& g, HANDLE newProcess) {
    if (!g.oldPid) return false;
    HANDLE own = nullptr;
    DWORD newPid = newProcess ? GetProcessId(newProcess) : 0;
    if (!newProcess) {
        for (DWORD pid : processesOf(g.exe))
            if (pid != g.oldPid) {
                newPid = pid;
                break;
            }
        if (!newPid || !(own = OpenProcess(SYNCHRONIZE, FALSE, newPid))) return false;
        newProcess = own;
    }
    const bool exited = WaitForSingleObject(newProcess, kHandoffMs) != WAIT_TIMEOUT;
    if (own) CloseHandle(own);
    if (exited || !newPid || newPid == g.oldPid) return false;
    // Вторая копия осталась. Нормально — если первая показала окно (передача прошла) или вторая работает сама без окна
    // на экране (ещё грузится); сломано — первая жива, но окна так и нет, а у второй на экране окно (ошибка)
    if (!alive(g.oldPid) || windowsOf(g.oldPid).visible || !windowsOf(newPid).visible) return false;
    TLOG("launch: %s - second copy (pid %lu) did not hand over to background one (pid %lu): both ended, launching again",
         narrow(g.exe).c_str(), (unsigned long)newPid, (unsigned long)g.oldPid);
    endProcess(newPid);
    endProcess(g.oldPid);
    return true;
}

namespace {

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
    if (path.empty() || path.find_first_of(L"\"\r\n") != std::wstring::npos || path.find(L'\0') != std::wstring::npos) return;
    // Полный PIDL нужен и для самой папки, и для имени с запятой. Разбор UNC —
    // только вне потока интерфейса. Ограничиваем и число ожидающих переходов.
    static SerialJobs selections;
    selections.submit([path] {
        if (SUCCEEDED(selectInFolder(path))) return;
        // Старая оболочка или нет обработчика выбора.
        launchAppNow(L"explorer.exe", L"/select,\"" + path + L"\"");
    },8,false);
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
