// TahoeHookHost.exe (TahoeHookHost32.exe) — ставит крючок TahoeHook(32).dll (hook/MinimizeHook.cpp) на потоки окон
// программ: своей разрядности (64-битный помощник — 64-битные программы, 32-битный — 32-битные) и своих прав
// (--role normal — обычные программы, запускает оболочка; --role elevated — программы администратора, запускается
// заданием планировщика с наивысшими правами и сам запускает 32-битного помощника с теми же правами). Крючок — на
// поток, а не на всю систему: только окна программ, без игр (античит), без самой оболочки.
//
// Окна — сразу все (EnumWindows) и каждое новое (EVENT_OBJECT_CREATE, ещё до показа: крючок должен успеть к открытию
// первого окна программы; и EVENT_OBJECT_SHOW). Живёт, пока жива оболочка (её процесс — по окну
// шлюза); второй такой же помощник не запускается (мьютекс). Журнал — %LOCALAPPDATA%\TahoeShell\hookhost-<разрядность>-<роль>.txt
#include <windows.h>
#include <winioctl.h>
#include <shlobj.h>
#include <cstdarg>
#include <dwmapi.h>
#include <cstdio>
#include <cwchar>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include "HookProtocol.h"

namespace {

#ifdef _WIN64
constexpr int kBits = 64;
constexpr wchar_t kDll[] = L"TahoeHook.dll";
#else
constexpr int kBits = 32;
constexpr wchar_t kDll[] = L"TahoeHook32.dll";
#endif

FILE* g_log = nullptr;
bool g_elevated = false; // роль: программы администратора
HMODULE g_dll = nullptr;
HOOKPROC g_proc = nullptr, g_wndProc = nullptr;
DWORD g_shellPid = 0;
struct ThreadHooks {
    HHOOK cbt = nullptr, wnd = nullptr;
};
std::unordered_map<DWORD, ThreadHooks> g_hooks; // поток → крючки
std::unordered_map<DWORD, bool> g_processOk; // процесс → брать ли его окна (решается один раз)
int g_failures = 0;

void log(const char* fmt, ...) {
    if (!g_log) return;
    SYSTEMTIME st;
    GetLocalTime(&st);
    fprintf(g_log, "[%02d:%02d:%02d.%03d] ", st.wHour, st.wMinute, st.wSecond, st.wMilliseconds);
    va_list a;
    va_start(a, fmt);
    vfprintf(g_log, fmt, a);
    va_end(a);
    fputc('\n', g_log);
    fflush(g_log);
}

// Уровень целостности процесса (SECURITY_MANDATORY_*); не прочитать — значит, выше нашего (обычному помощнику
// токен программы администратора не открыть)
DWORD integrityOf(HANDLE proc) {
    HANDLE token = nullptr;
    if (!OpenProcessToken(proc, TOKEN_QUERY, &token)) return SECURITY_MANDATORY_HIGH_RID;
    DWORD level = SECURITY_MANDATORY_HIGH_RID;
    BYTE buf[64];
    DWORD n = 0;
    if (GetTokenInformation(token, TokenIntegrityLevel, buf, sizeof(buf), &n)) {
        PSID sid = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buf)->Label.Sid;
        level = *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - 1);
    }
    CloseHandle(token);
    return level;
}

// [M] Игры — без крючка: античиты считают чужую библиотеку в игре подозрительной. Игры узнаём по папкам магазинов и по
// окнам движков
bool gamePath(std::wstring path) {
    for (auto& c : path) c = (wchar_t)towlower(c);
    static const wchar_t* const kFolders[] = {L"\\steamapps\\", L"\\epic games\\", L"\\riot games\\", L"\\battle.net\\", L"\\ea games\\",
                                              L"\\electronic arts\\", L"\\ubisoft game launcher\\games\\", L"\\gog galaxy\\games\\",
                                              L"\\xboxgames\\", L"\\rockstar games\\", L"\\wargaming.net\\",
                                              L"\\riot vanguard\\", L"\\easyanticheat", L"\\battleye\\", L"\\faceit"};
    for (const wchar_t* f : kFolders)
        if (path.find(f) != std::wstring::npos) return true;
    return false;
}

