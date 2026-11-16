#include "platform/TrayHost.h"
#include "core/Log.h"
#include "platform/AppIdentity.h"
#include "platform/Launcher.h"
#include "platform/NotifyIconSettings.h"

#include <UIAutomation.h>
#include <thread>

namespace tahoe {

namespace {

constexpr wchar_t kTrayClass[] = L"Shell_TrayWnd";
constexpr DWORD kTraySignature = 0x34753423;
constexpr ULONG_PTR kCopyDataTray = 1; // Shell_NotifyIcon; 0 — SHAppBarMessage, 3 — Shell_NotifyIconGetRect
constexpr ULONG_PTR kCopyDataAppBar = 0;
// Фоновый поток сообщает окну трея, удалось ли нажать значок руками Explorer (wParam — 1/0, lParam — pid программы)
constexpr UINT kMsgExplorerClicked = WM_APP + 77;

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

// Значок для журнала: имя exe, номер или GUID, подпись
std::string describe(const TrayIcon& i) {
    size_t s = i.exePath.find_last_of(L'\\');
    std::wstring tip = i.tip;
    if (size_t nl = tip.find_first_of(L"\r\n"); nl != std::wstring::npos) tip.resize(nl);
    return narrow((s == std::wstring::npos ? i.exePath : i.exePath.substr(s + 1)) + L" " + i.key.substr(i.key.rfind(L'|') + 1) +
                  L" '" + tip + L"'");
}

} // namespace

bool TrayIcon::shown() const {
    return !hidden && icon && (callback || !TrayHost::shellHost(exePath));
}

bool TrayHost::shellHost(const std::wstring& exePath) {
    size_t s = exePath.find_last_of(L'\\');
    const std::wstring name = s == std::wstring::npos ? exePath : exePath.substr(s + 1);
    return name == L"explorer.exe" || name == L"rundll32.exe" || name == L"svchost.exe" || name == L"dllhost.exe";
}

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
    ensureFirst();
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

TrayHost::ExplorerFirst::ExplorerFirst() {
    if (!g_host || !g_host->hwnd_ || FindWindowW(kTrayClass, nullptr) != g_host->hwnd_) return;
    HWND ex = explorerTray();
    if (!ex) return;
    SetWindowPos(g_host->hwnd_, ex, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    moved_ = true;
    if (FindWindowW(kTrayClass, nullptr) != ex) TLOG("tray: could not let explorer's tray window go first for an appbar call");
}

TrayHost::ExplorerFirst::~ExplorerFirst() {
    if (!moved_ || !g_host || !g_host->hwnd_) return;
    g_host->ensureTopmost();
    if (g_host->onYielded) g_host->onYielded();
}

bool TrayHost::ensureFirst() {
    if (!hwnd_ || FindWindowW(kTrayClass, nullptr) == hwnd_) return false;
    // Окна Explorer — вниз и без «поверх всех» (пока работает TahoeShell, они спрятаны; при выходе
    // Taskbar::restore возвращает им «поверх всех»), наше — наверх. Сначала собираем: порядок меняется на ходу
    std::vector<HWND> others;
    for (HWND h = nullptr; (h = FindWindowExW(nullptr, h, kTrayClass, nullptr)) != nullptr;)
        if (h != hwnd_) others.push_back(h);
    // Наше — наверх сразу; окна Проводника — вниз без ожидания его ответа (SWP_ASYNCWINDOWPOS). [M] Проводник поднимает
    // своё окно почти при каждом сворачивании окна — и как раз тогда занят: синхронный вызов ждал его, а поток интерфейса
    // в это время не рисовал кадры «Джинна» (подлагивание сворачивания, пользователь)
    ensureTopmost();
    for (HWND h : others) SetWindowPos(h, HWND_BOTTOM, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
    TLOG("tray: explorer's tray window was first — took the place back (%s)", FindWindowW(kTrayClass, nullptr) == hwnd_ ? "ok" : "failed");
    return true;
}

void TrayHost::resync() {
    if (!hwnd_) return;
    TLOG("tray: asking apps to re-register their icons");
    SendNotifyMessageW(HWND_BROADCAST, taskbarCreated_, 0, 0);
}

const TrayIcon* TrayHost::find(uint64_t uid) const {
    for (const TrayIcon& i : icons_)
        if (i.uid == uid) return &i;
    return nullptr;
}

LRESULT CALLBACK TrayHost::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_COPYDATA && g_host && g_host->hwnd_ == hwnd)
        return g_host->onCopyData(reinterpret_cast<HWND>(wp), reinterpret_cast<COPYDATASTRUCT*>(lp));
    if (msg == kMsgExplorerClicked && g_host && g_host->hwnd_ == hwnd) {
        if (wp == 1) {
            TLOG("tray: clicked by explorer (pid %u)", (unsigned)lp);
        } else if (wp == 2) {
            // Правый щелчок: меню не открылось — окно не открываем, на правый щелчок без меню наше меню (App, Silent)
            TLOG("tray: explorer could not open its menu (pid %u)", (unsigned)lp);
        } else {
            const bool ok = activateApp((DWORD)lp);
            TLOG("tray: explorer has no button for it (pid %u) — %s", (unsigned)lp, ok ? "opened its window" : "no window to open");
        }
        return 0;
    }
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
    Reply reply = Reply::Explorer;
    if (cds && cds->dwData == kCopyDataTray && cds->cbData >= offsetof(ShellTrayData, nid) + offsetof(NotifyIconData32, szTip)) {
        auto* d = static_cast<const ShellTrayData*>(cds->lpData);
        if (d->dwSignature == kTraySignature) reply = handleNotify(d->dwMessage, &d->nid, cds->cbData - offsetof(ShellTrayData, nid));
    }
    // Всё пересылаем Explorer'у: он остаётся «главным» треем, и после выхода TahoeShell у него всё на месте
    HWND ex = explorerTray();
    DWORD_PTR res = TRUE;
    const bool sent = ex && SendMessageTimeoutW(ex, WM_COPYDATA, reinterpret_cast<WPARAM>(from), reinterpret_cast<LPARAM>(cds),
                                                SMTO_ABORTIFHUNG, 1500, &res);
    // Резерв места (SHAppBarMessage — строка меню, Dock, чужие панели): Проводник не ответил — так и говорим «не вышло».
    // Раньше ответ оставался TRUE: панель считала, что место занято, а рабочая область была во весь экран
    if (cds && cds->dwData == kCopyDataAppBar && !sent) {
        TLOG("tray: explorer did not answer an appbar message — reported as failed");
        return FALSE;
    }
    // Повторная регистрация после нашего TaskbarCreated: у Explorer значок уже есть, и он ответил бы «ошибка» —
    // некоторые программы на это пробуют снова и снова. А значку без регистрации отвечаем «такого нет», как только что
    // перезапущенный трей: программа, которая проверяет ответ, тут же зарегистрирует значок заново — уже у нас
    if (reply == Reply::Yes) res = TRUE;
    if (reply == Reply::No) res = FALSE;
    return (LRESULT)res;
}

TrayHost::Reply TrayHost::handleNotify(DWORD message, const void* data, size_t size) {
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
    // Новый значок. Для NIM_MODIFY / NIM_SETVERSION — значок, который приложение зарегистрировало, пока первым
    // было окно Explorer: Explorer его знает, мы — нет. Подбираем, чтобы он не пропал до следующего перезапуска
    auto adopt = [&]() -> TrayIcon* {
        if (!IsWindow(owner)) return nullptr;
        TrayIcon i;
        i.uid = nextUid_++;
        i.hwnd = owner;
        i.id = nid.uID;
        i.hasGuid = byGuid;
        if (byGuid) i.guid = nid.guidItem;
        GetWindowThreadProcessId(owner, &i.pid);
        identify(i);
        icons_.push_back(std::move(i));
        return &icons_.back();
    };
    auto logNew = [&](TrayIcon& i, const char* how) {
        if (!i.icon) fillMissing(i);
        TLOG("tray: %s %s%s%s", how, describe(i).c_str(), !i.icon ? " (no image)" : i.standIn ? " (image from windows)" : "",
             i.callback ? "" : " (no click message yet)");
    };

    TrayIcon* existing = find();
    Reply reply = Reply::Explorer;
    switch (message) {
    case NIM_ADD: {
        const bool known = existing != nullptr;
        if (!existing && !(existing = adopt())) return Reply::Explorer;
        const bool wasRegistered = existing->registered;
        apply(*existing);
        if (existing->standIn && (nid.uFlags & NIF_ICON)) existing->standIn = false;
        // Добавленный значок говорит по старому протоколу, пока программа не пришлёт NIM_SETVERSION
        existing->registered = existing->versionKnown = true;
        existing->version = 0;
        if (!known) logNew(*existing, "+");
        else if (!wasRegistered) TLOG("tray: = %s registered (click message 0x%X)", describe(*existing).c_str(), existing->callback);
        reply = Reply::Yes;
        break;
    }
    case NIM_MODIFY:
        if (existing) {
            apply(*existing);
            if (existing->standIn && (nid.uFlags & NIF_ICON)) existing->standIn = false;
            if (!existing->icon) fillMissing(*existing);
            if (!existing->registered) reply = Reply::No;
            break;
        }
        if (!(existing = adopt())) return Reply::Explorer;
        apply(*existing);
        logNew(*existing, "+ (missed add)");
        requestRegistration(owner);
        reply = Reply::No;
        break;
    case NIM_DELETE:
        if (!existing) return Reply::Explorer;
        TLOG("tray: - %s", describe(*existing).c_str());
        if (existing->icon) DestroyIcon(existing->icon);
        icons_.erase(icons_.begin() + (existing - icons_.data()));
        break;
    case NIM_SETVERSION:
        if (!existing) {
            if (!(existing = adopt())) return Reply::Explorer;
            logNew(*existing, "+ (missed add)");
            requestRegistration(owner);
        }
        existing->version = nid.uVersion;
        existing->versionKnown = true;
        if (!existing->registered) reply = Reply::No;
        break;
    default:
        return Reply::Explorer;
    }
    // Значки умерших процессов (окно-владелец уничтожено) убираем заодно
    removeDead();
    if (onChanged) onChanged();
    return reply;
}

void TrayHost::requestRegistration(HWND owner) {
    if (std::find(asked_.begin(), asked_.end(), owner) != asked_.end()) return;
    asked_.push_back(owner);
    PostMessageW(owner, taskbarCreated_, 0, 0);
}

bool TrayHost::activateApp(DWORD pid) {
    // Главное окно программы: верхнего уровня, без владельца, с заголовком и названием, не «инструментальное» и не
    // отключённое (отключённое показывать бессмысленно — с ним ничего не сделать); видимые и свёрнутые — в первую очередь
    struct Ctx {
        DWORD pid;
        HWND best = nullptr;
        long long score = -1;
    } c{pid};
    EnumWindows(
        [](HWND h, LPARAM lp) -> BOOL {
            auto& c = *reinterpret_cast<Ctx*>(lp);
            DWORD pid = 0;
            GetWindowThreadProcessId(h, &pid);
            if (pid != c.pid || GetWindow(h, GW_OWNER)) return TRUE;
            const LONG st = GetWindowLongW(h, GWL_STYLE), ex = GetWindowLongW(h, GWL_EXSTYLE);
            if ((ex & WS_EX_TOOLWINDOW) || (st & WS_DISABLED) || (st & WS_CAPTION) != WS_CAPTION || GetWindowTextLengthW(h) == 0)
                return TRUE;
            RECT r{};
            GetWindowRect(h, &r);
            long long score = (long long)(r.right - r.left) * (r.bottom - r.top);
            if (IsWindowVisible(h)) score += 1LL << 40;
            if (score > c.score) {
                c.score = score;
                c.best = h;
            }
            return TRUE;
        },
        reinterpret_cast<LPARAM>(&c));
    if (!c.best) return false;
    if (IsIconic(c.best)) showWindowCommand(c.best, SW_RESTORE);
    else if (!IsWindowVisible(c.best)) ShowWindow(c.best, SW_SHOW);
    SetForegroundWindow(c.best);
    return true;
}

bool TrayHost::removeDead() {
    const size_t before = icons_.size();
    icons_.erase(std::remove_if(icons_.begin(), icons_.end(),
                                [](TrayIcon& i) {
                                    if (IsWindow(i.hwnd)) return false;
                                    TLOG("tray: - %s (window is gone)", describe(i).c_str());
                                    if (i.icon) DestroyIcon(i.icon);
                                    return true;
                                }),
                 icons_.end());
    return icons_.size() != before;
}

void TrayHost::fillMissing(TrayIcon& i) {
    // Снимок картинки и первая подпись, которые Windows запомнила для этого значка
    const auto all = readWindowsTrayIcons();
    if (auto it = all.find(i.key); it != all.end()) {
        if (!i.icon) i.icon = iconFromPng(it->second.snapshot);
        if (i.tip.empty()) i.tip = it->second.tooltip;
    }
    // Иначе — маленький значок самой программы
    if (!i.icon && !i.exePath.empty()) {
        HICON exeIcon = nullptr;
        if (ExtractIconExW(i.exePath.c_str(), 0, nullptr, &exeIcon, 1) > 0 && exeIcon) i.icon = exeIcon;
    }
    if (i.icon) {
        i.standIn = true;
        i.serial = serial_++;
    }
}

void TrayHost::prune() {
    if (removeDead() && onChanged) onChanged();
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
    // Ключ — без папки версии у программ на Squirrel (Discord): иначе после обновления это «новый» значок (TrayPins)
    i.key = (i.exePath.empty() ? std::wstring(L"?") : stableExeKey(i.exePath)) + L"|" + tail;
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

void TrayHost::postMouse(const TrayIcon& icon, UINT msg, POINT anchor) {
    if (!icon.callback || !IsWindow(icon.hwnd)) return;
    AllowSetForegroundWindow(icon.pid); // приложение откроет своё окно или меню поверх всех
    const bool v4 = icon.versionKnown && icon.version >= NOTIFYICON_VERSION_4;
    auto post = [&](UINT m) {
        if (v4)
            PostMessageW(icon.hwnd, icon.callback, MAKEWPARAM(anchor.x, anchor.y), MAKELPARAM(m, icon.id));
        else
            PostMessageW(icon.hwnd, icon.callback, icon.id, m);
    };
    post(msg);
    // Версия 4 после отпускания кнопки получает ещё и «смысловое» сообщение: выбор (левая) или меню (правая).
    // Версия неизвестна (значок подобран) — шлём его тоже: программа старого протокола такого сообщения не знает
    // и пропустит, а программа версии 4 только по нему и открывается
    if (v4 || !icon.versionKnown) {
        if (msg == WM_LBUTTONUP) post(NIN_SELECT);
        if (msg == WM_RBUTTONUP) post(WM_CONTEXTMENU);
    }
}

void TrayHost::mouse(const TrayIcon& icon, UINT msg, POINT anchor) {
    if (!IsWindow(icon.hwnd)) return;
    const bool up = msg == WM_LBUTTONUP || msg == WM_RBUTTONUP;
    if (!icon.callback) {
        // Программа так и не сообщила, каким сообщением передавать ей клики (значок подобран, а заново она его не
        // зарегистрировала): нажимаем его руками Explorer, иначе открываем её окно
        // [M] Правый щелчок раньше нажимал кнопку Explorer как левый (Invoke): меню программы не открывалось, вместо него —
        // её окно. Теперь правый — меню кнопки (ShowContextMenu)
        if (up) {
            const bool right = msg == WM_RBUTTONUP;
            TLOG("tray: click %s %s — the app gave no click message, asking explorer", right ? "right" : "left", describe(icon).c_str());
            clickByExplorer(icon, right);
        }
        return;
    }
    postMouse(icon, msg, anchor);
    const bool v4 = icon.versionKnown && icon.version >= NOTIFYICON_VERSION_4;
    if (up)
        TLOG("tray: click %s %s (message 0x%X, %s)", msg == WM_LBUTTONUP ? "left" : "right", describe(icon).c_str(), icon.callback,
             v4 ? "v4" : icon.versionKnown ? "v0" : "version unknown");
}

namespace {

// Кнопка значка в скрытой панели задач Explorer по подписи; true — нажата. Вызывается в фоновом потоке (MTA)
// right — меню значка: ShowContextMenu (IUIAutomationElement3) — XAML панели задач открывает его как от правого щелчка,
// программе уходит её WM_CONTEXTMENU / WM_RBUTTONUP. Левый — Invoke
bool invokeExplorerButton(HWND tray, const std::wstring& tip, bool right) {
    HWND bridge = FindWindowExW(tray, nullptr, L"Windows.UI.Composition.DesktopWindowContentBridge", nullptr);
    if (!bridge || tip.empty()) return false;
    ComPtr<IUIAutomation> uia;
    if (FAILED(CoCreateInstance(__uuidof(CUIAutomation), nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&uia)))) return false;
    ComPtr<IUIAutomationElement> root;
    if (FAILED(uia->ElementFromHandle(bridge, &root)) || !root) return false;
    // Кнопки значков программ («NotifyItemIcon»); системные (часы, сеть) — другие
    VARIANT id;
    id.vt = VT_BSTR;
    id.bstrVal = SysAllocString(L"NotifyItemIcon");
    ComPtr<IUIAutomationCondition> cond;
    const HRESULT hc = uia->CreatePropertyCondition(UIA_AutomationIdPropertyId, id, &cond);
    VariantClear(&id);
    ComPtr<IUIAutomationElementArray> all;
    if (FAILED(hc) || FAILED(root->FindAll(TreeScope_Descendants, cond.Get(), &all)) || !all) return false;
    // Имя кнопки — подпись значка; сравниваем первую строку: целиком лучше, чем по началу
    auto firstLine = [](std::wstring s) {
        if (size_t nl = s.find_first_of(L"\r\n"); nl != std::wstring::npos) s.resize(nl);
        return s;
    };
    const std::wstring want = firstLine(tip);
    int n = 0, bestScore = 0;
    all->get_Length(&n);
    ComPtr<IUIAutomationElement> best;
    for (int k = 0; k < n; ++k) {
        ComPtr<IUIAutomationElement> e;
        BSTR bn = nullptr;
        if (FAILED(all->GetElement(k, &e)) || !e || FAILED(e->get_CurrentName(&bn))) continue;
        const std::wstring name = firstLine(bn ? bn : L"");
        SysFreeString(bn);
        const int score = name == want ? 2 : (!name.empty() && (name.rfind(want, 0) == 0 || want.rfind(name, 0) == 0)) ? 1 : 0;
        if (score > bestScore) {
            bestScore = score;
            best = e;
        }
    }
    if (!best) return false;
    if (right) {
        ComPtr<IUIAutomationElement3> e3;
        return SUCCEEDED(best.As(&e3)) && e3 && SUCCEEDED(e3->ShowContextMenu());
    }
    ComPtr<IUIAutomationInvokePattern> invoke;
    return best && SUCCEEDED(best->GetCurrentPatternAs(UIA_InvokePatternId, IID_PPV_ARGS(&invoke))) && invoke && SUCCEEDED(invoke->Invoke());
}

} // namespace

void TrayHost::clickByExplorer(const TrayIcon& icon, bool right) {
    AllowSetForegroundWindow(icon.pid); // программа откроет своё окно поверх всех
    const WPARAM failed = right ? 2 : 0;
    HWND tray = explorerTray();
    if (!tray || !hwnd_) {
        PostMessageW(hwnd_, kMsgExplorerClicked, failed, icon.pid);
        return;
    }
    std::thread([tray, host = hwnd_, tip = icon.tip, pid = icon.pid, right, failed] {
        const bool mta = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
        const bool ok = invokeExplorerButton(tray, tip, right);
        if (mta) CoUninitialize();
        PostMessageW(host, kMsgExplorerClicked, ok ? 1 : failed, pid);
    }).detach();
}

void TrayHost::click(const TrayIcon& icon, bool right, POINT anchor) {
    mouse(icon, right ? WM_RBUTTONDOWN : WM_LBUTTONDOWN, anchor);
    mouse(icon, right ? WM_RBUTTONUP : WM_LBUTTONUP, anchor);
}

void TrayHost::open(const TrayIcon& icon, POINT anchor) {
    // Как двойной щелчок по значку на панели задач: нажатие, отпускание, второе нажатие (DBLCLK), отпускание
    click(icon, false, anchor);
    mouse(icon, WM_LBUTTONDBLCLK, anchor);
    mouse(icon, WM_LBUTTONUP, anchor);
}

} // namespace tahoe
