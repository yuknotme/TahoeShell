// «Рабочий стол и Dock» Системных настроек — то, что делает оболочка: активные углы, двойное нажатие на строку
// заголовка окна, нажатие на обои. События приходят из потока хуков мыши (platform/InputHooks)
#include "app/App.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "core/Version.h"
#include "HookProtocol.h"
#include "platform/DesktopShell.h"
#include "platform/InputHooks.h"
#include "platform/Launcher.h"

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
    InputHooks::get().setMinimizeWatch(cfg_.motion().dock.genie.enabled);
    armActive(GetForegroundWindow()); // «Джинн» включили или выключили — и у активного окна анимации Windows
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
    if (action == 1) toggleMission();
    else if (action == 2) showFrontAppWindows();        // Окна приложения (повторно — закрыть)
    else if (action == 3) showDesktop('D');             // Показать рабочий стол (повторно — вернуть окна)
}

void App::desktopKey(overview::Button action) {
    using B=overview::Button;
    if(!systemTouchAllowed() || sessionLocked_ || quitting_ || !ready_) return;
    if(action==B::Previous) pressKeys({VK_LWIN,VK_CONTROL,VK_LEFT});
    else if(action==B::Next) pressKeys({VK_LWIN,VK_CONTROL,VK_RIGHT});
    else if(action==B::NewDesktop) pressKeys({VK_LWIN,VK_CONTROL,'D'});
    else if(action==B::Desktop) pressKeys({VK_LWIN,VK_TAB});
}

void App::showAppWindows(Dock& dock, const std::vector<HWND>& windows) {
    if(mission_.isOpen()) mission_.reset();
    if (expose_.isOpen()) {
        expose_.cancel();
        return;
    }
    menus_.closeAll(false);
    if (cc_.isOpen()) cc_.hide(false);
    if (stack_.isOpen()) stack_.hide(true);
    if (preview_.isOpen()) preview_.hide(false);
    if (trayPopup_.isOpen()) trayPopup_.hide();
    // Свёрнутые — в порядке их миниатюр в Dock; свёрнутые мимо Dock (без миниатюры) — за ними
    std::vector<HWND> minimized;
    for (HWND w : dock.minimizedWindows())
        if (std::find(windows.begin(), windows.end(), w) != windows.end()) minimized.push_back(w);
    for (HWND w : windows)
        if (IsIconic(w) && std::find(minimized.begin(), minimized.end(), w) == minimized.end()) minimized.push_back(w);
    if (!expose_.open(windows, minimized, dock.monitor(), dock.platterScreenRect(), dock.visualWindow(), dock.hitWindow())) return;
    tracker_.excludeWindow(expose_.window());
}

void App::showFrontAppWindows() {
    if (expose_.isOpen()) {
        expose_.cancel();
        return;
    }
    HWND fg = GetForegroundWindow();
    Dock& dock = dockFor(fg);
    std::vector<HWND> windows = dock.appWindowsOf(fg);
    if (windows.empty()) return; // рабочий стол, наши окна — у Mac тоже ничего (у Finder без окон)
    // Монитор — тот, где курсор (Dock там, если он на каждом мониторе)
    POINT c{};
    GetCursorPos(&c);
    Dock& here = dockOn(MonitorFromPoint(c, MONITOR_DEFAULTTOPRIMARY));
    showAppWindows(&here == &dock ? dock : here, windows);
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
    if (a == "missionControl") toggleMission();
    else if (a == "desktop") showDesktop('D');                     // показать рабочий стол (повторно — вернуть окна)
    else if (a == "appWindows") showFrontAppWindows();             // окна активной программы (повторно — закрыть)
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
    if (!dockFor(root).prepareMinimize(root, timeoutMs)) return false;
    SetTimer(wnd_, kTimerGenie, timeoutMs + 20, nullptr);
    untopForGenie(root);
    return true;
}

