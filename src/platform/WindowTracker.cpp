#include "platform/WindowTracker.h"
#include "core/Log.h"

#include <shobjidl.h>

namespace tahoe {

namespace {
WindowTracker* g_tracker = nullptr;

// Окно, спрятанное оболочкой (DWM_CLOAKED_SHELL), — на каком-то рабочем столе. [M] Так прячутся окна других рабочих
// столов (у них свой рабочий стол — их оставляем), а ещё закрытые, но не выгруженные программы UWP: «Параметры» Windows
// после закрытия держат окно ApplicationFrameWindow спрятанным без рабочего стола (GUID_NULL) — Dock показывал точку
// «запущено» у «Системных настроек», а стекло окна настроек видело на его месте серый прямоугольник
bool onSomeDesktop(HWND hwnd) {
    thread_local ComPtr<IVirtualDesktopManager> vdm;
    thread_local bool tried = false;
    if (!tried) {
        tried = true;
        CoCreateInstance(CLSID_VirtualDesktopManager, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&vdm));
    }
    if (!vdm) return true; // не узнать (поток без COM) — как раньше
    GUID id{};
    return SUCCEEDED(vdm->GetWindowDesktopId(hwnd, &id)) && id != GUID_NULL;
}
constexpr WPARAM kRescan = 1;
constexpr WPARAM kMoved = 2;
constexpr WPARAM kForeground = 3;
constexpr WPARAM kMoveStart = 4;
constexpr WPARAM kHidden = 6;
constexpr WPARAM kMinimizeStart = 5; // lParam — окно
}

bool WindowTracker::isTaskbarWindow(HWND hwnd) {
    if (!IsWindowVisible(hwnd)) return false;
    LONG_PTR ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    bool appWindow = (ex & WS_EX_APPWINDOW) != 0;
    if (!appWindow) {
        if (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) return false;
        if (GetWindow(hwnd, GW_OWNER) != nullptr) return false;
    }
    // Скрытые DWM окна: приостановленные UWP и пр. Окна на другом рабочем столе (CLOAKED_SHELL) — оставляем, а спрятанные
    // оболочкой без рабочего стола (закрытые «Параметры» Windows) — нет
    DWORD cloaked = 0;
    if (SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &cloaked, sizeof(cloaked))) && cloaked != 0 &&
        (cloaked != DWM_CLOAKED_SHELL || !onSomeDesktop(hwnd)))
        return false;
    wchar_t cls[64] = {};
    GetClassNameW(hwnd, cls, (int)std::size(cls));
    static const wchar_t* kSkip[] = {L"Progman", L"WorkerW", L"Shell_TrayWnd", L"Shell_SecondaryTrayWnd",
                                     L"Windows.UI.Core.CoreWindow"};
    for (auto s : kSkip)
        if (wcscmp(cls, s) == 0) return false;
    return true;
}

bool WindowTracker::isInvisible(HWND hwnd) {
    if (!(GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_LAYERED)) return false;
    BYTE alpha = 255;
    DWORD flags = 0;
    return GetLayeredWindowAttributes(hwnd, nullptr, &alpha, &flags) && (flags & LWA_ALPHA) && alpha == 0;
}

bool WindowTracker::start(HWND messageWindow) {
    msgWnd_ = messageWindow;
    g_tracker = this;
    shellHookMsg_ = RegisterWindowMessageW(L"SHELLHOOK");
    if (!RegisterShellHookWindow(messageWindow)) TLOG("tracker: RegisterShellHookWindow failed");

    auto hook = [&](DWORD from, DWORD to, DWORD own = WINEVENT_SKIPOWNPROCESS) {
        HWINEVENTHOOK h = SetWinEventHook(from, to, nullptr, winEventProc, 0, 0, WINEVENT_OUTOFCONTEXT | own);
        if (h) hooks_.push_back(h);
    };
    hook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND);
    // Сворачивание — и своих окон (окна Finder, самопроверка): «Джинн» подготовленного окна начинается по этому событию
    hook(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, 0);
    hook(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED);
    hook(EVENT_OBJECT_HIDE, EVENT_OBJECT_HIDE);
    hook(EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND);
    // [M] Окна двигает не только мышь: система (подгонка под рабочую область, разворачивание, прилипание к краю,
    // перенос между мониторами) и сами программы. Без этого события стекло показывало окно на старом месте.
    // Оно приходит и на каждый сдвиг курсора и каретки — их отсекает первая проверка в winEventProc (не OBJID_WINDOW),
    // дочерние окна — поиск по списку окон верхнего уровня
    hook(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE);
    foreground_ = GetForegroundWindow();
    rescan();
    return true;
}