bool processOk(DWORD pid) {
    auto it = g_processOk.find(pid);
    if (it != g_processOk.end()) return it->second;
    bool ok = false;
    std::wstring path;
    if (HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t buf[MAX_PATH * 2];
        DWORD n = (DWORD)std::size(buf);
        if (QueryFullProcessImageNameW(proc, 0, buf, &n)) path.assign(buf, n);
        USHORT machine = IMAGE_FILE_MACHINE_UNKNOWN, native = IMAGE_FILE_MACHINE_UNKNOWN;
        const bool wow = IsWow64Process2(proc, &machine, &native) && machine != IMAGE_FILE_MACHINE_UNKNOWN; // 32-битная на 64-битной
        const bool bitsOk = kBits == 32 ? wow : !wow;
        const DWORD il = integrityOf(proc);
        const bool roleOk = g_elevated ? il >= SECURITY_MANDATORY_HIGH_RID : il < SECURITY_MANDATORY_HIGH_RID;
        std::wstring name = path.substr(path.find_last_of(L'\\') + 1);
        for (auto& c : name) c = (wchar_t)towlower(c);
        const bool ours = name == L"tahoeshell.exe" || name.rfind(L"tahoehookhost", 0) == 0;
        ok = bitsOk && roleOk && !path.empty() && !ours && !gamePath(path);
        CloseHandle(proc);
    }
    g_processOk[pid] = ok;
    return ok;
}

// Окно программы: верхнего уровня, не панель инструментов, своё (без владельца) или явно для панели задач
// Только что созданное окно видно ещё не бывало: [M] служебные окна (OLE, IME, GDI+) заводят все программы, и у игры вне папок
// магазинов такое окно появляется в том же потоке раньше окна движка — крючок попал бы в игру. Поэтому до показа берём только окна
// с рамкой, как у окна программы (см. transitionWindow в hook/MinimizeHook.cpp)
bool framedWindow(HWND hwnd) {
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE);
    return !(style & WS_CHILD) && ((style & WS_CAPTION) == WS_CAPTION || (style & (WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX)));
}

bool appWindow(HWND hwnd, bool created = false) {
    if (GetAncestor(hwnd, GA_ROOT) != hwnd || !(created ? framedWindow(hwnd) : IsWindowVisible(hwnd))) return false;
    const LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if (ex & WS_EX_TOOLWINDOW) return false;
    if (GetWindow(hwnd, GW_OWNER) && !(ex & WS_EX_APPWINDOW)) return false;
    wchar_t cls[64] = L"";
    GetClassNameW(hwnd, cls, (int)std::size(cls));
    return wcscmp(cls, L"UnityWndClass") != 0 && wcscmp(cls, L"UnrealWindow") != 0; // игры (см. gamePath)
}

// [M] Окна Проводника, чей поток сворачивает чужие окна: Win+D, Win+M, «Свернуть все», встряхивание (Win+Home). Чужое окно
// Windows сворачивает в потоке того, кто сворачивает (прототип: ShowWindow из другого процесса — HCBT_MINMAX в потоке окна
// не приходит, ShowWindowAsync — приходит), и Win+D проходил мимо крючков на потоках окон программ
bool shellWindow(HWND hwnd) {
    wchar_t cls[64] = L"";
    GetClassNameW(hwnd, cls, (int)std::size(cls));
    return wcscmp(cls, L"Shell_TrayWnd") == 0 || wcscmp(cls, L"Shell_SecondaryTrayWnd") == 0 || wcscmp(cls, L"Progman") == 0 ||
           wcscmp(cls, L"WorkerW") == 0;
}

// Процесс — Проводник (окна WorkerW заводят и другие программы)
bool explorerProcess(DWORD pid) {
    static std::unordered_map<DWORD, bool> known;
    auto it = known.find(pid);
    if (it != known.end()) return it->second;
    bool yes = false;
    if (HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t buf[MAX_PATH * 2];
        DWORD n = (DWORD)std::size(buf);
        if (QueryFullProcessImageNameW(proc, 0, buf, &n)) {
            const wchar_t* name = wcsrchr(buf, L'\\');
            yes = name && _wcsicmp(name + 1, L"explorer.exe") == 0;
        }
        CloseHandle(proc);
    }
    return known[pid] = yes;
}