// [M] Свернули окно — Windows делает активным следующее; окно «поверх всех» (у пользователя — Claude) при этом встаёт
// наверх своего слоя, над картинкой «Джинна», и закрывало её на кадр-другой (--genie-lab: кадр +17 мс — окно Claude
// поверх воронки; Dock возвращал её наверх только по событию о смене активного окна). Окно сворачивается после
// подготовки — до этого чужие окна «поверх всех», которые заходят на монитор окна, — в обычный слой: активное встанет под
// картинку. Вернуть — когда «Джинн» доиграл (retop); упавшая оболочка оставила бы их в обычном слое — не страшно
void App::untopForGenie(HWND minimizing) {
    const HMONITOR mon = MonitorFromWindow(minimizing, MONITOR_DEFAULTTONEAREST);
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi)) return;
    const DWORD self = GetCurrentProcessId();
    std::vector<HWND> list;
    for (HWND h = GetTopWindow(nullptr); h; h = GetWindow(h, GW_HWNDNEXT)) {
        const LONG ex = GetWindowLongW(h, GWL_EXSTYLE);
        if (!(ex & WS_EX_TOPMOST)) break; // слой «поверх всех» — в начале порядка окон
        if (h == minimizing || !IsWindowVisible(h) || IsIconic(h) || (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_TRANSPARENT))) continue;
        DWORD pid = 0;
        GetWindowThreadProcessId(h, &pid);
        RECT r{}, x{};
        BOOL cloaked = FALSE;
        DwmGetWindowAttribute(h, DWMWA_CLOAKED, &cloaked, sizeof(cloaked));
        if (pid == self || cloaked || IsHungAppWindow(h) || !GetWindowRect(h, &r) || !IntersectRect(&x, &r, &mi.rcMonitor)) continue;
        if (std::find(untopped_.begin(), untopped_.end(), h) == untopped_.end()) list.push_back(h);
    }
    for (HWND h : list) {
        if (!SetWindowPos(h, HWND_NOTOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER)) continue;
        untopped_.push_back(h);
        TLOG("genie: always-on-top window %p goes to the normal layer while the genie plays", (void*)h);
    }
    if (!untopped_.empty()) SetTimer(wnd_, kTimerRetop, (UINT)(cfg_.motion().dock.genie.duration * 1000) + 300, nullptr);
}