void WindowTracker::stop() {
    for (auto h : hooks_) UnhookWinEvent(h);
    hooks_.clear();
    if (msgWnd_) DeregisterShellHookWindow(msgWnd_);
    g_tracker = nullptr;
}

void CALLBACK WindowTracker::winEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD) {
    if (!g_tracker || idObject != OBJID_WINDOW || idChild != CHILDID_SELF || !hwnd) return;
    if (g_tracker->labWatch) {
        LARGE_INTEGER q{};
        QueryPerformanceCounter(&q);
        if (event == EVENT_OBJECT_LOCATIONCHANGE && hwnd == g_tracker->labWatch && IsIconic(hwnd) && !g_tracker->labIconicMoveQpc)
            g_tracker->labIconicMoveQpc = q.QuadPart;
        if (event == EVENT_SYSTEM_FOREGROUND && hwnd != g_tracker->labWatch && !g_tracker->labForegroundQpc) g_tracker->labForegroundQpc = q.QuadPart;
    }
    switch (event) {
    case EVENT_SYSTEM_FOREGROUND:
        // Не вызываем обработчики отсюда: такие обратные вызовы приходят и посреди ожидания COM/системы
        // (поток прокачивает сообщения) — обработаем по очереди, из цикла сообщений
        g_tracker->foreground_ = hwnd;
        if (!g_tracker->foregroundPending_) {
            g_tracker->foregroundPending_ = true;
            PostMessageW(g_tracker->msgWnd_, WM_APP_WINEVENT, kForeground, 0);
        }
        break;
    case EVENT_OBJECT_HIDE:
        if (g_tracker->onHidden && g_tracker->identityCache_.count(hwnd))
            PostMessageW(g_tracker->msgWnd_,WM_APP_WINEVENT,kHidden,reinterpret_cast<LPARAM>(hwnd));
        break;
    case EVENT_SYSTEM_MINIMIZESTART:
        if (g_tracker->onMinimizeStart) {
            LARGE_INTEGER q{};
            QueryPerformanceCounter(&q);
            g_tracker->lastMinimizeEventQpc = q.QuadPart;
            g_tracker->minimizeStarts_.push_back(hwnd);
            PostMessageW(g_tracker->msgWnd_, WM_APP_WINEVENT, kMinimizeStart, 0);
        }
        g_tracker->scheduleRescan();
        break;
    case EVENT_SYSTEM_MINIMIZEEND:
    case EVENT_OBJECT_CLOAKED:
    case EVENT_OBJECT_UNCLOAKED:
        g_tracker->scheduleRescan();
        break;
    case EVENT_OBJECT_LOCATIONCHANGE:
        if (g_tracker->onMoved && !g_tracker->movedPending_ && g_tracker->identityCache_.count(hwnd)) {
            g_tracker->movedPending_ = true;
            PostMessageW(g_tracker->msgWnd_, WM_APP_WINEVENT, kMoved, 0);
        }
        break;
    case EVENT_SYSTEM_MOVESIZESTART:
        g_tracker->moving_ = hwnd;
        if (!g_tracker->moveStartPending_) {
            g_tracker->moveStartPending_ = true;
            PostMessageW(g_tracker->msgWnd_, WM_APP_WINEVENT, kMoveStart, 0);
        }
        break;
    case EVENT_SYSTEM_MOVESIZEEND:
        if (g_tracker->moving_ == hwnd) g_tracker->moving_ = nullptr;
        if (g_tracker->onMoved && g_tracker->identityCache_.count(hwnd) && !g_tracker->movedPending_) {
            g_tracker->movedPending_ = true;
            PostMessageW(g_tracker->msgWnd_, WM_APP_WINEVENT, kMoved, 0);
        }
        break;
    }
}

