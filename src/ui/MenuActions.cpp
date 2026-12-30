#include "ui/MenuActions.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "platform/Launcher.h"
#include "platform/WindowTracker.h"

#include <dwmapi.h>
#include <powrprof.h>
#include <winnetwk.h>

#include <map>
#include <mutex>
#include <thread>

namespace tahoe {

namespace {

struct NamedKey { const wchar_t* name; WORD vk; const wchar_t* mac; const wchar_t* win = nullptr; };
const NamedKey kNamedKeys[] = {
    {L"enter", VK_RETURN, L"↩", L"Enter"},   {L"return", VK_RETURN, L"↩", L"Enter"}, {L"esc", VK_ESCAPE, L"⎋", L"Esc"},
    {L"escape", VK_ESCAPE, L"⎋", L"Esc"},    {L"tab", VK_TAB, L"⇥", L"Tab"},         {L"space", VK_SPACE, L"Пробел"},
    {L"backspace", VK_BACK, L"⌫", L"Backspace"}, {L"delete", VK_DELETE, L"⌦", L"Del"}, {L"del", VK_DELETE, L"⌦", L"Del"},
    {L"left", VK_LEFT, L"←"},       {L"right", VK_RIGHT, L"→"},   {L"up", VK_UP, L"↑"},
    {L"down", VK_DOWN, L"↓"},       {L"home", VK_HOME, L"↖", L"Home"}, {L"end", VK_END, L"↘", L"End"},
    {L"pageup", VK_PRIOR, L"⇞", L"PgUp"}, {L"pgup", VK_PRIOR, L"⇞", L"PgUp"}, {L"pagedown", VK_NEXT, L"⇟", L"PgDn"},
    {L"pgdn", VK_NEXT, L"⇟", L"PgDn"}, {L"insert", VK_INSERT, L"Ins"}, {L"ins", VK_INSERT, L"Ins"},
    {L"plus", VK_OEM_PLUS, L"+"},   {L"=", VK_OEM_PLUS, L"="},    {L"+", VK_OEM_PLUS, L"+"},
    {L"minus", VK_OEM_MINUS, L"-"}, {L"-", VK_OEM_MINUS, L"-"},   {L",", VK_OEM_COMMA, L","},
    {L".", VK_OEM_PERIOD, L"."},    {L"/", VK_OEM_2, L"/"},       {L";", VK_OEM_1, L";"},
    {L"[", VK_OEM_4, L"["},         {L"]", VK_OEM_6, L"]"},       {L"\\", VK_OEM_5, L"\\"},
    {L"`", VK_OEM_3, L"`"},         {L"'", VK_OEM_7, L"'"},       {L"num+", VK_ADD, L"+"},
    {L"num-", VK_SUBTRACT, L"-"},   {L"printscreen", VK_SNAPSHOT, L"PrtSc"}, {L"prtsc", VK_SNAPSHOT, L"PrtSc"},
};

std::wstring trimW(std::wstring s) {
    while (!s.empty() && iswspace(s.back())) s.pop_back();
    size_t i = 0;
    while (i < s.size() && iswspace(s[i])) ++i;
    return s.substr(i);
}

std::vector<HWND> appWindows(HWND fg, WindowTracker* tracker) {
    std::vector<HWND> out;
    if (!tracker) return out;
    std::wstring key;
    for (auto& w : tracker->windows())
        if (w.hwnd == fg) key = w.app.key();
    if (key.empty()) {
        if (fg) out.push_back(fg);
        return out;
    }
    for (auto& w : tracker->windows())
        if (w.app.key() == key) out.push_back(w.hwnd);
    return out;
}


// Вопрос «Вы действительно…?» и действие по ответу — в своём потоке. Окно вопроса в потоке окон крутило свою очередь
// сообщений, а кадры рисует только главный цикл: меню-логотип застывало полупрозрачным посреди закрытия, Dock, остров и
// часы стояли, пока вопрос открыт. Действия (ExitWindowsEx) состояния оболочки не трогают — выполняются там же.
// Вопрос уже открыт (пункт выбрали снова) — второго не показываем. text — уже на языке интерфейса (lang::tr — здесь, в
// потоке окон)
std::atomic<bool> g_confirmOpen{false};

void confirmThen(std::wstring text, std::function<void()> action) {
    if (g_confirmOpen.exchange(true)) return;
    std::thread([text = std::move(text), action = std::move(action)] {
        if (MessageBoxW(nullptr, text.c_str(), L"TahoeShell", MB_YESNO | MB_ICONQUESTION | MB_TOPMOST | MB_SETFOREGROUND) == IDYES)
            action();
        g_confirmOpen = false;
    }).detach();
}

std::wstring userName() {
    wchar_t buf[256];
    ULONG size = (ULONG)std::size(buf);
    if (GetUserNameW(buf, (DWORD*)&size)) return buf;
    return L"";
}

// «Вернуть прежний размер» [M] (Window → Move & Resize → Return to Previous Size): где было окно до того, как его
// поставили пунктами меню «Окно» («Заполнить», «По центру», половины, четверти)
std::map<HWND, RECT>& previousRects() {
    static std::map<HWND, RECT> rects;
    return rects;
}

// Окно можно двигать и менять ему размер: обычное окно с рамкой, права не выше наших (окну администратора SetWindowPos
// из оболочки не доходит — UIPI)
bool movable(HWND w) {
    if (!w || !IsWindow(w) || isElevatedWindow(w)) return false;
    const LONG style = GetWindowLongW(w, GWL_STYLE);
    return (style & WS_THICKFRAME) != 0;
}

// Поставить окно на прямоугольник рабочей области (видимой рамкой — невидимые поля Windows 10/11 вокруг окна остаются
// за краем), запомнив прежнее место. target — экранные координаты видимой рамки
void placeWindow(HWND w, RECT target) {
    if (!movable(w)) return;
    WINDOWPLACEMENT wp{sizeof(wp)};
    GetWindowPlacement(w, &wp);
    RECT before{};
    GetWindowRect(w, &before);
    if (IsZoomed(w) || IsIconic(w)) {
        // Развёрнутое — сперва обычное, иначе Windows вернёт его в развёрнутое при следующем «Развернуть»
        before = wp.rcNormalPosition;
        ShowWindow(w, SW_RESTORE);
    }
    previousRects()[w] = before;
    RECT win{}, frame{};
    GetWindowRect(w, &win);
    if (FAILED(DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame)))) frame = win;
    const RECT r{target.left - (frame.left - win.left), target.top - (frame.top - win.top), target.right + (win.right - frame.right),
                 target.bottom + (win.bottom - frame.bottom)};
    SetWindowPos(w, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
}

RECT workAreaOf(HWND w) {
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi);
    return mi.rcWork;
}

