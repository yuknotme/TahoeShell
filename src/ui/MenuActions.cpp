#include "ui/MenuActions.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "platform/Launcher.h"
#include "platform/WindowTracker.h"

#include <powrprof.h>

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

bool enableShutdownPrivilege() {
    HANDLE token;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &token)) return false;
    TOKEN_PRIVILEGES tp{};
    LookupPrivilegeValueW(nullptr, SE_SHUTDOWN_NAME, &tp.Privileges[0].Luid);
    tp.PrivilegeCount = 1;
    tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
    AdjustTokenPrivileges(token, FALSE, &tp, 0, nullptr, nullptr);
    bool ok = GetLastError() == ERROR_SUCCESS;
    CloseHandle(token);
    return ok;
}

bool confirm(const wchar_t* text) {
    return MessageBoxW(nullptr, lang::tr(text).c_str(), L"TahoeShell", MB_YESNO | MB_ICONQUESTION | MB_TOPMOST | MB_SETFOREGROUND) == IDYES;
}

std::wstring userName() {
    wchar_t buf[256];
    ULONG size = (ULONG)std::size(buf);
    if (GetUserNameW(buf, (DWORD*)&size)) return buf;
    return L"";
}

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

bool runBuiltinAction(const std::string& name, HWND fg, WindowTracker* tracker) {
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
        if (confirm(L"Вы действительно хотите перезагрузить компьютер?") && enableShutdownPrivilege())
            ExitWindowsEx(EWX_REBOOT, SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_FLAG_PLANNED);
    } else if (name == "shutdown") {
        if (confirm(L"Вы действительно хотите выключить компьютер?") && enableShutdownPrivilege())
            ExitWindowsEx(EWX_POWEROFF, SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_FLAG_PLANNED);
    } else if (name == "logout") {
        std::wstring q = lang::trf(L"Вы действительно хотите завершить сеанс {0}?", {lang::quoted(userName())});
        if (confirm(q.c_str())) ExitWindowsEx(EWX_LOGOFF, 0);
    } else {
        TLOG("menu: unknown action %s", name.c_str());
        return false;
    }
    return true;
}

} // namespace tahoe