void App::retop(bool now) {
    bool busy = false;
    forDocks([&busy](Dock& d) { busy |= d.genieActive() || d.minimizeWaiting(); });
    if (busy && !now) return; // «Джинн» ещё идёт — будильник придёт снова
    KillTimer(wnd_, kTimerRetop);
    // Сразу (не асинхронно): следом Dock встаёт над ними — иначе окно вернулось бы наверх уже после него
    for (HWND h : untopped_)
        if (IsWindow(h) && !IsHungAppWindow(h)) SetWindowPos(h, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    untopped_.clear();
    // Вернулись наверх слоя — Dock и строка меню снова над ними
    forDocks([](Dock& d) { d.keepOnTop(); });
    for (auto& b : bars_) keepTopmost(b->window());
}

// Окно вот-вот свернут — крючок TahoeHook.dll в его программе ждёт ответа (hook/MinimizeHook.cpp), окно ещё на экране.
// Картинку окна — на его место сейчас (как по нажатию «Свернуть»): Dock::prepareMinimize дожидается композитора, и окно
// исчезает уже под ней; «Джинн» продолжится из неё (onMinimizeStart → launch). Картинки нет (нет кадра окна, «Джинн»
// занят другим окном — Win+D сворачивает все сразу, Dock спрятан) — пусть уводит Windows своей анимацией: мигания нет и так.
// foreign — окно сворачивает другой процесс (Проводник: Win+D, Win+M, «Свернуть все»): его анимации крючок вовремя не
// выключит — картинка только окну, у которого они уже выключены (активное, Dock::armMinimize), остальных уводит Windows
LRESULT App::onMinimizing(HWND w, bool foreign) {
    constexpr DWORD kWaitMs = 600; // картинка ждёт сворачивания (обычно — миллисекунды: окно сворачивается следом)
    // Не окно программы (панель инструментов, служебное) — в Dock ему не уходить: как без крючка
    if (!w || !IsWindow(w) || IsIconic(w) || !WindowTracker::isTaskbarWindow(w)) return tahoehook::kLeave;
    bool hidden = false;
    forDocks([&hidden, w](Dock& d) { hidden |= d.isHidden(w); });
    if (hidden) return tahoehook::kLeave; // «Скрыть»: исчезает сразу (у Mac так же), анимации у окна уже выключены
    Dock& d = dockFor(w);
    if (d.minimizeWaiting() == w) return tahoehook::kPictureUp; // уже ждёт: кнопка «Свернуть», Win+↓, своя команда
    if (foreign && !d.transitionsOff(w)) {
        TLOG("minimize gate: %p minimized by another process - Windows animates", (void*)w);
        return tahoehook::kLeave;
    }
    const bool ok = !d.genieBusy(w) && prepareMinimize(w, kWaitMs);
    if (ok) ++gatePictures_;
    TLOG("minimize gate: %p%s - %s", (void*)w, foreign ? " (by another process)" : "",
         ok ? "picture up" : d.genieBusy(w) ? "genie busy, Windows animates" : "Windows animates");
    return ok ? tahoehook::kPictureUp : tahoehook::kLetWindowsAnimate;
}

void App::publishMotion(CloseResult result) {
    if (!wnd_ || quitting_) return;
    const auto& m=cfg_.motion().windowTransition;
    if (result==CloseResult::Ready)
        gate_.setResizeAnimation(m.enabled && motion::sizing(m.resizeStyle)!=motion::Resize::System && windowMotionAllowed(m.respectWindows));
    if (!m.enabled) result=CloseResult::Disabled;
    else if (!windowMotionAllowed(m.respectWindows)) result=CloseResult::Reduced;
    else if (result!=CloseResult::Ready) ++motionCount_;
    const MotionStatus status{(unsigned)version::number(),closeStyle(m.closeStyle),result,motionCount_};
    SetPropW(wnd_,MotionStatus::name,reinterpret_cast<HANDLE>(status.encode()));
}

LRESULT App::onWindowTransition(HWND w, LPARAM what) {
    if (!ready_ || quitting_ || sessionLocked_ || displayUpdating_) return tahoehook::kTransitionLeave;
    if (mission_.isOpen()) return tahoehook::kTransitionLeave;
    if (what==tahoehook::kMaximizing || what==tahoehook::kRestoring) {
        if (memory_.constrained() || expose_.isOpen() || dockFor(w).genieActive()) return tahoehook::kTransitionLeave;
        return transition_.resizing(w,what==tahoehook::kMaximizing);
    }
    if (what!=tahoehook::kOpening && what!=tahoehook::kClosing) return tahoehook::kTransitionLeave;
    const LRESULT reply = what == tahoehook::kOpening ? transition_.opening(w) : transition_.closing(w);
    TLOG("window transition: %p %s - %lld (style=%s enabled=%d system=%d)", (void*)w, what == tahoehook::kOpening ? "opening" : "closing",
         (long long)reply, cfg_.motion().windowTransition.closeStyle.c_str(), cfg_.motion().windowTransition.enabled, windowMotionAllowed());
    if (what == tahoehook::kOpening) return reply;
    // Подкладка лежит под окном (нажали свой крестик программы): окно гаснет — она не должна проступить
    if (reply > tahoehook::kTransitionNone || transition_.usesStill(w)) forDocks([](Dock& d) { d.endUnderlay(); });
    return reply;
}

// «Показать рабочий стол» (Win+D) и «Свернуть все» (Win+M) делает Проводник — окна он сворачивает из своего потока, мимо
// крючка сворачивания. Поэтому сначала картинка активного окна — на его место (у него анимации Windows выключены — оно
// исчезло бы раньше картинки), потом сочетание — Проводнику. Остальные окна Windows уводит своей анимацией. Окна уже
// спрятаны (повторный Win+D их возвращает) — активное тогда рабочий стол, готовить нечего
void App::showDesktop(WORD key) {
    HWND fg = GetForegroundWindow();
    if (HWND root = fg ? GetAncestor(fg, GA_ROOTOWNER) : nullptr) fg = root;
    if (fg && !IsIconic(fg) && WindowTracker::isTaskbarWindow(fg) && dockFor(fg).minimizeWaiting() != fg) prepareMinimize(fg, 600);
    // Win ещё держат (сочетание из хука клавиатуры): в системе Win уже нажата — только сама буква. Подложенное полное
    // сочетание кончалось отпусканием Win, и для Windows (и для хука — GetAsyncKeyState) клавиша становилась отпущенной,
    // хотя её держат: второе D, не отпуская Win (вернуть окна), уходило окну простой буквой. Угол экрана, сочетание
    // Mission Control — Win не нажата: полное сочетание, как раньше
    const bool winHeld = ((GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000) != 0;
    if (winHeld) pressKeys({key});
    else pressKeys({VK_LWIN, key});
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
        forDocks([](Dock& d) { d.extendMinimizePrepare(250); });
        SetTimer(wnd_, kTimerGenie, 270, nullptr);
        if (Dock& d = dockFor(GetForegroundWindow()); d.armSuspended()) d.suspendArm(GetForegroundWindow(), kWindowsAnimateMs); // «Развернуть»: Windows анимирует сейчас
        buttonPress_.releasedAt = GetTickCount64();
        // Окно было неактивным, и нажатие сделало его активным: картинки наготове тогда ещё не было — теперь может быть
        if (buttonPress_.client && buttonPress_.root && !IsIconic(buttonPress_.root)) dockFor(buttonPress_.root).underlayPress(buttonPress_.root);
        return;
    }
    if (kind == 4) {
        showDesktop((WORD)point); // Win+D, Win+M — придержал хук клавиатуры
        return;
    }
    if (kind == 3) {
        // Двойное нажатие по активному окну или Win+↑ ← →: развернёт или прилепит Windows, со своей анимацией
        dockFor(reinterpret_cast<HWND>(point)).suspendArm(reinterpret_cast<HWND>(point), kWindowsAnimateMs);
        return;
    }
    // Нажатие у правого верхнего угла окна: кнопка ли это «Свернуть» — спрашиваем само окно (так узнаются и кнопки,
    // нарисованные программой: браузеры). Окно свернётся, когда кнопку отпустят; пока держат — ждём (не дольше 5 с)
    const POINT p{GET_X_LPARAM(point), GET_Y_LPARAM(point)};
    HWND w = WindowFromPoint(p);
    HWND root = w ? GetAncestor(w, GA_ROOT) : nullptr;
    DWORD_PTR hit = HTNOWHERE;
    if (!root || !SendMessageTimeoutW(root, WM_NCHITTEST, 0, MAKELPARAM((SHORT)p.x, (SHORT)p.y), SMTO_ABORTIFHUNG, 50, &hit)) return;
    buttonPress_ = ButtonPress{root, p};
    if (FAILED(DwmGetWindowAttribute(root, DWMWA_EXTENDED_FRAME_BOUNDS, &buttonPress_.vis, sizeof(buttonPress_.vis))))
        GetWindowRect(root, &buttonPress_.vis);
    buttonPress_.dpi = std::max<UINT>(96, GetDpiForWindow(root));
    if (hit == HTMINBUTTON) prepareMinimize(root, 5000);
    // «Развернуть»: окно развернёт (или вернёт размер) Windows, когда кнопку отпустят, — со своей анимацией
    else if (hit == HTMAXBUTTON) dockFor(root).suspendArm(root, 5000);
    // Своя кнопка «Свернуть» программы — там, где её уже нажимали перед сворачиванием
    else if (matchMinimizeButton(buttonPress_) && prepareMinimize(root, 5000)) {
        buttonPress_.learned = true;
        TLOG("minimize soon: pressed the minimize button %ls draws itself", exeOf(root).c_str());
    }
    // Может быть кнопка «Свернуть», которую программа рисует сама и о которой мы ещё не знаем (Discord, Steam): картинка
    // окна — под ним. Не свернули — уберётся после отпускания (kTimerGenie), а не отпустили — через 5 с
    else if (hit == HTCLIENT) {
        buttonPress_.client = true;
        dockFor(root).underlayPress(root);
        SetTimer(wnd_, kTimerGenie, 5000, nullptr);
    }
}

std::wstring App::exeOf(HWND hwnd) {
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    std::wstring name;
    if (HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t path[MAX_PATH];
        DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(proc, 0, path, &n)) {
            name = path;
            if (size_t slash = name.find_last_of(L"\\/"); slash != std::wstring::npos) name = name.substr(slash + 1);
            for (auto& ch : name) ch = (wchar_t)towlower(ch);
        }
        CloseHandle(proc);
    }
    return name;
}