// Доля рабочей области: x, y, ширина, высота — в долях (0.5 — половина)
void placeFraction(HWND w, float fx, float fy, float fw, float fh) {
    const RECT a = workAreaOf(w);
    const float W = (float)(a.right - a.left), H = (float)(a.bottom - a.top);
    placeWindow(w, RECT{a.left + (LONG)std::lround(W * fx), a.top + (LONG)std::lround(H * fy), a.left + (LONG)std::lround(W * (fx + fw)),
                        a.top + (LONG)std::lround(H * (fy + fh))});
}

struct Tile { const char* name; float x, y, w, h; };
const Tile kTiles[] = {
    {"fill", 0, 0, 1, 1},
    {"tile-left", 0, 0, 0.5f, 1},      {"tile-right", 0.5f, 0, 0.5f, 1},
    {"tile-top", 0, 0, 1, 0.5f},       {"tile-bottom", 0, 0.5f, 1, 0.5f},
    {"tile-top-left", 0, 0, 0.5f, 0.5f},   {"tile-top-right", 0.5f, 0, 0.5f, 0.5f},
    {"tile-bottom-left", 0, 0.5f, 0.5f, 0.5f}, {"tile-bottom-right", 0.5f, 0.5f, 0.5f, 0.5f},
};

} // namespace