void consider(HWND hwnd, bool created = false) {
    DWORD pid = 0;
    const DWORD tid = GetWindowThreadProcessId(hwnd, &pid);
    const bool app = appWindow(hwnd, created), shell = !app && shellWindow(hwnd) && explorerProcess(pid);
    if (!app && !shell) return;
    if (!tid || pid == GetCurrentProcessId() || pid == g_shellPid || g_hooks.count(tid) || !processOk(pid)) return;
    HHOOK h = SetWindowsHookExW(WH_CBT, g_proc, g_dll, tid);
    if (!h) {
        if (++g_failures <= 20) log("hook on thread %lu (process %lu) failed: %lu", tid, pid, GetLastError());
        g_processOk[pid] = false; // не пробовать на каждом окне
        return;
    }
    // Потоку рабочего стола и панели задач открытие и закрытие окон не нужны
    g_hooks[tid] = ThreadHooks{h, app ? SetWindowsHookExW(WH_CALLWNDPROC, g_wndProc, g_dll, tid) : nullptr};
    // Название — латиницей (журнал — в кодировке ANSI: эмодзи и кириллица в %ls обрывали строку)
    wchar_t title[96] = L"", cls[64] = L"";
    GetWindowTextW(hwnd, title, (int)std::size(title));
    GetClassNameW(hwnd, cls, (int)std::size(cls));
    auto ascii = [](const wchar_t* s) {
        std::string out;
        for (; *s && out.size() < 80; ++s) out += *s >= 32 && *s < 127 ? (char)*s : '?';
        return out;
    };
    log("hooked thread %lu of process %lu (window %p [%s] '%s'), %zu threads", tid, pid, (void*)hwnd, ascii(cls).c_str(), ascii(title).c_str(),
        g_hooks.size());
}

// Потоки, которых уже нет, — из списка (их крючки Windows сняла вместе с потоком); процессы — заново решать по pid
void prune() {
    for (auto it = g_hooks.begin(); it != g_hooks.end();) {
        HANDLE t = OpenThread(SYNCHRONIZE, FALSE, it->first);
        const bool alive = t && WaitForSingleObject(t, 0) == WAIT_TIMEOUT;
        if (t) CloseHandle(t);
        if (alive) {
            ++it;
            continue;
        }
        UnhookWindowsHookEx(it->second.cbt);
        if (it->second.wnd) UnhookWindowsHookEx(it->second.wnd);
        it = g_hooks.erase(it);
    }
    g_processOk.clear();
}

void CALLBACK onShow(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD) {
    if (idObject != OBJID_WINDOW || idChild != CHILDID_SELF || !hwnd) return;
    const bool created = event == EVENT_OBJECT_CREATE;
    // [M] Анимация открытия Windows выключается и из другого процесса, если успеть до показа (прототип: по EVENT_OBJECT_CREATE
    // окно появилось одним кадром, даже когда показ идёт сразу за созданием) — поэтому раньше всего остального: крючок
    // к такому показу не успевает, и окно просто появится сразу. Чужого в процесс не приносит: играм тоже можно
    if (created && GetAncestor(hwnd, GA_ROOT) == hwnd && framedWindow(hwnd)) {
        BOOL off = TRUE;
        DwmSetWindowAttribute(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof(off));
    }
    consider(hwnd, created);
}

BOOL CALLBACK enumProc(HWND hwnd, LPARAM) {
    consider(hwnd);
    return TRUE;
}

std::wstring exeDir() {
    wchar_t buf[MAX_PATH * 2];
    const DWORD n = GetModuleFileNameW(nullptr, buf, (DWORD)std::size(buf));
    std::wstring p(buf, n);
    return p.substr(0, p.find_last_of(L'\\') + 1);
}