void WindowTracker::scheduleRescan() {
    if (rescanPending_) return;
    rescanPending_ = true;
    PostMessageW(msgWnd_, WM_APP_WINEVENT, kRescan, 0);
}

// [M] Сворачивания — раньше остальных событий окон: при сворачивании Windows сообщает и о новом активном окне, и его
// обработка (меню программы, слои стекла) шла первой, а окно, свёрнутое без предупреждения, в это время уже исчезло без
// своей картинки — мигание в кадр-два (--genie-lab, запись экрана 240 Гц)
void WindowTracker::flushMinimizeStarts() {
    while (!minimizeStarts_.empty()) {
        const HWND h = minimizeStarts_.front();
        minimizeStarts_.erase(minimizeStarts_.begin());
        if (onMinimizeStart) onMinimizeStart(h);
    }
}

bool WindowTracker::handleMessage(UINT msg, WPARAM wp, LPARAM lp, LRESULT& result) {
    result = 0;
    if (!minimizeStarts_.empty() && (msg == WM_APP_WINEVENT || (shellHookMsg_ && msg == shellHookMsg_))) flushMinimizeStarts();
    if (msg == WM_APP_WINEVENT && wp == kRescan) {
        rescanPending_ = false;
        rescan();
        return true;
    }
    if (msg == WM_APP_WINEVENT && wp == kHidden) {
        if (onHidden && GetTickCount() - (DWORD)GetMessageTime() < 120) onHidden(reinterpret_cast<HWND>(lp));
        return true;
    }
    if (msg == WM_APP_WINEVENT && wp == kMoved) {
        movedPending_ = false;
        if (onMoved) onMoved();
        return true;
    }
    if (msg == WM_APP_WINEVENT && wp == kMoveStart) {
        moveStartPending_ = false;
        if (onMoveStart && moving_) onMoveStart(moving_);
        return true;
    }
    if (msg == WM_APP_WINEVENT && wp == kMinimizeStart) return true; // уже разобрано выше (flushMinimizeStarts)
    if (msg == WM_APP_WINEVENT && wp == kForeground) {
        foregroundPending_ = false;
        if (onForeground) onForeground(foreground_);
        return true;
    }
    if (shellHookMsg_ && msg == shellHookMsg_) {
        HWND hwnd = reinterpret_cast<HWND>(lp);
        switch (wp & 0x7FFF) {
        case HSHELL_LANGUAGE:
            if (onLanguage) onLanguage();
            break;
        case HSHELL_WINDOWDESTROYED:
            if (onHidden && GetTickCount() - (DWORD)GetMessageTime() < 120 && identityCache_.count(hwnd)) onHidden(hwnd);
            identityCache_.erase(hwnd);
            createdOrder_.erase(hwnd);
            scheduleRescan();
            break;
        case HSHELL_WINDOWCREATED:
        case HSHELL_WINDOWREPLACED:
            scheduleRescan();
            break;
        case HSHELL_REDRAW:
            // HSHELL_FLASH = HSHELL_REDRAW | HSHELL_HIGHBIT
            if ((wp & HSHELL_HIGHBIT) && onFlash) onFlash(hwnd);
            break;
        case HSHELL_WINDOWACTIVATED:
            foreground_ = hwnd;
            if (onForeground) onForeground(hwnd);
            scheduleRescan(); // порядок окон (z-order) нужен тем, кто рисует фон под панелями
            break;
        case HSHELL_GETMINRECT: {
            auto* info = reinterpret_cast<SHELLHOOKINFO*>(lp);
            RECT rc{};
            if (info && onMinRect && onMinRect(info->hwnd, rc)) {
                info->rc = rc;
                result = TRUE; // прямоугольник задан
            }
            break;
        }
        }
        return true;
    }
    return false;
}