void App::loadMinimizeButtons() {
    if (minimizeButtonsLoaded_) return;
    minimizeButtonsLoaded_ = true;
    if (!opts_.selfTestDir.empty() || !opts_.genieLabDir.empty()) return; // проверки — с чистого листа и только в памяти
    bool ok = false;
    const std::string text = readFileUtf8(appDataDir() + L"\\minimize-buttons.json", &ok);
    if (!ok) return;
    const Json doc = Json::parse(text);
    for (const auto& [exe, spots] : doc.fields()) {
        std::vector<POINT>& list = minimizeButtons_[widen(exe)];
        for (const Json& p : spots.items()) list.push_back(POINT{(LONG)p[0].num(), (LONG)p[1].num()});
    }
}

void App::saveMinimizeButtons() {
    if (!opts_.selfTestDir.empty() || !opts_.genieLabDir.empty()) return;
    Json root = Json::object();
    for (const auto& [exe, spots] : minimizeButtons_) {
        if (spots.empty()) continue;
        Json list = Json::array();
        for (POINT p : spots) {
            Json pair = Json::array();
            pair.push((int)p.x);
            pair.push((int)p.y);
            list.push(std::move(pair));
        }
        root.set(narrow(exe), std::move(list));
    }
    writeFileUtf8(appDataDir() + L"\\minimize-buttons.json", root.dump(2));
}