// [M] Библиотека крючка остаётся загруженной в программе, пока та открыта, и Windows по тому же пути отдаёт ей уже
// загруженную — после пересборки или обновления программы жили бы со старой (и файл рядом с exe был бы занят). Поэтому
// программам — копия с отпечатком содержимого в имени (%LOCALAPPDATA%\TahoeShell\hook\TahoeHook-<отпечаток>.dll):
// новая версия — новое имя. Прежние копии убираются, если их уже никто не держит. Не вышло — сама библиотека
std::wstring hookCopy(const std::wstring& src, const std::wstring& dataDir) {
    if (dataDir.empty()) return src;
    HANDLE f = CreateFileW(src.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (f == INVALID_HANDLE_VALUE) return src;
    uint64_t hash = 1469598103934665603ull; // FNV-1a
    BYTE buf[64 * 1024];
    DWORD got = 0;
    while (ReadFile(f, buf, sizeof(buf), &got, nullptr) && got)
        for (DWORD i = 0; i < got; ++i) hash = (hash ^ buf[i]) * 1099511628211ull;
    CloseHandle(f);
    const std::wstring dir = dataDir + L"\\hook";
    CreateDirectoryW(dir.c_str(), nullptr);
    wchar_t name[64];
    swprintf(name, std::size(name), L"\\TahoeHook%ls-%016llx.dll", kBits == 32 ? L"32" : L"", (unsigned long long)hash);
    const std::wstring dst = dir + name;
    // Другой помощник (администратора) мог успеть первым — тогда его копия
    if (GetFileAttributesW(dst.c_str()) == INVALID_FILE_ATTRIBUTES && !CopyFileW(src.c_str(), dst.c_str(), TRUE) &&
        GetFileAttributesW(dst.c_str()) == INVALID_FILE_ATTRIBUTES)
        return src;
    // Прежние копии своей разрядности
    WIN32_FIND_DATAW fd{};
    const std::wstring mask = dir + (kBits == 32 ? L"\\TahoeHook32-*.dll" : L"\\TahoeHook-*.dll");
    HANDLE find = FindFirstFileW(mask.c_str(), &fd);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            const std::wstring path = dir + L"\\" + fd.cFileName;
            if (_wcsicmp(path.c_str(), dst.c_str()) != 0) DeleteFileW(path.c_str()); // загруженная в программе — не удалится
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    return dst;
}

// ─── «Снимок экрана» над окнами администратора (HookProtocol.h → kCaptureKeyMessage) ───
// Хук клавиатуры оболочки нажатий в окна администратора не видит: Win+Shift+S там доставался «Ножницам». Здесь (права
// администратора) — свой хук: пока впереди окно администратора и оболочка этого хочет (свойство шлюза), сочетания снимка
// наши — шлюзу, Windows их не получает. Впереди обычное окно — ничего не трогаем: там всё делает хук оболочки. Свой поток:
// хук должен отвечать мгновенно, а основной поток ставит крючки в программы

HWND g_gate = nullptr;
UINT g_captureMsg = 0;
DWORD g_keySwallowed = 0; // клавиша, чьё нажатие наше, — её отпускание тоже

bool foregroundElevated() {
    DWORD pid = 0;
    if (HWND fg = GetForegroundWindow()) GetWindowThreadProcessId(fg, &pid);
    if (!pid) return false;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return true; // и нам не открыть — оболочке тем более
    const bool high = integrityOf(proc) >= SECURITY_MANDATORY_HIGH_RID;
    CloseHandle(proc);
    return high;
}

LRESULT CALLBACK captureKeyProc(int code, WPARAM wp, LPARAM lp) {
    if (code != HC_ACTION) return CallNextHookEx(nullptr, code, wp, lp);
    const auto* k = reinterpret_cast<const KBDLLHOOKSTRUCT*>(lp);
    const DWORD vk = k->vkCode;
    const bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
    if (!down && g_keySwallowed == vk) { // отпускание нашего нажатия — тоже наше, кто бы ни был впереди
        g_keySwallowed = 0;
        return 1;
    }
    if (k->flags & LLKHF_INJECTED || !down) return CallNextHookEx(nullptr, code, wp, lp);
    const UINT_PTR flags = g_gate ? reinterpret_cast<UINT_PTR>(GetPropW(g_gate, tahoehook::kCaptureProp)) : 0;
    if (!flags) return CallNextHookEx(nullptr, code, wp, lp);
    auto held = [](int v) { return (GetAsyncKeyState(v) & 0x8000) != 0; };
    const bool win = held(VK_LWIN) || held(VK_RWIN), shift = held(VK_SHIFT);
    const bool ctrl = held(VK_CONTROL), alt = held(VK_MENU) || (k->flags & LLKHF_ALTDOWN);
    int action = -1;
    if ((flags & tahoehook::kCaptureSessionOn) && (vk == VK_ESCAPE || vk == VK_RETURN || vk == VK_SPACE || vk == 'C')) action = 3;
    else if ((flags & tahoehook::kCaptureKeysOn) && !alt && (!ctrl || vk == VK_SNAPSHOT)) {
        if (win && shift && (vk == 'S' || vk == '5')) action = 0;
        else if (win && shift && vk == '4') action = 1;
        else if (win && shift && vk == '3') action = 2;
        else if (vk == VK_SNAPSHOT && ctrl) action = shift ? 5 : 4; // активное окно / прошлая область — как в оболочке
        else if (vk == VK_SNAPSHOT) action = win || shift ? 2 : 0;
    }
    if (action < 0 || !foregroundElevated()) return CallNextHookEx(nullptr, code, wp, lp);
    if (g_keySwallowed != vk) { // не повтор при удержании
        if (win) {
            // Win отпустят «пустым» — иначе Windows откроет меню «Пуск» (как в хуке оболочки)
            INPUT in[2]{};
            in[0].type = in[1].type = INPUT_KEYBOARD;
            in[0].ki.wVk = in[1].ki.wVk = 0xE8;
            in[1].ki.dwFlags = KEYEVENTF_KEYUP;
            SendInput(2, in, sizeof(INPUT));
        }
        PostMessageW(g_gate, g_captureMsg, (WPARAM)action, (LPARAM)vk);
    }
    g_keySwallowed = vk;
    return 1;
}

DWORD WINAPI captureKeysThread(void*) {
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    HHOOK hook = SetWindowsHookExW(WH_KEYBOARD_LL, captureKeyProc, GetModuleHandleW(nullptr), 0);
    log(hook ? "screenshot keys over administrator windows: hook set" : "screenshot keys: hook failed (%lu)", GetLastError());
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
    }
    if (hook) UnhookWindowsHookEx(hook);
    return 0;
}

