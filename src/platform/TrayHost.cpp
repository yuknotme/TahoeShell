#include "platform/TrayHost.h"
#include "core/Log.h"

namespace tahoe {

namespace {

constexpr wchar_t kTrayClass[] = L"Shell_TrayWnd";
constexpr DWORD kTraySignature = 0x34753423;
constexpr ULONG_PTR kCopyDataTray = 1; // Shell_NotifyIcon; 0 — SHAppBarMessage, 3 — Shell_NotifyIconGetRect

// Формат, в котором shell32 пересылает NOTIFYICONDATA в Shell_TrayWnd (дескрипторы — 32 бита и на x64)
struct NotifyIconData32 {
    DWORD cbSize;
    DWORD hWnd;
    UINT uID;
    UINT uFlags;
    UINT uCallbackMessage;
    DWORD hIcon;
    WCHAR szTip[128];
    DWORD dwState;
    DWORD dwStateMask;
    WCHAR szInfo[256];
    UINT uVersion; // объединение с uTimeout
    WCHAR szInfoTitle[64];
    DWORD dwInfoFlags;
    GUID guidItem;
    DWORD hBalloonIcon;
};

struct ShellTrayData {
    DWORD dwSignature;
    DWORD dwMessage;
    NotifyIconData32 nid;
};

TrayHost* g_host = nullptr;

bool isNullGuid(const GUID& g) {
    static const GUID zero{};
    return memcmp(&g, &zero, sizeof(GUID)) == 0;
}

} // namespace

HWND TrayHost::explorerTray() {
    DWORD self = GetCurrentProcessId();
    HWND h = nullptr;
    while ((h = FindWindowExW(nullptr, h, kTrayClass, nullptr)) != nullptr) {
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        if (pid != self) return h;
    }
    return nullptr;
}

bool TrayHost::start(const RECT& fakeTaskbarRect) {
    g_host = this;
    taskbarCreated_ = RegisterWindowMessageW(L"TaskbarCreated");
    HINSTANCE inst = GetModuleHandleW(nullptr);
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = wndProc;
    wc.hInstance = inst;
    wc.lpszClassName = kTrayClass;
    if (!RegisterClassExW(&wc) && GetLastError() != ERROR_CLASS_ALREADY_EXISTS) return false;
    // Невидимо. Прямоугольник — как у строки меню: приложения, которые ищут «где панель задач»,
    // откроют свои всплывающие окна у верхнего края, рядом со значками.
    hwnd_ = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kTrayClass, L"", WS_POPUP,
                            fakeTaskbarRect.left, fakeTaskbarRect.top, fakeTaskbarRect.right - fakeTaskbarRect.left,
                            fakeTaskbarRect.bottom - fakeTaskbarRect.top, nullptr, nullptr, inst, nullptr);
    if (!hwnd_) return false;
    ensureTopmost();
    // Просим все приложения заново зарегистрировать свои значки — теперь они придут к нам
    SendNotifyMessageW(HWND_BROADCAST, taskbarCreated_, 0, 0);
    TLOG("tray: host started, found first: %s", FindWindowW(kTrayClass, nullptr) == hwnd_ ? "ours" : "explorer");
    return true;
}

void TrayHost::stop() {
    if (!hwnd_) return;
    DestroyWindow(hwnd_);
    hwnd_ = nullptr;
    for (auto& i : icons_)
        if (i.icon) DestroyIcon(i.icon);
    icons_.clear();
    // Значки всё это время пересылались и Explorer'у, но на всякий случай просим приложения обновиться
    SendNotifyMessageW(HWND_BROADCAST, taskbarCreated_, 0, 0);
    g_host = nullptr;
}

void TrayHost::setTaskbarRect(const RECT& rc) {
    if (hwnd_)
        SetWindowPos(hwnd_, HWND_TOPMOST, rc.left, rc.top, rc.right - rc.left, rc.bottom - rc.top, SWP_NOACTIVATE);
}