KeyCombo parseKeys(const std::wstring& text) {
    KeyCombo k;
    std::wstring s = text;
    // Разбиваем по '+', но «Ctrl++» означает клавишу '+'
    std::vector<std::wstring> parts;
    size_t start = 0;
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == L'+' && i > start) {
            parts.push_back(s.substr(start, i - start));
            start = i + 1;
        }
    }
    if (start < s.size()) parts.push_back(s.substr(start));
    for (auto& raw : parts) {
        std::wstring p = toLower(trimW(raw));
        if (p == L"ctrl" || p == L"control" || p == L"cmd") k.ctrl = true;
        else if (p == L"shift") k.shift = true;
        else if (p == L"alt" || p == L"option") k.alt = true;
        else if (p == L"win" || p == L"meta") k.win = true;
        else if (p.size() >= 2 && p[0] == L'f' && iswdigit(p[1])) {
            int n = _wtoi(p.c_str() + 1);
            if (n >= 1 && n <= 24) { k.vk = (WORD)(VK_F1 + n - 1); k.keyName = L"F" + std::to_wstring(n); }
        } else if (p.size() == 1 && ((p[0] >= L'a' && p[0] <= L'z') || (p[0] >= L'0' && p[0] <= L'9'))) {
            k.vk = (WORD)towupper(p[0]);
            k.keyName = std::wstring(1, (wchar_t)towupper(p[0]));
        } else {
            for (auto& nk : kNamedKeys)
                if (p == nk.name) {
                    k.vk = nk.vk;
                    k.keyName = nk.mac;
                    k.keyNameWin = nk.win ? nk.win : L"";
                    break;
                }
        }
    }
    return k;
}

std::wstring formatShortcut(const KeyCombo& k, bool macStyle) {
    if (!k.valid()) return {};
    if (macStyle) {
        // Порядок как в macOS: ⌃ ⌥ ⇧ ⌘
        std::wstring s;
        const wchar_t* gap = L"\u2009";
        if (k.win) s += std::wstring(L"⌃") + gap;
        if (k.alt) s += std::wstring(L"⌥") + gap;
        if (k.shift) s += std::wstring(L"⇧") + gap;
        if (k.ctrl) s += std::wstring(L"⌘") + gap;
        return s + k.keyName;
    }
    std::wstring s;
    if (k.win) s += L"Win+";
    if (k.ctrl) s += L"Ctrl+";
    if (k.alt) s += L"Alt+";
    if (k.shift) s += L"Shift+";
    return s + (k.keyNameWin.empty() ? k.keyName : k.keyNameWin);
}

void sendKeys(const KeyCombo& k) {
    if (!k.valid()) return;
    std::vector<INPUT> in;
    auto key = [&](WORD vk, bool up) {
        INPUT i{};
        i.type = INPUT_KEYBOARD;
        i.ki.wVk = vk;
        i.ki.dwFlags = up ? KEYEVENTF_KEYUP : 0;
        if (vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN || vk == VK_DELETE || vk == VK_INSERT ||
            vk == VK_HOME || vk == VK_END || vk == VK_PRIOR || vk == VK_NEXT)
            i.ki.dwFlags |= KEYEVENTF_EXTENDEDKEY;
        in.push_back(i);
    };
    // Отпускаем модификаторы, которые пользователь мог держать — иначе получится другое сочетание
    for (int m : {VK_LCONTROL, VK_RCONTROL, VK_LSHIFT, VK_RSHIFT, VK_LMENU, VK_RMENU, VK_LWIN, VK_RWIN})
        if (GetAsyncKeyState(m) & 0x8000) key((WORD)m, true);
    if (k.ctrl) key(VK_CONTROL, false);
    if (k.shift) key(VK_SHIFT, false);
    if (k.alt) key(VK_MENU, false);
    if (k.win) key(VK_LWIN, false);
    key(k.vk, false);
    key(k.vk, true);
    if (k.win) key(VK_LWIN, true);
    if (k.alt) key(VK_MENU, true);
    if (k.shift) key(VK_SHIFT, true);
    if (k.ctrl) key(VK_CONTROL, true);
    SendInput((UINT)in.size(), in.data(), sizeof(INPUT));
}