// ─── Заряд трекпада Apple (HookProtocol.h → kBatteryMessage) ───
// Драйвер MagicTrackpad2ForWindows отдаёт заряд только администратору: по USB — канал (команда 0x01, ответ [статус][%]),
// по Bluetooth — его устройство (IOCTL 0x801, ответ — uint32 %). Как спрашивает его панель управления (AmtPtpControlPanel)

int usbBattery() {
    HANDLE pipe = CreateFileW(L"\\\\.\\pipe\\AmtPtpControlPanelUsbUmInterface", GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE && GetLastError() == ERROR_PIPE_BUSY &&
        WaitNamedPipeW(L"\\\\.\\pipe\\AmtPtpControlPanelUsbUmInterface", 250))
        pipe = CreateFileW(L"\\\\.\\pipe\\AmtPtpControlPanelUsbUmInterface", GENERIC_READ | GENERIC_WRITE, 0, nullptr, OPEN_EXISTING, 0, nullptr);
    if (pipe == INVALID_HANDLE_VALUE) return -1;
    const BYTE cmd = 0x01;
    BYTE reply[2]{};
    DWORD n = 0, got = 0;
    bool ok = WriteFile(pipe, &cmd, 1, &n, nullptr) && n == 1;
    while (ok && got < 2) {
        ok = ReadFile(pipe, reply + got, 2 - got, &n, nullptr) && n > 0;
        got += n;
    }
    CloseHandle(pipe);
    return ok && reply[0] == 0 && reply[1] <= 100 ? reply[1] : -1;
}