void TrayHost::ensureTopmost() {
    SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

LRESULT CALLBACK TrayHost::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_COPYDATA && g_host && g_host->hwnd_ == hwnd)
        return g_host->onCopyData(reinterpret_cast<HWND>(wp), reinterpret_cast<COPYDATASTRUCT*>(lp));
    if (g_host && g_host->hwnd_ == hwnd && msg >= WM_USER) {
        // Прочие сообщения панели задач (редкие) — Explorer'у
        HWND ex = explorerTray();
        DWORD_PTR res = 0;
        if (ex) SendMessageTimeoutW(ex, msg, wp, lp, SMTO_ABORTIFHUNG, 500, &res);
        return (LRESULT)res;
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT TrayHost::onCopyData(HWND from, COPYDATASTRUCT* cds) {
    if (cds && cds->dwData == kCopyDataTray && cds->cbData >= offsetof(ShellTrayData, nid) + offsetof(NotifyIconData32, szTip)) {
        auto* d = static_cast<const ShellTrayData*>(cds->lpData);
        if (d->dwSignature == kTraySignature) handleNotify(d->dwMessage, &d->nid, cds->cbData - offsetof(ShellTrayData, nid));
    }
    // Всё пересылаем Explorer'у и возвращаем его ответ: он остаётся «главным» треем
    HWND ex = explorerTray();
    DWORD_PTR res = TRUE;
    if (ex) SendMessageTimeoutW(ex, WM_COPYDATA, reinterpret_cast<WPARAM>(from), reinterpret_cast<LPARAM>(cds), SMTO_ABORTIFHUNG, 1500, &res);
    return (LRESULT)res;
}

bool TrayHost::handleNotify(DWORD message, const void* data, size_t size) {
    NotifyIconData32 nid{};
    memcpy(&nid, data, std::min(size, sizeof(nid)));
    const bool full = size >= sizeof(nid);
    HWND owner = reinterpret_cast<HWND>((UINT_PTR)nid.hWnd);
    const bool byGuid = (nid.uFlags & NIF_GUID) && full && !isNullGuid(nid.guidItem);

    auto find = [&]() -> TrayIcon* {
        for (auto& i : icons_) {
            if (byGuid ? (i.hasGuid && memcmp(&i.guid, &nid.guidItem, sizeof(GUID)) == 0) : (i.hwnd == owner && i.id == nid.uID))
                return &i;
        }
        return nullptr;
    };
    auto apply = [&](TrayIcon& i) {
        if (nid.uFlags & NIF_MESSAGE) i.callback = nid.uCallbackMessage;
        if (nid.uFlags & NIF_ICON) {
            if (i.icon) DestroyIcon(i.icon);
            HICON src = reinterpret_cast<HICON>((UINT_PTR)nid.hIcon);
            i.icon = src ? CopyIcon(src) : nullptr;
        }
        if (nid.uFlags & NIF_TIP) i.tip.assign(nid.szTip, wcsnlen(nid.szTip, std::size(nid.szTip)));
        if ((nid.uFlags & NIF_STATE) && (nid.dwStateMask & NIS_HIDDEN)) i.hidden = (nid.dwState & NIS_HIDDEN) != 0;
        i.serial = serial_++;
    };

    TrayIcon* existing = find();
    switch (message) {
    case NIM_ADD: {
        if (existing) {
            apply(*existing);
            break;
        }
        TrayIcon i;
        i.hwnd = owner;
        i.id = nid.uID;
        i.hasGuid = byGuid;
        if (byGuid) i.guid = nid.guidItem;
        GetWindowThreadProcessId(owner, &i.pid);
        identify(i);
        apply(i);
        icons_.push_back(std::move(i));
        break;
    }
    case NIM_MODIFY:
        if (!existing) return false;
        apply(*existing);
        break;
    case NIM_DELETE:
        if (!existing) return false;
        if (existing->icon) DestroyIcon(existing->icon);
        icons_.erase(icons_.begin() + (existing - icons_.data()));
        break;
    case NIM_SETVERSION:
        if (existing) existing->version = nid.uVersion;
        return true;
    default:
        return true;
    }
    // Значки умерших процессов (окно-владелец уничтожено) убираем заодно
    icons_.erase(std::remove_if(icons_.begin(), icons_.end(),
                                [](TrayIcon& i) {
                                    if (IsWindow(i.hwnd)) return false;
                                    if (i.icon) DestroyIcon(i.icon);
                                    return true;
                                }),
                 icons_.end());
    if (onChanged) onChanged();
    return true;
}

void TrayHost::identify(TrayIcon& i) {
    // Путь к программе-владельцу: hwnd и pid меняются, путь — нет
    if (HANDLE p = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, i.pid)) {
        wchar_t path[MAX_PATH * 2];
        DWORD n = (DWORD)std::size(path);
        if (QueryFullProcessImageNameW(p, 0, path, &n)) i.exePath.assign(path, n);
        CloseHandle(p);
    }
    std::wstring lowerPath = i.exePath;
    CharLowerBuffW(lowerPath.data(), (DWORD)lowerPath.size());
    i.exePath = lowerPath;
    wchar_t tail[64];
    if (i.hasGuid) {
        StringFromGUID2(i.guid, tail, (int)std::size(tail));
    } else {
        swprintf_s(tail, L"#%u", i.id);
    }
    i.key = (i.exePath.empty() ? std::wstring(L"?") : i.exePath) + L"|" + tail;
    // Подпись: описание файла из ресурсов версии («Telegram Desktop»), иначе имя exe
    std::wstring name;
    if (!i.exePath.empty()) {
        DWORD h = 0, sz = GetFileVersionInfoSizeW(i.exePath.c_str(), &h);
        std::vector<uint8_t> buf(sz);
        struct Lang { WORD lang, cp; }* langs = nullptr;
        UINT len = 0;
        if (sz && GetFileVersionInfoW(i.exePath.c_str(), 0, sz, buf.data()) &&
            VerQueryValueW(buf.data(), L"\\VarFileInfo\\Translation", (void**)&langs, &len) && len >= sizeof(Lang)) {
            wchar_t q[80];
            swprintf_s(q, L"\\StringFileInfo\\%04x%04x\\FileDescription", langs[0].lang, langs[0].cp);
            wchar_t* v = nullptr;
            UINT vl = 0;
            if (VerQueryValueW(buf.data(), q, (void**)&v, &vl) && v && vl > 1) name.assign(v, wcsnlen(v, vl));
        }
        if (name.empty()) {
            size_t s = i.exePath.find_last_of(L'\\'), d = i.exePath.find_last_of(L'.');
            name = i.exePath.substr(s == std::wstring::npos ? 0 : s + 1, d == std::wstring::npos || d < s ? std::wstring::npos : d - s - 1);
            if (!name.empty()) name[0] = towupper(name[0]);
        }
    }
    i.appName = name;
}

void TrayHost::click(const TrayIcon& icon, bool right, POINT anchor) {
    if (!IsWindow(icon.hwnd) || !icon.callback) return;
    AllowSetForegroundWindow(icon.pid); // приложение откроет своё меню поверх всех
    if (icon.version >= NOTIFYICON_VERSION_4) {
        WPARAM wp = MAKEWPARAM(anchor.x, anchor.y);
        auto send = [&](UINT m) { PostMessageW(icon.hwnd, icon.callback, wp, MAKELPARAM(m, icon.id)); };
        if (right) {
            send(WM_RBUTTONDOWN);
            send(WM_RBUTTONUP);
            send(WM_CONTEXTMENU);
        } else {
            send(WM_LBUTTONDOWN);
            send(WM_LBUTTONUP);
            send(NIN_SELECT);
        }
    } else {
        auto send = [&](UINT m) { PostMessageW(icon.hwnd, icon.callback, icon.id, m); };
        if (right) {
            send(WM_RBUTTONDOWN);
            send(WM_RBUTTONUP);
        } else {
            send(WM_LBUTTONDOWN);
            send(WM_LBUTTONUP);
        }
    }
}

} // namespace tahoe