void WindowTracker::rescan() {
    if (inRescan_) {
        rescanAgain_ = true; // повторный вход (сообщение пришло, пока обработчики ждали систему)
        return;
    }
    inRescan_ = true;
    for (int pass = 0; pass < 4; ++pass) {
        rescanAgain_ = false;
        rescanOnce();
        if (!rescanAgain_) break;
    }
    inRescan_ = false;
}

void WindowTracker::rescanOnce() {
    std::erase_if(excluded_, [](HWND h) {
        DWORD pid = 0;
        return !GetWindowThreadProcessId(h, &pid) || pid != GetCurrentProcessId();
    });
    std::vector<HWND> found;
    EnumWindows([](HWND hwnd, LPARAM lp) -> BOOL {
        reinterpret_cast<std::vector<HWND>*>(lp)->push_back(hwnd);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&found));

    std::vector<TrackedWindow> next;
    std::unordered_map<HWND, WindowOwner> cache;
    for (HWND h : found) {
        if (excluded_.count(h) || !isTaskbarWindow(h)) continue;
        TrackedWindow w;
        w.hwnd = h;
        auto it = identityCache_.find(h);
        w.ownerTid=GetWindowThreadProcessId(h,&w.ownerPid);
        if(!w.ownerTid || !w.ownerPid) continue;
        const bool same=it!=identityCache_.end() && it->second.pid==w.ownerPid && it->second.tid==w.ownerTid;
        if(!same) createdOrder_.erase(h);
        w.app = same ? it->second.app : identifyWindow(h);
        if (w.app.empty()) continue;
        // Служебные окна оболочки Windows — не приложения
        {
            static const wchar_t* kShellHosts[] = {L"textinputhost.exe", L"shellexperiencehost.exe", L"startmenuexperiencehost.exe",
                                                   L"searchhost.exe", L"lockapp.exe", L"searchapp.exe"};
            size_t slash = w.app.exePath.find_last_of(L'\\');
            std::wstring file = slash == std::wstring::npos ? w.app.exePath : w.app.exePath.substr(slash + 1);
            bool host = false;
            for (auto s : kShellHosts)
                if (file == s) host = true;
            if (host) continue;
        }
        // Рамка UWP, чьё приложение не удалось определить, — не показываем «Application Frame Host»
        if (w.app.aumid.empty() && w.app.exePath.size() >= 23 &&
            w.app.exePath.compare(w.app.exePath.size() - 23, 23, L"applicationframehost.exe") == 0)
            continue;
        w.minimized = IsIconic(h) != FALSE;
        DWORD current=0;
        if(GetWindowThreadProcessId(h,&current)!=w.ownerTid || current!=w.ownerPid) continue;
        cache[h] = {w.ownerPid,w.ownerTid,w.app};
        next.push_back(std::move(w));
    }
    identityCache_ = std::move(cache);
    // Новые окна — с номерами больше прежних; найденные разом (первый обход) — снизу вверх по порядку окон
    std::unordered_map<HWND, uint64_t> order;
    for (auto it = next.rbegin(); it != next.rend(); ++it) {
        auto known = createdOrder_.find(it->hwnd);
        it->created = known != createdOrder_.end() ? known->second : ++createdCounter_;
        order[it->hwnd] = it->created;
    }
    createdOrder_ = std::move(order);

    bool changed = next.size() != windows_.size();
    for (size_t i = 0; !changed && i < next.size(); ++i)
        changed = next[i].hwnd != windows_[i].hwnd || next[i].created != windows_[i].created ||
                  next[i].minimized != windows_[i].minimized;
    windows_ = std::move(next);
    if (changed && onChanged) onChanged();
}

uint64_t WindowTracker::createdOrder(HWND hwnd) const {
    if(!createdOrder_.contains(hwnd)) return 0;
    for (const auto& w : windows_)
        if (w.hwnd == hwnd) {
            DWORD pid=0;
            return GetWindowThreadProcessId(hwnd,&pid)==w.ownerTid && pid==w.ownerPid ? w.created : 0;
        }
    return 0;
}

std::wstring WindowTracker::foregroundAppKey() const {
    for (auto& w : windows_)
        if (w.hwnd == foreground_) return w.app.key();
    return {};
}

} // namespace tahoe