int bluetoothBattery() {
    HANDLE dev = CreateFileW(L"\\\\.\\AmtPtpControlDeviceUm", GENERIC_READ | GENERIC_WRITE, FILE_SHARE_READ | FILE_SHARE_WRITE, nullptr,
                             OPEN_EXISTING, 0, nullptr);
    if (dev == INVALID_HANDLE_VALUE) return -1;
    const DWORD ioctlGetBattery = CTL_CODE(FILE_DEVICE_UNKNOWN, 0x801, METHOD_BUFFERED, FILE_ANY_ACCESS);
    UINT32 level = 0;
    DWORD n = 0;
    const bool ok = DeviceIoControl(dev, ioctlGetBattery, nullptr, 0, &level, sizeof(level), &n, nullptr) && n == sizeof(level);
    CloseHandle(dev);
    return ok && level <= 100 ? (int)level : -1;
}

DWORD WINAPI batteryThread(void*) {
    // Событие создаёт оболочка вместе со шлюзом — он уже есть
    HANDLE request = OpenEventW(SYNCHRONIZE, FALSE, tahoehook::kBatteryRequestEvent);
    if (!request) {
        log("trackpad battery: no request event (%lu)", GetLastError());
        return 0;
    }
    const UINT msg = RegisterWindowMessageW(tahoehook::kBatteryMessage);
    while (WaitForSingleObject(request, INFINITE) == WAIT_OBJECT_0) {
        LPARAM source = tahoehook::kBatteryUsb;
        int level = usbBattery();
        if (level < 0) {
            level = bluetoothBattery();
            source = level < 0 ? tahoehook::kBatteryUnknown : tahoehook::kBatteryBluetooth;
        }
        PostMessageW(g_gate, msg, level < 0 ? tahoehook::kBatteryNone : (WPARAM)level, source);
    }
    CloseHandle(request);
    return 0;
}

} // namespace