void sendText(const std::wstring& text) {
    std::vector<INPUT> in;
    for (int m : {VK_LCONTROL, VK_RCONTROL, VK_LSHIFT, VK_RSHIFT, VK_LMENU, VK_RMENU, VK_LWIN, VK_RWIN})
        if (GetAsyncKeyState(m) & 0x8000) {
            INPUT i{};
            i.type = INPUT_KEYBOARD;
            i.ki.wVk = (WORD)m;
            i.ki.dwFlags = KEYEVENTF_KEYUP;
            in.push_back(i);
        }
    for (wchar_t c : text) {
        for (bool up : {false, true}) {
            INPUT i{};
            i.type = INPUT_KEYBOARD;
            if (c == L'\n') {
                i.ki.wVk = VK_RETURN;
            } else {
                i.ki.wScan = c;
                i.ki.dwFlags = KEYEVENTF_UNICODE;
            }
            if (up) i.ki.dwFlags |= KEYEVENTF_KEYUP;
            in.push_back(i);
        }
    }
    if (!in.empty()) SendInput((UINT)in.size(), in.data(), sizeof(INPUT));
}

bool builtinActionAvailable(const std::string& name, HWND fg, WindowTracker* tracker) {
    const bool window = fg && IsWindow(fg);
    if (name == "minimize") return window && (GetWindowLongW(fg, GWL_STYLE) & WS_MINIMIZEBOX);
    if (name == "zoom") return window && (GetWindowLongW(fg, GWL_STYLE) & WS_MAXIMIZEBOX);
    if (name == "close-window" || name == "about-app") return window;
    if (name == "center") return movable(fg);
    for (const Tile& t : kTiles)
        if (name == t.name) return movable(fg);
    if (name == "restore-size") return movable(fg) && previousRects().count(fg) > 0;
    if (name == "cycle-windows") return appWindows(fg, tracker).size() > 1;
    if (name == "bring-all-front" || name == "hide-app" || name == "quit-app") return window;
    return true;
}

namespace {
std::function<void()> g_aboutComputer;
} // namespace

void setAboutComputerHook(std::function<void()> hook) { g_aboutComputer = std::move(hook); }

bool requestPowerOff(bool reboot) {
    static std::mutex serial;
    const std::lock_guard lock(serial);
    HANDLE token=nullptr;
    if(!OpenProcessToken(GetCurrentProcess(),TOKEN_ADJUST_PRIVILEGES|TOKEN_QUERY,&token)) return false;
    TOKEN_PRIVILEGES tp{},old{};
    DWORD size=0;
    tp.PrivilegeCount=1;
    tp.Privileges[0].Attributes=SE_PRIVILEGE_ENABLED;
    bool requested=false;
    if(LookupPrivilegeValueW(nullptr,SE_SHUTDOWN_NAME,&tp.Privileges[0].Luid) &&
       AdjustTokenPrivileges(token,FALSE,&tp,sizeof(old),&old,&size) && GetLastError()==ERROR_SUCCESS) {
        requested=ExitWindowsEx(reboot?EWX_REBOOT:EWX_POWEROFF,SHTDN_REASON_MAJOR_OTHER|SHTDN_REASON_FLAG_PLANNED)!=FALSE;
        if(old.PrivilegeCount) AdjustTokenPrivileges(token,FALSE,&old,0,nullptr,nullptr);
    }
    CloseHandle(token);
    return requested;
}

