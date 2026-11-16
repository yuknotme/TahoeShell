#include "platform/NativeMenus.h"
#include "core/Log.h"
#include "platform/ForeignMenu.h"

#include <tlhelp32.h>

namespace tahoe {

namespace {

// Сообщения окна меню (#32768) — внутренние у Windows, но стабильные со времён Windows 2000 (их же используют средства
// специальных возможностей); MN_GETHMENU — в winuser.h
#ifndef MN_GETHMENU
#define MN_GETHMENU 0x01E1
#endif
constexpr UINT kMnSelectItem = 0x01E5;
constexpr UINT kMnDblClk = 0x01F1;
constexpr UINT kStepTimeoutMs = 700; // подменю программы так и не открылось — отмена
constexpr UINT kStuckCheckMs = 250;  // меню программы после Esc ещё на месте — закрыть иначе
constexpr int kLateShowMs = 1500;    // окно меню создано, но не показано — сколько ещё ждать показа
constexpr int kMaxDepth = 3, kMaxSubmenus = 48;
// Меню не Win32: сколько ждать его пунктов. Chromium и CEF включают доступность по первому запросу — дерево приходит
// через 0.1–0.5 с; остальные (WPF) отдают сразу, а не отдают (Telegram) — нечего и ждать
constexpr ULONGLONG kReadChromiumMs = 900, kReadOtherMs = 250;
constexpr DWORD kReadRetryMs = 25;
constexpr ULONGLONG kSettleMs = 150; // пункты прочитаны, а картинки в них ещё без размера — сколько ждать раскладки
constexpr int kReplayMs = 1500;      // повторный щелчок: меню программы так и не появилось — пункт не выполнен
constexpr UINT kCloseCheckMs = 120;  // меню программы после Esc ещё на экране — отдать фокус прежнему окну
constexpr UINT kRegionPollMs = 50;   // окно меню с нашей пустой областью скрылось — вернуть область
constexpr ULONGLONG kStuckMs = 3000; // не скрылось так долго — вернуть всё равно (лучше видимое меню, чем невидимое)
constexpr size_t kMaxPidHooks = 24;

NativeMenus* g_self = nullptr;

bool isMenuWindow(HWND hwnd) {
    wchar_t cls[16]{};
    return hwnd && GetClassNameW(hwnd, cls, (int)std::size(cls)) && !wcscmp(cls, L"#32768");
}

// Программа и её дочерние процессы (меню Steam рисует steamwebhelper, дочерний процесс steam.exe)
std::vector<DWORD> appProcesses(DWORD pid) {
    std::vector<DWORD> out{pid};
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return out;
    PROCESSENTRY32W pe{sizeof(pe)};
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
        if (pe.th32ParentProcessID == pid && pe.th32ProcessID != pid) out.push_back(pe.th32ProcessID);
    CloseHandle(snap);
    return out;
}

// Окна Chromium и CEF: доступность включается по первому запросу, пунктов ждём дольше
bool chromiumLike(HWND hwnd) {
    wchar_t cls[64]{};
    GetClassNameW(hwnd, cls, (int)std::size(cls));
    return !wcsncmp(cls, L"Chrome_WidgetWin", 16) || !wcscmp(cls, L"SDL_app") || wcsstr(cls, L"Cef") != nullptr;
}

// «&Открыть окно\tCtrl+O» → «Открыть окно» и «Ctrl+O»; «&&» — сам знак «&»
void splitTitle(const std::wstring& raw, std::wstring& title, std::wstring& shortcut) {
    std::wstring text = raw;
    if (size_t tab = text.find(L'\t'); tab != std::wstring::npos) {
        shortcut = text.substr(tab + 1);
        text.resize(tab);
    }
    title.clear();
    for (size_t i = 0; i < text.size(); ++i) {
        if (text[i] == L'&') {
            if (i + 1 < text.size() && text[i + 1] == L'&') title += L'&', ++i;
            continue;
        }
        title += text[i];
    }
    // Многоточие программ — тремя точками; у Mac — один знак
    if (title.size() >= 3 && title.compare(title.size() - 3, 3, L"...") == 0) title.replace(title.size() - 3, 3, L"…");
    while (!title.empty() && title.back() == L' ') title.pop_back();
}

// Пункты меню другой программы. Подменю программы часто наполняют в WM_INITMENUPOPUP (перед открытием) — его же шлём
// владельцу меню, как сделало бы само меню. foreign — пункт без текста, нарисованный программой: такого не показать
void readItems(HMENU menu, HWND owner, int depth, int& budget, std::vector<NativeMenuItem>& out, bool& foreign) {
    const int n = GetMenuItemCount(menu);
    if (n < 0) {
        foreign = true;
        return;
    }
    for (int i = 0; i < n; ++i) {
        NativeMenuItem item;
        MENUITEMINFOW mi{sizeof(mi)};
        mi.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_SUBMENU | MIIM_STRING | MIIM_BITMAP;
        if (!GetMenuItemInfoW(menu, (UINT)i, TRUE, &mi)) {
            foreign = true;
            return;
        }
        std::wstring raw;
        if (mi.cch > 0) {
            raw.resize(mi.cch + 1);
            mi.dwTypeData = raw.data();
            mi.cch += 1;
            mi.fMask = MIIM_STRING;
            if (GetMenuItemInfoW(menu, (UINT)i, TRUE, &mi)) raw.resize(wcsnlen(raw.c_str(), raw.size()));
            else raw.clear();
            mi.fMask = MIIM_FTYPE | MIIM_STATE | MIIM_SUBMENU | MIIM_BITMAP;
            GetMenuItemInfoW(menu, (UINT)i, TRUE, &mi);
        }
        item.separator = (mi.fType & MFT_SEPARATOR) != 0;
        item.ownerDraw = (mi.fType & MFT_OWNERDRAW) != 0;
        item.enabled = (mi.fState & MFS_DISABLED) == 0;
        item.checked = (mi.fState & MFS_CHECKED) != 0;
        if (!item.separator) {
            splitTitle(raw, item.title, item.shortcut);
            if (item.title.empty()) {
                // Без текста: картинка или рисунок программы — показать нечего
                foreign = true;
                return;
            }
        }
        if (mi.hSubMenu && !item.separator) {
            item.submenu = true;
            if (depth < kMaxDepth && budget-- > 0) {
                DWORD_PTR r = 0;
                if (owner)
                    SendMessageTimeoutW(owner, WM_INITMENUPOPUP, (WPARAM)mi.hSubMenu, MAKELPARAM(i, FALSE), SMTO_ABORTIFHUNG, 300, &r);
                readItems(mi.hSubMenu, owner, depth + 1, budget, item.children, foreign);
                if (foreign) return;
            }
        }
        out.push_back(std::move(item));
    }
}

} // namespace

void NativeMenus::start(HWND notify) {
    notify_ = notify;
    g_self = this;
    thread_.start();
}

void NativeMenus::stop() {
    thread_.post([this] {
        unhook();
        if (timer_) KillTimer(nullptr, timer_);
        timer_ = 0;
        // Ни одно меню программы не должно остаться невидимым после нас. Кроме зависшей программы: SetWindowRgn ждал бы её
        // поток без срока, а stop() ждёт этот поток — выход встал бы ещё до возврата панели задач
        for (const Hidden& h : regions_) {
            if (!IsWindow(h.hwnd)) continue;
            if (IsHungAppWindow(h.hwnd)) TLOG("traymenu: the app is not responding — its menu region is left as is");
            else SetWindowRgn(h.hwnd, nullptr, TRUE);
        }
        regions_.clear();
        concealed_ = 0;
    });
    thread_.stop();
    foreignmenu::stop();
    if (g_self == this) g_self = nullptr;
}

uint64_t NativeMenus::arm(DWORD pid, POINT anchor, int ms, bool right, std::function<void()> replayClick) {
    uint64_t token;
    {
        std::lock_guard lock(mutex_);
        token = nextToken_++;
    }
    // Хуки должны стоять до того, как щелчок уйдёт программе: ждём поток (обычно доли миллисекунды). Событие живёт, пока
    // нужно и нам, и задаче: занятый поток выполнит её позже наших 100 мс — SetEvent уже закрытого дескриптора задел бы
    // чужой объект, получивший тот же номер
    const HANDLE readyHandle = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    const std::shared_ptr<void> ready = readyHandle ? std::shared_ptr<void>(readyHandle, CloseHandle) : nullptr;
    const HWND foreground = GetForegroundWindow();
    std::vector<DWORD> pids = right ? appProcesses(pid) : std::vector<DWORD>{pid};
    thread_.post([this, token, pid, anchor, ms, ready, right, foreground, pids = std::move(pids), replayClick = std::move(replayClick)] {
        // Прежнее меню программы ещё держим (щёлкнули по другому значку, пока было открыто наше) — закрыть его
        if (cap_.token && !cap_.done && cap_.opened) cancelNow();
        if (cap_.foreign) release(cap_.foreign);
        unhook();
        {
            std::lock_guard lock(mutex_);
            cap_ = Capture{};
            cap_.token = token;
            cap_.pid = pid;
            cap_.anchor = anchor;
            cap_.right = right;
            cap_.pids = pids;
            cap_.replayClick = replayClick;
        }
        previousForeground_ = foreground;
        path_.clear();
        pathAt_ = 0;
        hook(pid);
        startTimer(ms);
        if (ready) SetEvent(ready.get());
    });
    if (ready) WaitForSingleObject(ready.get(), 100);
    return token;
}

void NativeMenus::settle(uint64_t token, int ms) {
    thread_.post([this, token, ms] {
        if (cap_.token != token || cap_.done || cap_.opened || cap_.menu) return;
        startTimer(ms);
    });
}

void NativeMenus::startTimer(int ms) {
    if (timer_) KillTimer(nullptr, timer_);
    cap_.until = GetTickCount64() + (ULONGLONG)ms;
    timer_ = SetTimer(nullptr, 0, (UINT)ms, [](HWND, UINT, UINT_PTR id, DWORD) {
        if (!g_self || id != g_self->timer_) return;
        KillTimer(nullptr, id);
        g_self->timer_ = 0;
        Capture& c = g_self->cap_;
        if (c.done || c.opened) return;
        if (c.replaying) {
            TLOG("traymenu: the app menu did not come back — item not chosen");
            if (c.foreign) g_self->release(c.foreign);
            g_self->finish(Event::Closed, false);
            return;
        }
        if (c.foreign) return; // меню не Win32 читается — ответ придёт из потока UI Automation
        // Ни меню, ни окна: программа не ответила (значок «мёртвый», программа занята или запущена от администратора)
        if (!c.menu) {
            g_self->finish(c.responded ? Event::Responded : Event::Silent);
            return;
        }
        // Окно меню создано, а показа всё нет — ждём ещё; не дождались — окно на место у значка (покажет — будет видно)
        if (!c.extended) {
            c.extended = true;
            g_self->startTimer(kLateShowMs);
            return;
        }
        g_self->placeAtAnchor(c.menu);
        g_self->finish(Event::Responded);
    });
}

void NativeMenus::placeAtAnchor(HWND hwnd) {
    if (!IsWindow(hwnd)) return;
    RECT r{};
    GetWindowRect(hwnd, &r);
    const int w = r.right - r.left, h = r.bottom - r.top;
    POINT at = cap_.anchor;
    MONITORINFO mi{sizeof(mi)};
    if (GetMonitorInfoW(MonitorFromPoint(at, MONITOR_DEFAULTTONEAREST), &mi)) {
        at.x = std::clamp<LONG>(at.x, mi.rcWork.left, std::max(mi.rcWork.left, mi.rcWork.right - w));
        at.y = std::clamp<LONG>(at.y, mi.rcWork.top, std::max(mi.rcWork.top, mi.rcWork.bottom - h));
    }
    // Без ожидания: меню возвращается на экран, мелькнуть тут нечему, а ждать поток программы (вдруг зависла) незачем
    SetWindowPos(hwnd, HWND_TOPMOST, at.x, at.y, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_ASYNCWINDOWPOS);
}

bool NativeMenus::take(uint64_t token, std::vector<NativeMenuItem>& items) {
    std::lock_guard lock(mutex_);
    if (cap_.token != token) return false;
    items = cap_.items;
    return true;
}


void NativeMenus::hook(DWORD pid) {
    auto add = [this](DWORD from, DWORD to, DWORD process) {
        if (HWINEVENTHOOK h = SetWinEventHook(from, to, nullptr, onEvent, process, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS))
            hooks_.push_back(h);
    };
    add(EVENT_OBJECT_CREATE, EVENT_OBJECT_SHOW, pid);                         // окно меню создано — прочь до показа
    // Дочерние процессы программы (правый щелчок): меню не Win32 может рисовать не она сама (Steam — steamwebhelper)
    for (size_t i = 1; i < cap_.pids.size() && i < kMaxPidHooks; ++i) add(EVENT_OBJECT_CREATE, EVENT_OBJECT_SHOW, cap_.pids[i]);
    add(EVENT_SYSTEM_MENUPOPUPSTART, EVENT_SYSTEM_MENUPOPUPEND, 0);         // меню другого процесса программы, конец меню
    add(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, 0);               // программа ответила своим окном
}

void NativeMenus::unhook() {
    for (HWINEVENTHOOK h : hooks_) UnhookWinEvent(h);
    hooks_.clear();
}

void CALLBACK NativeMenus::onEvent(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG, DWORD, DWORD) {
    if (g_self && hwnd) g_self->handle(event, hwnd, idObject);
}

void NativeMenus::hideWindow(HWND hwnd) {
    // Синхронно: вызов ждёт, пока поток меню программы его примет, — тогда меню не успевает показаться (см. заголовок).
    // Ждёт без срока: зависшей программе — не звать, иначе поток traymenu встаёт навсегда (каждый щелчок по трею потом
    // ждёт его, а выход — на stop(), ещё до возврата панели задач). Зависшее окно и так не рисуется
    if (IsHungAppWindow(hwnd)) {
        TLOG("traymenu: the app is not responding — its menu is not hidden");
        return;
    }
    SetWindowPos(hwnd, nullptr, -32000, -32000, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
}

namespace {
// Окно для журнала: класс и pid (кто стал активным, пока открыто меню программы)
std::string describeWindow(HWND h) {
    wchar_t cls[64] = L"";
    if (h) GetClassNameW(h, cls, 64);
    DWORD pid = 0;
    if (h) GetWindowThreadProcessId(h, &pid);
    char b[160];
    sprintf_s(b, "[%s] pid %lu%s", narrow(cls).c_str(), pid, pid == GetCurrentProcessId() ? " (ours)" : "");
    return b;
}
} // namespace

void NativeMenus::handle(DWORD event, HWND hwnd, LONG idObject) {
    Capture& c = cap_;
    if (!c.token || c.done) return;
    const ULONGLONG now = GetTickCount64();
    switch (event) {
    case EVENT_OBJECT_CREATE:
    case EVENT_OBJECT_SHOW: {
        if (idObject != OBJID_WINDOW) return;
        if (!isMenuWindow(hwnd)) {
            // Меню не Win32 (правый щелчок): спрятать сразу — при создании (Chromium, WPF) или показе (Steam показывает
            // то же окно снова), — и читать пункты, как только оно показано
            if (c.right && !c.menu && foreignCandidate(hwnd)) {
                if (!c.foreign && !c.opened && (now <= c.until || c.replaying)) {
                    c.foreign = hwnd;
                    conceal(hwnd);
                    if (IsWindowVisible(hwnd)) readForeign();
                    return;
                }
                if (hwnd == c.foreign) {
                    conceal(hwnd); // Steam снова показал окно, уже с нашей областью — ничего не случится
                    if (event == EVENT_OBJECT_SHOW && !c.reading && !c.opened) readForeign();
                    return;
                }
                // Подменю, раскрытое на время чтения или по пути к пункту (у Chromium — своё окно)
                if (c.foreign && (c.reading || c.replaying)) {
                    conceal(hwnd);
                    return;
                }
            }
            // Своё окно программы (меню Qt, Chromium, окно настроек) — программа ответила сама
            if (event == EVENT_OBJECT_SHOW && GetAncestor(hwnd, GA_ROOT) == hwnd && IsWindowVisible(hwnd)) c.responded = true;
            return;
        }
        const bool known = std::find(c.levels.begin(), c.levels.end(), hwnd) != c.levels.end() || hwnd == c.menu;
        if (!c.menu) {
            if (now > c.until) return;
            c.menu = hwnd;
            c.menuThread = GetWindowThreadProcessId(hwnd, nullptr);
        } else if (!known && GetWindowThreadProcessId(hwnd, nullptr) != c.menuThread) {
            return;
        }
        hideWindow(hwnd); // и подменю, которые открываем по пути к пункту
        return;
    }
    case EVENT_SYSTEM_MENUPOPUPSTART: {
        if (!isMenuWindow(hwnd)) {
            if (!c.menu && now <= c.until) c.responded = true; // меню не Win32 (Qt и т. п.) — показывается своим окном
            return;
        }
        if (!c.menu) {
            // Меню открыл другой процесс той же программы (или процесс без событий создания) — прячем сейчас
            if (now > c.until) return;
            c.menu = hwnd;
            c.menuThread = GetWindowThreadProcessId(hwnd, nullptr);
            hideWindow(hwnd);
        }
        if (hwnd == c.menu) {
            if (c.opened || c.reading) return;
            c.reading = true;
            const bool ok = readMenu(hwnd);
            c.reading = false;
            if (c.done) return;
            if (!ok) {
                // Меню нарисовано программой — показать его нельзя: возвращаем меню программы на экран у значка
                placeAtAnchor(hwnd);
                TLOG("traymenu: menu drawn by the app — shown as is");
                finish(Event::Foreign);
                return;
            }
            c.opened = true;
            c.levels = {hwnd};
            if (timer_) {
                KillTimer(nullptr, timer_);
                timer_ = 0;
            }
            post(Event::Opened, c.token);
            return;
        }
        // Подменю, открытое по пути к выбранному пункту
        if (!path_.empty() && GetWindowThreadProcessId(hwnd, nullptr) == c.menuThread &&
            std::find(c.levels.begin(), c.levels.end(), hwnd) == c.levels.end()) {
            hideWindow(hwnd);
            c.levels.push_back(hwnd);
            step();
        }
        return;
    }
    case EVENT_SYSTEM_MENUPOPUPEND:
        if (hwnd == c.menu && c.opened) {
            TLOG("traymenu: app menu closed%s, active window %s", path_.empty() ? " by itself" : "",
                 describeWindow(GetForegroundWindow()).c_str());
            finish(Event::Closed);
        }
        return;
    case EVENT_SYSTEM_FOREGROUND:
        // Меню Win32 закрывается, когда активным становится другое окно: кто это был — в журнал
        if (c.opened) TLOG("traymenu: active window changed while the app menu is open: %s", describeWindow(hwnd).c_str());
        if (!c.menu && now <= c.until) {
            DWORD pid = 0;
            GetWindowThreadProcessId(hwnd, &pid);
            // Программы перед своим меню делают активным своё (часто невидимое) окно; ответом считаем видимое окно
            if (pid != GetCurrentProcessId() && IsWindowVisible(hwnd)) c.responded = true;
        }
        return;
    }
}

bool NativeMenus::readMenu(HWND menuWindow) {
    DWORD_PTR r = 0;
    if (!SendMessageTimeoutW(menuWindow, MN_GETHMENU, 0, 0, SMTO_ABORTIFHUNG, 300, &r) || !r) {
        TLOG("traymenu: MN_GETHMENU failed");
        return false;
    }
    GUITHREADINFO gti{sizeof(gti)};
    HWND owner = GetGUIThreadInfo(cap_.menuThread, &gti) ? gti.hwndMenuOwner : nullptr;
    std::vector<NativeMenuItem> items;
    bool foreign = false;
    int budget = kMaxSubmenus;
    readItems((HMENU)r, owner, 0, budget, items, foreign);
    if (foreign || items.empty()) return false;
    std::lock_guard lock(mutex_);
    cap_.items = std::move(items);
    return true;
}

void NativeMenus::invoke(uint64_t token, std::vector<int> path) {
    thread_.post([this, token, path = std::move(path)] {
        if (cap_.token != token || path.empty()) return;
        if (cap_.uia) {
            // Меню не Win32 уже закрыто — открыть его ещё раз (спрятанным) и нажать пункт
            cap_.replayPath = path;
            replay();
            return;
        }
        if (!cap_.opened || cap_.done) return;
        path_ = path;
        pathAt_ = 0;
        step();
    });
}

void NativeMenus::step() {
    Capture& c = cap_;
    if (pathAt_ >= path_.size() || pathAt_ >= c.levels.size()) return;
    HWND w = c.levels[pathAt_];
    const int index = path_[pathAt_];
    if (!IsWindow(w)) return;
    if (pathAt_ + 1 == path_.size()) {
        // Пункт — двойным щелчком меню по нему: программа получает свою команду, меню закрывается (MENUPOPUPEND)
        PostMessageW(w, kMnDblClk, (WPARAM)index, 0);
        TLOG("traymenu: item chosen (depth %zu)", path_.size());
        ++pathAt_;
        return;
    }
    // Подменю — выделить и открыть стрелкой, как с клавиатуры; дальше — когда оно откроется (MENUPOPUPSTART)
    PostMessageW(w, kMnSelectItem, (WPARAM)index, 0);
    PostMessageW(w, WM_KEYDOWN, VK_RIGHT, 0);
    ++pathAt_;
    if (timer_) KillTimer(nullptr, timer_);
    timer_ = SetTimer(nullptr, 0, kStepTimeoutMs, [](HWND, UINT, UINT_PTR id, DWORD) {
        if (!g_self || id != g_self->timer_) return;
        KillTimer(nullptr, id);
        g_self->timer_ = 0;
        if (g_self->cap_.done) return;
        TLOG("traymenu: submenu did not open — cancelling");
        g_self->cancelNow();
    });
}

void NativeMenus::cancel(uint64_t token) {
    thread_.post([this, token] {
        if (cap_.token != token || cap_.done) return;
        cancelNow();
    });
}

void NativeMenus::cancelNow() {
    Capture& c = cap_;
    if (c.foreign && !c.uia) release(c.foreign); // ещё читалось — меню программы уже не нужно
    if (c.opened && c.menu && IsWindow(c.menu)) {
        // Каждый Esc закрывает один уровень меню — с самого глубокого
        for (auto it = c.levels.rbegin(); it != c.levels.rend(); ++it)
            if (IsWindow(*it)) PostMessageW(*it, WM_KEYDOWN, VK_ESCAPE, 0);
        // Меню, не ответившее на Esc, закрывает WM_CANCELMODE его владельцу (DefWindowProc заканчивает меню) — через миг
        stuckMenu_ = c.menu;
        stuckThread_ = c.menuThread;
        SetTimer(nullptr, 0, kStuckCheckMs, [](HWND, UINT, UINT_PTR id, DWORD) {
            KillTimer(nullptr, id);
            if (!g_self || !g_self->stuckMenu_) return;
            const HWND menu = g_self->stuckMenu_;
            g_self->stuckMenu_ = nullptr;
            if (!IsWindow(menu) || !IsWindowVisible(menu)) return;
            GUITHREADINFO gti{sizeof(gti)};
            if (GetGUIThreadInfo(g_self->stuckThread_, &gti) && gti.hwndMenuOwner) {
                TLOG("traymenu: app menu ignored Esc — WM_CANCELMODE to its owner");
                PostMessageW(gti.hwndMenuOwner, WM_CANCELMODE, 0, 0);
            }
        });
    }
    finish(Event::Closed);
}

void NativeMenus::finish(Event e, bool notify) {
    if (cap_.done) return;
    cap_.done = true;
    cap_.replaying = false;
    unhook();
    if (timer_) {
        KillTimer(nullptr, timer_);
        timer_ = 0;
    }
    if (notify) post(e, cap_.token);
}

// ───────────────────────────── меню не Win32 (UI Automation) ─────────────────────────────

bool NativeMenus::foreignCandidate(HWND hwnd) const {
    if (GetAncestor(hwnd, GA_ROOT) != hwnd) return false;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (std::find(cap_.pids.begin(), cap_.pids.end(), pid) == cap_.pids.end()) return false;
    // Меню — всплывающее окно поверх всех или «инструментальное» (Chromium, CEF, WPF — оба признака), не окно панели задач.
    // Заголовок не признак: у окна меню Steam (SDL) стиль с заголовком, хотя рамки нет
    const LONG style = GetWindowLongW(hwnd, GWL_STYLE), ex = GetWindowLongW(hwnd, GWL_EXSTYLE);
    return (style & WS_POPUP) && !(ex & WS_EX_APPWINDOW) && (ex & (WS_EX_TOPMOST | WS_EX_TOOLWINDOW));
}

void NativeMenus::conceal(HWND hwnd) {
    for (Hidden& h : regions_)
        if (h.hwnd == hwnd) {
            h.released = false;
            return;
        }
    // SetWindowRgn чужому окну ждёт его поток без срока (как hideWindow) — зависшей программе не звать
    if (IsHungAppWindow(hwnd)) {
        TLOG("traymenu: the app is not responding — its menu is not hidden");
        return;
    }
    HRGN empty = CreateRectRgn(0, 0, 0, 0);
    if (!SetWindowRgn(hwnd, empty, FALSE)) {
        DeleteObject(empty); // область не принята — она по-прежнему наша
        TLOG("traymenu: could not hide the app menu (%lu)", GetLastError());
        return;
    }
    regions_.push_back(Hidden{hwnd, GetTickCount64(), false});
    concealed_ = (int)regions_.size();
    if (!regionTimer_)
        regionTimer_ = SetTimer(nullptr, 0, kRegionPollMs, [](HWND, UINT, UINT_PTR, DWORD) {
            if (g_self) g_self->serviceRegions();
        });
}

void NativeMenus::reveal(HWND hwnd) {
    // Программа зависла — область вернёт serviceRegions, когда она оживёт (не позже kStuckMs после этого): ждать её
    // поток здесь — встать навсегда
    if (IsWindow(hwnd) && IsHungAppWindow(hwnd)) {
        release(hwnd);
        return;
    }
    std::erase_if(regions_, [hwnd](const Hidden& h) { return h.hwnd == hwnd; });
    concealed_ = (int)regions_.size();
    if (IsWindow(hwnd)) SetWindowRgn(hwnd, nullptr, TRUE);
}

void NativeMenus::release(HWND hwnd) {
    for (Hidden& h : regions_)
        if (h.hwnd == hwnd && !h.released) {
            h.released = true;
            h.since = GetTickCount64();
        }
}

void NativeMenus::serviceRegions() {
    const ULONGLONG now = GetTickCount64();
    std::erase_if(regions_, [&](Hidden& h) {
        if (!IsWindow(h.hwnd)) return true;
        if (IsHungAppWindow(h.hwnd)) return false; // SetWindowRgn ждал бы её поток без срока — вернём, когда оживёт
        if (IsWindowVisible(h.hwnd)) {
            h.shown = true;
        } else if (h.shown || (h.released && now - h.since > kStuckMs)) {
            // Закрылось (или так и не показалось, хотя уже не наше) — окну его вид обратно: Steam покажет это же окно снова
            SetWindowRgn(h.hwnd, nullptr, FALSE);
            return true;
        } else {
            return false;
        }
        if (h.released && now - h.since > kStuckMs) {
            TLOG("traymenu: the app menu did not close — shown again");
            SetWindowRgn(h.hwnd, nullptr, TRUE);
            return true;
        }
        return false;
    });
    concealed_ = (int)regions_.size();
    if (regions_.empty() && regionTimer_) {
        KillTimer(nullptr, regionTimer_);
        regionTimer_ = 0;
    }
}

void NativeMenus::readForeign() {
    Capture& c = cap_;
    if (c.reading || !c.foreign) return;
    c.reading = true;
    const HWND menu = c.foreign;
    const uint64_t token = c.token;
    const std::vector<DWORD> pids = c.pids;
    const bool replaying = c.replaying;
    const std::vector<int> path = c.replayPath;
    const std::vector<std::wstring> titles = c.replayTitles;
    const ULONGLONG deadline = GetTickCount64() + (chromiumLike(menu) ? kReadChromiumMs : kReadOtherMs);
    foreignmenu::post([this, menu, token, pids, replaying, path, titles, deadline] {
        // Дерево Chromium и CEF может быть ещё пустым — спрашиваем, пока не появится
        std::vector<NativeMenuItem> items, unsettled;
        bool ok = false;
        ULONGLONG firstRead = 0;
        for (;;) {
            bool settled = true;
            ok = replaying ? foreignmenu::invoke(menu, pids, path, titles) : foreignmenu::read(menu, pids, items, &settled);
            if (ok && !settled) {
                // Пункты есть, картинки ещё раскладываются — подождать немного (не дольше kSettleMs): дальше — как есть
                if (!firstRead) firstRead = GetTickCount64();
                unsettled = items;
                ok = GetTickCount64() - firstRead > kSettleMs;
            }
            if (ok || GetTickCount64() > deadline || !IsWindowVisible(menu)) break;
            Sleep(kReadRetryMs);
        }
        if (!ok && !unsettled.empty()) {
            items = std::move(unsettled);
            ok = true;
        }
        thread_.post([this, menu, token, ok, replaying, items = std::move(items)]() mutable {
            Capture& c = cap_;
            if (c.token != token || c.foreign != menu) {
                closeForeign(menu); // щелчок уже другой — это меню никому не нужно
                return;
            }
            c.reading = false;
            if (replaying) {
                TLOG("traymenu: app item %s", ok ? "chosen" : "not chosen");
                if (ok) ++chosen_;
                closeForeign(menu); // выбор обычно закрывает меню сам; нет — закроем
                finish(Event::Closed, false);
                return;
            }
            if (c.done) {
                closeForeign(menu);
                return;
            }
            if (!ok) {
                // Пунктов нет (Telegram рисует меню сам и ничего о нём не сообщает) — пусть будет меню программы
                TLOG("traymenu: app menu is not readable — shown as is");
                reveal(menu);
                finish(Event::Foreign);
                return;
            }
            {
                std::lock_guard lock(mutex_);
                c.items = std::move(items);
            }
            c.opened = true;
            c.uia = true;
            if (timer_) {
                KillTimer(nullptr, timer_);
                timer_ = 0;
            }
            unhook();
            // Наше меню — вместо её: её закрыть сразу (держать открытой нельзя — Steam держит фокус клавиатуры)
            closeForeign(menu);
            post(Event::Opened, token);
        });
    });
}

void NativeMenus::closeForeign(HWND hwnd) {
    release(hwnd);
    if (!IsWindow(hwnd) || !IsWindowVisible(hwnd)) return;
    // Chromium и WPF закрывают меню по Esc; Steam — только потеряв фокус: тогда фокус — окну, что было активным до щелчка
    PostMessageW(hwnd, WM_KEYDOWN, VK_ESCAPE, 0);
    PostMessageW(hwnd, WM_KEYUP, VK_ESCAPE, 0);
    closing_ = hwnd;
    SetTimer(nullptr, 0, kCloseCheckMs, [](HWND, UINT, UINT_PTR id, DWORD) {
        KillTimer(nullptr, id);
        if (!g_self || !g_self->closing_) return;
        const HWND menu = g_self->closing_;
        g_self->closing_ = nullptr;
        if (!IsWindow(menu) || !IsWindowVisible(menu) || GetForegroundWindow() != menu) return;
        HWND back = g_self->previousForeground_;
        if (!back || !IsWindow(back) || !IsWindowVisible(back)) back = GetShellWindow();
        if (back && SetForegroundWindow(back)) {
            TLOG("traymenu: app menu ignored Esc — focus back to the previous window");
            return;
        }
        // Права отдать фокус нет (щелчок пришёл не от мыши: самопроверка, повтор) — Esc с клавиатуры: активно сейчас именно
        // меню программы, а наш хук клавиатуры присланные так нажатия пропускает (LLKHF_INJECTED)
        INPUT in[2]{};
        in[0].type = in[1].type = INPUT_KEYBOARD;
        in[0].ki.wVk = in[1].ki.wVk = VK_ESCAPE;
        in[1].ki.dwFlags = KEYEVENTF_KEYUP;
        const UINT sent = SendInput(2, in, sizeof(INPUT));
        TLOG("traymenu: app menu ignored Esc — Esc key to it (%u)", sent);
    });
}

void NativeMenus::replay() {
    Capture& c = cap_;
    if (!c.replayClick) return;
    // Названия по пути — проверить, что меню то же (у Steam недавние игры меняются местами)
    c.replayTitles.clear();
    {
        std::lock_guard lock(mutex_);
        const std::vector<NativeMenuItem>* level = &c.items;
        for (int i : c.replayPath) {
            if (i < 0 || i >= (int)level->size()) break;
            c.replayTitles.push_back((*level)[(size_t)i].title);
            level = &(*level)[(size_t)i].children;
        }
    }
    if (c.foreign) release(c.foreign);
    c.foreign = nullptr;
    c.opened = false;
    c.done = false;
    c.reading = false;
    c.replaying = true;
    c.until = GetTickCount64() + kReplayMs;
    unhook();
    hook(c.pid);
    startTimer(kReplayMs);
    c.replayClick();
}

void NativeMenus::post(Event e, uint64_t token) {
    if (notify_) PostMessageW(notify_, WM_APP_NATIVEMENU, (WPARAM)e, (LPARAM)token);
}

} // namespace tahoe