// Точка нажатия — от правого верхнего угла окна, при 96 dpi (у развёрнутого и обычного окна кнопки там же)
static POINT buttonSpot(const RECT& vis, POINT pt, UINT dpi) {
    return POINT{MulDiv(vis.right - pt.x, 96, (int)dpi), MulDiv(pt.y - vis.top, 96, (int)dpi)};
}

bool App::matchMinimizeButton(const ButtonPress& press) {
    loadMinimizeButtons();
    auto it = minimizeButtons_.find(exeOf(press.root));
    if (it == minimizeButtons_.end()) return false;
    const POINT s = buttonSpot(press.vis, press.pt, press.dpi);
    // Кнопка — не точка: рядом с запомненным нажатием (кнопки заголовка — 28–46 px в ширину)
    for (POINT p : it->second)
        if (std::abs(p.x - s.x) <= 12 && std::abs(p.y - s.y) <= 10) return true;
    return false;
}

void App::learnMinimizeButton(HWND minimized) {
    const ButtonPress& press = buttonPress_;
    // Нажали у правого верхнего угла этого окна и отпустили только что — значит, это и была его кнопка «Свернуть»
    if (press.root != minimized || !press.releasedAt || GetTickCount64() - press.releasedAt > 600) return;
    loadMinimizeButtons();
    const std::wstring exe = exeOf(minimized);
    if (exe.empty()) return;
    std::vector<POINT>& spots = minimizeButtons_[exe];
    const POINT s = buttonSpot(press.vis, press.pt, press.dpi);
    minimizeButtonMisses_[exe] = 0;
    for (POINT p : spots)
        if (std::abs(p.x - s.x) <= 4 && std::abs(p.y - s.y) <= 4) return; // уже знаем
    if (spots.size() >= 8) spots.erase(spots.begin());
    spots.push_back(s);
    TLOG("minimize soon: %ls minimizes with its own button at %ld,%ld from the top right — remembered", exe.c_str(), s.x, s.y);
    saveMinimizeButtons();
}

void App::minimizeButtonMissed(HWND window) {
    // Подготовили по запомненной точке, а окно не свернулось: дважды подряд — точку забыть (кнопка у программы теперь
    // в другом месте)
    const std::wstring exe = exeOf(window);
    if (++minimizeButtonMisses_[exe] < 2) return;
    minimizeButtonMisses_[exe] = 0;
    auto it = minimizeButtons_.find(exe);
    if (it == minimizeButtons_.end()) return;
    const POINT s = buttonSpot(buttonPress_.vis, buttonPress_.pt, buttonPress_.dpi);
    std::erase_if(it->second, [&](POINT p) { return std::abs(p.x - s.x) <= 12 && std::abs(p.y - s.y) <= 10; });
    TLOG("minimize soon: %ls did not minimize twice at %ld,%ld — forgotten", exe.c_str(), s.x, s.y);
    saveMinimizeButtons();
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
            showDesktop('D');
        }
    });
}

} // namespace tahoe
