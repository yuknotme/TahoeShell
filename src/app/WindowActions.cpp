// «Рабочий стол и Dock» Системных настроек — то, что делает оболочка: активные углы, двойное нажатие на строку
// заголовка окна, нажатие на обои. События приходят из потока хуков мыши (platform/InputHooks)
#include "app/App.h"
#include "core/Log.h"
#include "platform/DesktopShell.h"
#include "platform/InputHooks.h"

namespace tahoe {

namespace {

// Сочетание клавиш «как от человека»: клавиши по порядку нажимаются, потом отпускаются в обратном порядке
void pressKeys(std::initializer_list<WORD> keys) {
    std::vector<INPUT> in;
    for (WORD k : keys) {
        INPUT i{};
        i.type = INPUT_KEYBOARD;
        i.ki.wVk = k;
        in.push_back(i);
    }
    for (auto it = std::rbegin(keys); it != std::rend(keys); ++it) {
        INPUT i{};
        i.type = INPUT_KEYBOARD;
        i.ki.wVk = *it;
        i.ki.dwFlags = KEYEVENTF_KEYUP;
        in.push_back(i);
    }
    SendInput((UINT)in.size(), in.data(), sizeof(INPUT));
}

// Рамка окна без невидимых полей Windows 10/11 (то, что видно на экране)
RECT visibleRect(HWND w) {
    RECT r{};
    if (FAILED(DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) GetWindowRect(w, &r);
    return r;
}

} // namespace

void App::applyWindowPrefs() {
    const Theme& t = cfg_.theme();
    unsigned mask = 0;
    for (size_t i = 0; i < t.hotCorners.size(); ++i)
        if (!t.hotCorners[i].empty()) mask |= 1u << i;
    InputHooks::get().setHotCorners(mask);
    InputHooks::get().setTitleDoubleClick(t.titleDoubleClick != "zoom"); // «Увеличить окно» — Windows делает это сама
    InputHooks::get().setWallpaperClick(t.revealDesktopOnClick);
    // «Джинн»: кнопка «Свернуть» и Win+↓ — анимацию Windows выключить до сворачивания (prepareMinimize)
    InputHooks::get().setMinimizeWatch(cfg_.motion().dock.genie.enabled && !t.dock.minimizeIntoAppIcon);
    dock_.armMinimize(GetForegroundWindow()); // «Джинн» включили или выключили — и у активного окна анимации Windows
    // Сочетания Mission Control: клавиши и кнопки мыши из настроек
    std::vector<InputHooks::Shortcut> list;
    for (size_t i = 0; i < t.missionShortcuts.size(); ++i) {
        const auto& ms = t.missionShortcuts[i];
        const int action = (int)i + 1;
        if (!ms.key.empty()) {
            InputHooks::Shortcut s;
            s.action = action;
            const std::string& k = ms.key;
            static const std::pair<const char*, DWORD> mods[] = {{"lshift", VK_LSHIFT}, {"rshift", VK_RSHIFT}, {"lctrl", VK_LCONTROL},
                                                                 {"rctrl", VK_RCONTROL}, {"lalt", VK_LMENU},   {"ralt", VK_RMENU},
                                                                 {"lwin", VK_LWIN},     {"rwin", VK_RWIN}};
            for (const auto& [name, vk] : mods)
                if (k == name) s.vk = vk, s.modifierOnly = true;
            if (k == "ctrl+up") s.vk = VK_UP, s.ctrl = true;
            else if (k == "ctrl+down") s.vk = VK_DOWN, s.ctrl = true;
            else if (k.size() >= 2 && k[0] == 'f') {
                const int n = atoi(k.c_str() + 1);
                if (n >= 1 && n <= 24) s.vk = (DWORD)(VK_F1 + n - 1);
            }
            if (s.vk) list.push_back(s);
        }
        if (!ms.mouse.empty()) {
            InputHooks::Shortcut s;
            s.action = action;
            s.mouse = ms.mouse == "right" ? 1 : ms.mouse == "middle" ? 2 : ms.mouse == "x1" ? 3 : ms.mouse == "x2" ? 4 : 0;
            if (s.mouse) list.push_back(s);
        }
    }
    InputHooks::get().setShortcuts(std::move(list));
}

void App::missionShortcut(int action) {
    if (!opts_.selfTestDir.empty()) {
        shortcutLog_ += std::to_string(action);
        return;
    }
    TLOG("mission shortcut: %d", action);
    if (action == 1) pressKeys({VK_LWIN, VK_TAB});      // Mission Control → Представление задач
    else if (action == 3) pressKeys({VK_LWIN, 'D'});    // Показать рабочий стол (повторно — вернуть окна)
}

void App::hotCorner(int corner, bool enter) {
    const auto& corners = cfg_.theme().hotCorners;
    if (corner < 0 || corner >= (int)corners.size()) return;
    const std::string& a = corners[(size_t)corner];
    // «Отключить заставку»: пока курсор в углу, заставка и сон экрана не начнутся
    if (a == "noScreensaver") {
        SetThreadExecutionState(enter ? ES_CONTINUOUS | ES_DISPLAY_REQUIRED : ES_CONTINUOUS);
        return;
    }
    if (!opts_.selfTestDir.empty()) {
        // Самопроверка: действие записываем, а не выполняем (Представление задач, Win+D посреди проверки)
        if (!a.empty()) hotCornerLog_ += a + (enter ? "+" : "-");
        return;
    }
    if (!enter || a.empty()) return;
    TLOG("hotcorner: %d %s", corner, a.c_str());
    if (a == "missionControl") pressKeys({VK_LWIN, VK_TAB});        // Представление задач
    else if (a == "desktop") pressKeys({VK_LWIN, 'D'});             // показать рабочий стол (повторно — вернуть окна)
    else if (a == "notifications") pressKeys({VK_LWIN, 'N'});       // центр уведомлений
    else if (a == "apps") showSpotlightApps();                      // как у Mac Tahoe: «Приложения» — программы в Spotlight
    else if (a == "screensaver") DefWindowProcW(wnd_, WM_SYSCOMMAND, SC_SCREENSAVE, 0);
    else if (a == "displaySleep") DefWindowProcW(wnd_, WM_SYSCOMMAND, SC_MONITORPOWER, 2);
    else if (a == "lock") LockWorkStation();
}

bool App::prepareMinimize(HWND w, DWORD timeoutMs) {
    HWND root = w ? GetAncestor(w, GA_ROOT) : nullptr;
    // Только окна, которые сворачиваются (с кнопкой «Свернуть»): не рабочий стол, не панели
    if (!root || !(GetWindowLongPtrW(root, GWL_STYLE) & WS_MINIMIZEBOX)) return false;
    if (!dock_.prepareMinimize(root, timeoutMs)) return false;
    SetTimer(wnd_, kTimerGenie, timeoutMs + 20, nullptr);
    return true;
}

void App::minimizeSoon(WPARAM kind, LPARAM point) {
    if (kind == 1) {
        // Win+↓: развёрнутое окно Windows вернёт к обычному размеру, а не свернёт; сворачивает Проводник почти сразу —
        // бывает, что раньше, чем мы успели (тогда окно свернётся с растворением Windows)
        HWND fg = GetForegroundWindow();
        TLOG("minimize soon: Win+Down, foreground %p%s", (void*)fg, fg && IsIconic(fg) ? " (already minimized)" : "");
        if (fg && !IsZoomed(fg)) prepareMinimize(fg, 400);
        return;
    }
    if (kind == 2) {
        // Кнопку отпустили: окно сворачивается сейчас или не свернётся вовсе (отпустили мимо) — картинку не держать
        dock_.extendMinimizePrepare(250);
        SetTimer(wnd_, kTimerGenie, 270, nullptr);
        if (dock_.armSuspended()) dock_.suspendArm(GetForegroundWindow(), 700); // кнопка «Развернуть»: Windows анимирует сейчас
        return;
    }
    if (kind == 3) {
        // Двойное нажатие по активному окну или Win+↑ ← →: развернёт или прилепит Windows, со своей анимацией
        dock_.suspendArm(reinterpret_cast<HWND>(point), 700);
        return;
    }
    // Нажатие у правого верхнего угла окна: кнопка ли это «Свернуть» — спрашиваем само окно (так узнаются и кнопки,
    // нарисованные программой: браузеры). Окно свернётся, когда кнопку отпустят; пока держат — ждём (не дольше 5 с)
    const POINT p{GET_X_LPARAM(point), GET_Y_LPARAM(point)};
    HWND w = WindowFromPoint(p);
    HWND root = w ? GetAncestor(w, GA_ROOT) : nullptr;
    DWORD_PTR hit = HTNOWHERE;
    if (!root || !SendMessageTimeoutW(root, WM_NCHITTEST, 0, MAKELPARAM((SHORT)p.x, (SHORT)p.y), SMTO_ABORTIFHUNG, 50, &hit)) return;
    if (hit == HTMINBUTTON) prepareMinimize(root, 5000);
    // «Развернуть»: окно развернёт (или вернёт размер) Windows, когда кнопку отпустят, — со своей анимацией
    else if (hit == HTMAXBUTTON) dock_.suspendArm(root, 5000);
}

void App::titleDoubleClick(HWND w) {
    if (!IsWindow(w)) return;
    const std::string& a = cfg_.theme().titleDoubleClick;
    TLOG("title double-click: %s", a.c_str());
    if (a == "minimize") {
        prepareMinimize(w, 600);
        PostMessageW(w, WM_SYSCOMMAND, SC_MINIMIZE, 0); // как кнопка «Свернуть»: окно уходит в Dock (джинн)
    } else if (a == "zoom") {
        PostMessageW(w, WM_SYSCOMMAND, IsZoomed(w) ? SC_RESTORE : SC_MAXIMIZE, 0);
    } else if (a == "fill") {
        // «Заполнить экран» [M]: окно занимает всё место между строкой меню и Dock, но остаётся обычным окном;
        // повторное нажатие возвращает прежние место и размер
        if (IsZoomed(w)) {
            PostMessageW(w, WM_SYSCOMMAND, SC_RESTORE, 0);
            return;
        }
        MONITORINFO mi{sizeof(mi)};
        if (!GetMonitorInfoW(MonitorFromWindow(w, MONITOR_DEFAULTTONEAREST), &mi)) return;
        RECT win{}, vis = visibleRect(w);
        GetWindowRect(w, &win);
        // Невидимые поля рамки (тень Windows) — за пределы рабочей области, чтобы видимый край лёг ровно по ней
        const RECT& work = mi.rcWork;
        const RECT target{work.left - (vis.left - win.left), work.top - (vis.top - win.top), work.right + (win.right - vis.right),
                          work.bottom + (win.bottom - vis.bottom)};
        auto it = filled_.find(w);
        const bool isFilled = std::abs(vis.left - work.left) <= 2 && std::abs(vis.top - work.top) <= 2 && std::abs(vis.right - work.right) <= 2 &&
                              std::abs(vis.bottom - work.bottom) <= 2;
        if (isFilled && it != filled_.end()) {
            const RECT prev = it->second;
            filled_.erase(it);
            SetWindowPos(w, nullptr, prev.left, prev.top, prev.right - prev.left, prev.bottom - prev.top, SWP_NOZORDER | SWP_NOACTIVATE);
        } else {
            filled_[w] = win;
            SetWindowPos(w, nullptr, target.left, target.top, target.right - target.left, target.bottom - target.top, SWP_NOZORDER | SWP_NOACTIVATE);
        }
        for (auto f = filled_.begin(); f != filled_.end();) f = IsWindow(f->first) ? std::next(f) : filled_.erase(f);
    }
    // "none" — ничего: второе нажатие окну не досталось
}

void App::wallpaperClick(POINT pt) {
    // Щелчок по значку — не по обоям: решает поток рабочего стола (значок под точкой)
    desktopMenu_.iconAt(pt, [this](bool icon) {
        if (!opts_.selfTestDir.empty()) {
            wallpaperLog_ += icon ? "icon" : "click";
            return;
        }
        if (icon) return;
        bool anyWindow = false;
        for (const TrackedWindow& w : tracker_.windows())
            if (!w.minimized && IsWindowVisible(w.hwnd) && !IsIconic(w.hwnd)) {
                anyWindow = true;
                break;
            }
        // [M] Есть окна — они уходят, открывая рабочий стол; уже открыт нами — следующий щелчок возвращает их.
        // Windows делает это сочетанием Win+D (то же «Показать рабочий стол» и обратно)
        if (anyWindow || desktopRevealed_) {
            desktopRevealed_ = anyWindow;
            TLOG("wallpaper click: %s", anyWindow ? "reveal desktop" : "bring windows back");
            pressKeys({VK_LWIN, 'D'});
        }
    });
}

} // namespace tahoe