int WINAPI wWinMain(HINSTANCE, HINSTANCE, LPWSTR cmd, int) {
    g_elevated = wcsstr(cmd, L"--role elevated") != nullptr;
    const wchar_t* role = g_elevated ? L"elevated" : L"normal";
    wchar_t mutexName[96];
    swprintf(mutexName, std::size(mutexName), L"Local\\TahoeShell.HookHost.%d.%ls", kBits, role);
    HANDLE single = CreateMutexW(nullptr, TRUE, mutexName);
    if (!single) return 0;
    if (GetLastError() == ERROR_ALREADY_EXISTS) {
        // Мьютекс занят. При перезапуске оболочки (Ctrl+Alt+Shift+R, падение → сторож) это старый помощник: он ещё
        // снимает крючки и вот-вот выйдет. Раньше выходили сразу — и оболочка оставалась без крючка сворачивания
        // на всю сессию. Ждём его выхода; не дождались — значит, помощник живой оболочки работает, выходим, как раньше
        constexpr DWORD kPrevHostWaitMs = 5000; // [≈] старый помощник выходит за доли секунды после оболочки
        const DWORD w = WaitForSingleObject(single, kPrevHostWaitMs);
        if (w != WAIT_OBJECT_0 && w != WAIT_ABANDONED) {
            CloseHandle(single);
            return 0;
        }
    }

    std::wstring dataDir;
    wchar_t* local = nullptr;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_LocalAppData, 0, nullptr, &local))) {
        dataDir = std::wstring(local) + L"\\TahoeShell";
        CreateDirectoryW(dataDir.c_str(), nullptr);
        wchar_t file[64];
        swprintf(file, std::size(file), L"\\hookhost-%d-%ls.txt", kBits, role);
        g_log = _wfsopen((dataDir + file).c_str(), L"w", _SH_DENYWR);
        CoTaskMemFree(local);
    }
    // Оболочка: по её окну шлюза — её процесс (живём, пока жив он). Задание планировщика может запустить нас раньше,
    // чем оболочка создала шлюз, — ждём
    HWND gate = nullptr;
    for (int i = 0; i < 600 && !gate; ++i) {
        gate = FindWindowExW(HWND_MESSAGE, nullptr, tahoehook::kGateClass, nullptr);
        if (!gate) Sleep(100);
    }
    if (!gate) {
        log("no TahoeShell gate - exit");
        return 0;
    }
    GetWindowThreadProcessId(gate, &g_shellPid);
    HANDLE shell = OpenProcess(SYNCHRONIZE, FALSE, g_shellPid);
    if (!shell) {
        log("cannot watch TahoeShell process %lu: %lu - exit", g_shellPid, GetLastError());
        return 0;
    }
    const std::wstring dll = hookCopy(exeDir() + kDll, dataDir);
    g_dll = LoadLibraryW(dll.c_str());
    g_proc = g_dll ? reinterpret_cast<HOOKPROC>(GetProcAddress(g_dll, tahoehook::kHookProc)) : nullptr;
    g_wndProc = g_dll ? reinterpret_cast<HOOKPROC>(GetProcAddress(g_dll, tahoehook::kWndHookProc)) : nullptr;
    if (!g_proc || !g_wndProc) {
        log("cannot load %ls: %lu - exit", dll.c_str(), GetLastError());
        return 0;
    }
    log("hook library %ls", dll.c_str());
    log("%d-bit host, role %ls, TahoeShell process %lu", kBits, role, g_shellPid);
    // Помощник администратора запускает и 32-битного — с теми же правами (32-битные программы администратора)
    if (g_elevated && kBits == 64) {
        std::wstring host32 = exeDir() + L"TahoeHookHost32.exe";
        std::wstring line = L"\"" + host32 + L"\" --role elevated";
        STARTUPINFOW si{sizeof(si)};
        PROCESS_INFORMATION pi{};
        if (CreateProcessW(host32.c_str(), line.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
            CloseHandle(pi.hThread);
            CloseHandle(pi.hProcess);
        } else {
            log("cannot start TahoeHookHost32.exe: %lu", GetLastError());
        }
    }
    // Снимок экрана над окнами администратора — один раз, у 64-битного помощника администратора
    if (g_elevated && kBits == 64) {
        g_gate = gate;
        g_captureMsg = RegisterWindowMessageW(tahoehook::kCaptureKeyMessage);
        if (HANDLE t = CreateThread(nullptr, 0, captureKeysThread, nullptr, 0, nullptr)) CloseHandle(t);
        // Заряд трекпада Apple — по просьбе оболочки (её Пункт управления)
        if (HANDLE t = CreateThread(nullptr, 0, batteryThread, nullptr, 0, nullptr)) CloseHandle(t);
    }
    EnumWindows(enumProc, 0);
    HWINEVENTHOOK show = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr, onShow, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    HWINEVENTHOOK create = SetWinEventHook(EVENT_OBJECT_CREATE, EVENT_OBJECT_CREATE, nullptr, onShow, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    // Раз в минуту — убрать из списка потоки, которых больше нет (по таймеру: события «поток завершился» у Windows нет)
    SetTimer(nullptr, 1, 60 * 1000, nullptr);
    for (;;) {
        const DWORD r = MsgWaitForMultipleObjects(1, &shell, FALSE, INFINITE, QS_ALLINPUT);
        if (r == WAIT_OBJECT_0) break; // оболочка закрылась — крючки уйдут вместе с нами
        MSG m;
        while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
            if (m.message == WM_QUIT) goto done;
            if (m.message == WM_TIMER && !m.hwnd) prune();
            DispatchMessageW(&m);
        }
    }
done:
    if (show) UnhookWinEvent(show);
    if (create) UnhookWinEvent(create);
    for (auto& [tid, h] : g_hooks) {
        UnhookWindowsHookEx(h.cbt);
        if (h.wnd) UnhookWindowsHookEx(h.wnd);
    }
    log("TahoeShell closed - %zu hooks removed, exit", g_hooks.size());
    return 0;
}