bool runBuiltinAction(const std::string& name, HWND fg, WindowTracker* tracker) {
    if (name == "about-computer") {
        if (g_aboutComputer) g_aboutComputer();
        else openShellPath(L"ms-settings:about");
        return true;
    }
    for (const Tile& t : kTiles)
        if (name == t.name) {
            placeFraction(fg, t.x, t.y, t.w, t.h);
            return true;
        }
    if (name == "center") {
        // [M] «По центру»: тот же размер, середина рабочей области
        RECT win{}, frame{};
        GetWindowRect(fg, &win);
        if (FAILED(DwmGetWindowAttribute(fg, DWMWA_EXTENDED_FRAME_BOUNDS, &frame, sizeof(frame)))) frame = win;
        const RECT a = workAreaOf(fg);
        const LONG w = std::min(frame.right - frame.left, a.right - a.left), h = std::min(frame.bottom - frame.top, a.bottom - a.top);
        const LONG x = a.left + (a.right - a.left - w) / 2, y = a.top + (a.bottom - a.top - h) / 2;
        placeWindow(fg, RECT{x, y, x + w, y + h});
        return true;
    }
    if (name == "restore-size") {
        auto it = previousRects().find(fg);
        if (it == previousRects().end() || !movable(fg)) return false;
        const RECT r = it->second;
        previousRects().erase(it);
        SetWindowPos(fg, nullptr, r.left, r.top, r.right - r.left, r.bottom - r.top, SWP_NOZORDER | SWP_NOACTIVATE);
        return true;
    }
    if (name == "cycle-windows") {
        // [M] ⌘` у Mac: следующее окно этой программы (в порядке списка окон), последнее — снова первое
        auto wins = appWindows(fg, tracker);
        if (wins.size() < 2) return false;
        auto it = std::find(wins.begin(), wins.end(), fg);
        HWND next = it == wins.end() || it + 1 == wins.end() ? wins.front() : *(it + 1);
        activateWindow(next);
        return true;
    }
    if (name == "connect-server") {
        // «Подключение к серверу…» Finder — окно Windows «Подключить сетевой диск» (адрес сервера, папка)
        std::thread([] { WNetConnectionDialog(nullptr, RESOURCETYPE_DISK); }).detach();
        return true;
    }
    if (name == "hide-app") {
        hideWindows(appWindows(fg, tracker));
    } else if (name == "hide-others") {
        auto mine = appWindows(fg, tracker);
        std::vector<HWND> others;
        if (tracker)
            for (auto& w : tracker->windows())
                if (std::find(mine.begin(), mine.end(), w.hwnd) == mine.end()) others.push_back(w.hwnd);
        hideWindows(others);
    } else if (name == "show-all") {
        // [M] «Показать все» у Mac возвращает скрытые программы (свёрнутые окна остаются в Dock)
        showHiddenWindows();
    } else if (name == "quit-app") {
        for (HWND w : appWindows(fg, tracker)) closeWindow(w);
    } else if (name == "about-app") {
        DWORD pid = 0;
        GetWindowThreadProcessId(fg, &pid);
        std::wstring exe = exePathForPid(pid);
        if (!exe.empty()) SHObjectProperties(nullptr, SHOP_FILEPATH, exe.c_str(), nullptr);
    } else if (name == "close-window") {
        if (fg) PostMessageW(fg, WM_SYSCOMMAND, SC_CLOSE, 0);
    } else if (name == "minimize") {
        if (fg) minimizeWindow(fg);
    } else if (name == "zoom") {
        if (fg) {
            if (IsZoomed(fg)) PostMessageW(fg, WM_SYSCOMMAND, SC_RESTORE, 0); // развёрнутое — обычный размер (и у окна администратора)
            else showWindowCommand(fg, SW_MAXIMIZE);
        }
    } else if (name == "bring-all-front") {
        auto wins = appWindows(fg, tracker);
        for (auto it = wins.rbegin(); it != wins.rend(); ++it) activateWindow(*it);
    } else if (name == "force-quit") {
        launchApp(L"taskmgr.exe");
    } else if (name == "empty-trash") {
        SHEmptyRecycleBinW(nullptr, nullptr, 0); // Windows сама спросит подтверждение
    } else if (name == "lock") {
        LockWorkStation();
    } else if (name == "sleep") {
        SetSuspendState(FALSE, FALSE, FALSE);
    } else if (name == "restart") {
        confirmThen(lang::tr(L"Вы действительно хотите перезагрузить компьютер?"), [] {
            requestPowerOff(true);
        });
    } else if (name == "shutdown") {
        confirmThen(lang::tr(L"Вы действительно хотите выключить компьютер?"), [] {
            requestPowerOff();
        });
    } else if (name == "logout") {
        confirmThen(lang::trf(L"Вы действительно хотите завершить сеанс {0}?", {lang::quoted(userName())}),
                    [] { ExitWindowsEx(EWX_LOGOFF, 0); });
    } else {
        TLOG("menu: unknown action %s", name.c_str());
        return false;
    }
    return true;
}

} // namespace tahoe
