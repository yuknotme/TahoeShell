#include "platform/InputHooks.h"
#include <utility>
#include "core/Log.h"
#include "platform/DesktopShell.h"

namespace tahoe {

namespace {
constexpr UINT kMsgUpdate = WM_APP + 1; // потоку хуков: поставить/снять хуки по флагам
constexpr UINT kMsgReinstall = WM_APP + 2; // потоку хуков: снять и поставить хуки заново (InputHooks::reinstall)
unsigned heldButtons();

// Впереди окно программы с правами выше наших (администратора): её нажатий хук не видит — Windows не пускает (UIPI)
bool foregroundElevated() {
    DWORD pid = 0;
    if (HWND fg = GetForegroundWindow()) GetWindowThreadProcessId(fg, &pid);
    if (!pid || pid == GetCurrentProcessId()) return false;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return true;
    bool high = true; // токен не открыть — права выше наших
    HANDLE token = nullptr;
    if (OpenProcessToken(proc, TOKEN_QUERY, &token)) {
        BYTE buf[64];
        DWORD n = 0;
        if (GetTokenInformation(token, TokenIntegrityLevel, buf, sizeof(buf), &n)) {
            PSID sid = reinterpret_cast<TOKEN_MANDATORY_LABEL*>(buf)->Label.Sid;
            high = *GetSidSubAuthority(sid, *GetSidSubAuthorityCount(sid) - 1) >= SECURITY_MANDATORY_HIGH_RID;
        }
        CloseHandle(token);
    }
    CloseHandle(proc);
    return high;
}
}

InputHooks& InputHooks::get() {
    static InputHooks hooks;
    return hooks;
}

void InputHooks::start(HWND target) {
    if (thread_.joinable()) return;
    target_ = target;
    HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    thread_ = std::thread([this, ready] {
        MSG m;
        PeekMessageW(&m, nullptr, WM_USER, WM_USER, PM_NOREMOVE); // создать очередь потока
        threadId_ = GetCurrentThreadId();
        SetEvent(ready);
        threadMain();
    });
    WaitForSingleObject(ready, 2000);
    CloseHandle(ready);
}

void InputHooks::stop() {
    if (!thread_.joinable()) return;
    menu_ = false;
    popup_ = false;
    PostThreadMessageW(threadId_, WM_QUIT, 0, 0);
    thread_.join();
}

void InputHooks::reinstall() {
    if (threadId_) PostThreadMessageW(threadId_, kMsgReinstall, 0, 0);
}

void InputHooks::setMenuTracking(bool on) {
    if (on) stallBypass_ = false;
    ++menuEpoch_;
    menu_ = on;
    if (!on) oldestUnacked_ = 0;
    if (threadId_) PostThreadMessageW(threadId_, kMsgUpdate, 0, 0);
}

void InputHooks::setPopupWatch(bool on) {
    popup_ = on;
    if (threadId_) PostThreadMessageW(threadId_, kMsgUpdate, 0, 0);
}

void InputHooks::setShelfShake(bool on) {
    if(shakeEnabled_.exchange(on)!=on && threadId_) PostThreadMessageW(threadId_,kMsgUpdate,0,0);
}

void InputHooks::setMoveWatch(bool on) {
    moves_ = on;
    if (threadId_) PostThreadMessageW(threadId_, kMsgUpdate, 0, 0);
}

void InputHooks::setDesktopMenu(bool on) {
    desktop_ = on;
    if (threadId_) PostThreadMessageW(threadId_, kMsgUpdate, 0, 0);
}

void InputHooks::setHotCorners(unsigned mask) {
    corners_ = mask;
    if (threadId_) PostThreadMessageW(threadId_, kMsgUpdate, 0, 0);
}

void InputHooks::setTopEdge(bool on) {
    if (topEdge_.exchange(on) == on) return;
    if (threadId_) PostThreadMessageW(threadId_, kMsgUpdate, 0, 0);
}

void InputHooks::setDockEdges(const std::vector<RECT>& zones) {
    {
        std::lock_guard lock(dockEdgesMutex_);
        if (zones.size() == dockEdges_.size() &&
            std::equal(zones.begin(), zones.end(), dockEdges_.begin(), [](const RECT& a, const RECT& b) { return EqualRect(&a, &b); }))
            return;
        dockEdges_ = zones;
    }
    dockEdgeIn_ = -1; // зоны сменились: где курсор — сообщить заново при следующем движении
    if (dockEdgesOn_.exchange(!zones.empty()) == !zones.empty()) return;
    if (threadId_) PostThreadMessageW(threadId_, kMsgUpdate, 0, 0);
}

void InputHooks::setTitleDoubleClick(bool on) {
    title_ = on;
    if (threadId_) PostThreadMessageW(threadId_, kMsgUpdate, 0, 0);
}

void InputHooks::setWallpaperClick(bool on) {
    wallpaper_ = on;
    if (threadId_) PostThreadMessageW(threadId_, kMsgUpdate, 0, 0);
}

void InputHooks::setShortcuts(std::vector<Shortcut> list) {
    bool keys = false, mouse = false;
    for (const Shortcut& s : list) (s.mouse ? mouse : keys) = true;
    {
        std::lock_guard lock(shortcutsMutex_);
        shortcuts_ = std::move(list);
    }
    keyShortcuts_ = keys;
    mouseShortcuts_ = mouse;
    if (threadId_) PostThreadMessageW(threadId_, kMsgUpdate, 0, 0);
}

void InputHooks::setAppSwitcher(bool on) {
    switcher_ = on;
    if (threadId_) PostThreadMessageW(threadId_, kMsgUpdate, 0, 0);
}

void InputHooks::setIslandKeys(bool on) {
    islandKeys_ = on;
    if (threadId_) PostThreadMessageW(threadId_, kMsgUpdate, 0, 0);
}

void InputHooks::setMediaKeys(bool on) {
    mediaKeys_ = on;
    if (threadId_) PostThreadMessageW(threadId_, kMsgUpdate, 0, 0);
}

void InputHooks::setCaptureKeys(bool on) {
    captureKeys_ = on;
    if (threadId_) PostThreadMessageW(threadId_, kMsgUpdate, 0, 0);
}

void InputHooks::setCaptureSession(bool on) {
    captureSession_ = on;
    if (threadId_) PostThreadMessageW(threadId_, kMsgUpdate, 0, 0);
}

namespace {
bool ownForeground() {
    DWORD pid = 0;
    if (HWND fg = GetForegroundWindow()) GetWindowThreadProcessId(fg, &pid);
    return pid == GetCurrentProcessId();
}
} // namespace

int InputHooks::captureKey(WPARAM wp, const KBDLLHOOKSTRUCT& k) {
    if (stalled()) return -1; // интерфейс завис — клавиши Windows, как было
    const bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
    const DWORD vk = k.vkCode;
    // Впереди своё окно (замёрзший экран «вживую» взял клавиатуру) — клавиши ему самому: в тексте на снимке нужны и C, и пробел
    if (captureSession_ && !menu_ && (vk == VK_ESCAPE || vk == VK_RETURN || vk == VK_SPACE || vk == 'C') && !ownForeground()) {
        if (down) post(WM_APP_CAPTURE_KEY, 3, vk);
        return 1;
    }
    if (!captureKeys_) return -1;
    const bool win = ((GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000) != 0;
    const bool shift = (GetAsyncKeyState(VK_SHIFT) & 0x8000) != 0;
    const bool ctrl = (GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0;
    const bool alt = (GetAsyncKeyState(VK_MENU) & 0x8000) != 0 || (k.flags & LLKHF_ALTDOWN);
    if (alt || (ctrl && vk != VK_SNAPSHOT)) return -1; // Alt+Print Screen — Windows, как было
    int action = -1;
    if (win && shift && (vk == 'S' || vk == '5')) action = 0;
    else if (win && shift && vk == '4') action = 1;
    else if (win && shift && vk == '3') action = 2;
    // [≈ Kadr] Ctrl+Print Screen — активное окно сразу, Ctrl+Shift+Print Screen — прошлая область сразу, Shift+Print Screen —
    // экран под курсором (как Win+Shift+3)
    else if (vk == VK_SNAPSHOT && ctrl) action = shift ? 5 : 4;
    else if (vk == VK_SNAPSHOT) action = win || shift ? 2 : 0;
    if (action < 0) return -1;
    // Нажатие — действие (повтор при удержании — нет); отпускание — тоже наше. Пришло одно отпускание без нажатия: у Print
    // Screen так бывает на некоторых клавиатурах — действие по нему. У остальных — нет: нажатие ушло окну администратора
    // (его нажатий хук не видит), Windows уже открыла «Ножницы» — а наша панель открывалась поверх них по отпусканию S
    if (!down && keySwallowed_ != vk && (vk != VK_SNAPSHOT || foregroundElevated())) return -1;
    if (down || keySwallowed_ != vk) {
        if (keySwallowed_ != vk) {
            if (win && !testing_) {
                INPUT in[2]{};
                in[0].type = in[1].type = INPUT_KEYBOARD;
                in[0].ki.wVk = in[1].ki.wVk = 0xE8;
                in[1].ki.dwFlags = KEYEVENTF_KEYUP;
                SendInput(2, in, sizeof(INPUT));
            }
            post(WM_APP_CAPTURE_KEY, (WPARAM)action, 0);
        }
        keySwallowed_ = down ? vk : 0;
        return 1;
    }
    keySwallowed_ = 0;
    return 1;
}

void InputHooks::setMinimizeWatch(bool on) {
    minimize_ = on;
    if (threadId_) PostThreadMessageW(threadId_, kMsgUpdate, 0, 0);
}

void InputHooks::acknowledge() { oldestUnacked_ = 0; }

void InputHooks::letWindowsAnimate(HWND window) {
    BOOL off = FALSE;
    DwmSetWindowAttribute(window, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof(off));
    post(WM_APP_MINIMIZE_SOON, 3, (LPARAM)window);
}

void InputHooks::threadMain() {
    // Хук должен отвечать мгновенно — поток важнее обычных
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (m.message == kMsgUpdate) updateHooks();
        else if (m.message == kMsgReinstall) reinstallHooks();
    }
    if (mouse_) UnhookWindowsHookEx(mouse_);
    if (key_) UnhookWindowsHookEx(key_);
    mouse_ = key_ = nullptr;
}

void InputHooks::updateHooks() {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    // Клавиатура: пока открыто меню, и всегда при своём меню рабочего стола (клавиша меню, Shift+F10)
    const bool wantMouse = menu_ || popup_ || moves_ || desktop_ || corners_ || topEdge_ || dockEdgesOn_ || title_ || wallpaper_ ||
                           mouseShortcuts_ || minimize_ || shakeEnabled_,
               wantKeys = menu_ || desktop_ || keyShortcuts_ || switcher_ || minimize_ || islandKeys_ || mediaKeys_ || captureKeys_ || captureSession_;
    if (wantMouse && !mouse_) {
        mouse_ = SetWindowsHookExW(WH_MOUSE_LL, mouseProc, inst, 0);
        swallowed_ = 0; // без хука отпускания могли пройти мимо — старые отметки не в счёт
        passed_ = heldButtons(); // зажатые до хука (меню открылось на нажатии) ушли окну — их отпускание тоже
        rightDesktop_ = rightDrag_ = false;
    }
    if (!wantMouse && mouse_) {
        UnhookWindowsHookEx(mouse_);
        mouse_ = nullptr;
    }
    if (wantKeys && !key_) {
        key_ = SetWindowsHookExW(WH_KEYBOARD_LL, keyProc, inst, 0);
        keySwallowed_ = 0;
    }
    if (!wantKeys && key_) {
        UnhookWindowsHookEx(key_);
        key_ = nullptr;
    }
}

void InputHooks::post(UINT msg, WPARAM wp, LPARAM lp) {
    ULONGLONG expected = 0;
    oldestUnacked_.compare_exchange_strong(expected, GetTickCount64());
    PostMessageW(target_, msg, wp, lp);
}

bool InputHooks::stalled() const {
    ULONGLONG t = oldestUnacked_.load();
    return t != 0 && GetTickCount64() - t > stallMs;
}

namespace {

enum : unsigned { kLeft = 1, kRight = 2, kMiddle = 4, kExtra = 8 };

unsigned buttonBit(WPARAM wp) {
    switch (wp) {
    case WM_LBUTTONDOWN: case WM_LBUTTONUP: return kLeft;
    case WM_RBUTTONDOWN: case WM_RBUTTONUP: return kRight;
    case WM_MBUTTONDOWN: case WM_MBUTTONUP: return kMiddle;
    case WM_XBUTTONDOWN: case WM_XBUTTONUP: return kExtra;
    default: return 0;
    }
}

bool buttonDown(WPARAM wp) { return wp == WM_LBUTTONDOWN || wp == WM_RBUTTONDOWN || wp == WM_MBUTTONDOWN || wp == WM_XBUTTONDOWN; }

// Кнопки, зажатые сейчас (биты kLeft…). GetAsyncKeyState смотрит физические кнопки, а хук получает уже переставленные
// (кнопки для левши)
unsigned heldButtons() {
    const bool swap = GetSystemMetrics(SM_SWAPBUTTON) != 0;
    auto held = [](int vk) { return (GetAsyncKeyState(vk) & 0x8000) != 0; };
    unsigned b = 0;
    if (held(swap ? VK_RBUTTON : VK_LBUTTON)) b |= kLeft;
    if (held(swap ? VK_LBUTTON : VK_RBUTTON)) b |= kRight;
    if (held(VK_MBUTTON)) b |= kMiddle;
    if (held(VK_XBUTTON1) || held(VK_XBUTTON2)) b |= kExtra;
    return b;
}

// Открытое меню Windows другой программы (окна «#32768», например меню значка в трее) закрылось бы от щелчка мимо,
// но щелчок забираем мы. Его поток ждёт Esc: по одному на каждый открытый уровень
void closeNativeMenus() {
    HWND w = nullptr;
    while ((w = FindWindowExW(nullptr, w, L"#32768", nullptr)) != nullptr)
        if (IsWindowVisible(w)) {
            PostMessageW(w, WM_KEYDOWN, VK_ESCAPE, 0);
            PostMessageW(w, WM_KEYUP, VK_ESCAPE, 0xC0000001);
        }
}

} // namespace

void InputHooks::reinstallHooks() {
    // Отметки «нажатие проглочено — отпускание тоже наше»: у того, что ещё зажато, — остаются. updateHooks при установке
    // считает всё зажатое ушедшим окну (верно при первой установке, когда хука не было), а здесь нажатие могли взять мы:
    // отпускание правой кнопки над рабочим столом дошло бы до Проводника без нажатия — и открылось бы меню Windows.
    // Отпущенное, пока хук был снят Windows (его отпускания мы не видели), — забыть: иначе следующее такое же нажатие
    // (буква D после Win+D) проглотилось бы. Модификаторы хук не глотает никогда — залипнуть им не от чего
    const unsigned held = heldButtons();
    const unsigned swallowed = swallowed_ & held;
    const bool rightDesktop = rightDesktop_ && (swallowed & kRight) != 0, rightDrag = rightDrag_ && rightDesktop;
    const DWORD keySwallowed = (keySwallowed_ && (GetAsyncKeyState((int)keySwallowed_) & 0x8000)) ? keySwallowed_ : 0;
    const bool hadMouse = mouse_ != nullptr, hadKeys = key_ != nullptr;
    // Снятый Windows хук Unhook не находит (FALSE) — не страшно
    if (mouse_) UnhookWindowsHookEx(mouse_);
    if (key_) UnhookWindowsHookEx(key_);
    mouse_ = key_ = nullptr;
    updateHooks(); // ставит те, что нужны сейчас
    if (mouse_) {
        swallowed_ = swallowed;
        passed_ = held & ~swallowed;
        rightDesktop_ = rightDesktop;
        rightDrag_ = rightDrag;
    }
    if (key_) keySwallowed_ = keySwallowed;
    TLOG("hooks: reinstalled (mouse %d -> %d, keyboard %d -> %d)", hadMouse ? 1 : 0, mouse_ ? 1 : 0, hadKeys ? 1 : 0, key_ ? 1 : 0);
}

namespace {

// Угол монитора под точкой: 0 — левый верхний, 1 — правый верхний, 2 — левый нижний, 3 — правый нижний; −1 — не угол
int cornerAt(POINT p) {
    HMONITOR mon = MonitorFromPoint(p, MONITOR_DEFAULTTONULL);
    MONITORINFO mi{sizeof(mi)};
    if (!mon || !GetMonitorInfoW(mon, &mi)) return -1;
    const RECT& r = mi.rcMonitor;
    const bool l = p.x <= r.left, t = p.y <= r.top, rt = p.x >= r.right - 1, b = p.y >= r.bottom - 1;
    if (t && l) return 0;
    if (t && rt) return 1;
    if (b && l) return 2;
    if (b && rt) return 3;
    return -1;
}

} // namespace

bool InputHooks::desktopAt(POINT pt) const {
    if (testDesktopAt) return testDesktopAt(pt);
    return desk::isDesktopWindow(WindowFromPoint(pt), desk::findWindows());
}

bool InputHooks::desktopKeys() const {
    if (testDesktopKeys) return testDesktopKeys();
    return desk::desktopHasKeyboard();
}

LRESULT CALLBACK InputHooks::mouseProc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && get().handleMouse(wp, *reinterpret_cast<MSLLHOOKSTRUCT*>(lp))) return 1;
    return CallNextHookEx(nullptr, code, wp, lp);
}

// Нажатие ушло окну — его отпускание тоже ему, даже если между ними открылось меню (строка меню открывает его на
// нажатии). Проглоти мы отпускание — Windows считала бы кнопку зажатой над тем окном и отдала бы ему следующий щелчок,
// куда бы он ни пришёлся: первый щелчок в окне, открытом из меню, «не срабатывал». Меню отпускание всё равно видит
// («нажал на заголовок — повёл — отпустил на пункте»)
bool InputHooks::handleMouse(WPARAM wp, const MSLLHOOKSTRUCT& m) {
    if (m.flags & (LLMHF_INJECTED|LLMHF_LOWER_IL_INJECTED)) return softwareMouse(wp,m);
    const unsigned bit = buttonBit(wp);
    if (!bit) return onMouse(wp, m);
    if (buttonDown(wp)) {
        const bool swallowed = onMouse(wp, m);
        if (swallowed) passed_ &= ~bit;
        else passed_ |= bit;
        return swallowed;
    }
    const bool pressPassed = (passed_ & bit) != 0;
    passed_ &= ~bit;
    const bool swallowed = onMouse(wp, m); // меню получает отпускание отсюда же (WM_APP_HOOK_MOUSE)
    return swallowed && !pressPassed;
}

LRESULT CALLBACK InputHooks::keyProc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && get().onKey(wp, *reinterpret_cast<KBDLLHOOKSTRUCT*>(lp))) return 1;
    return CallNextHookEx(nullptr, code, wp, lp);
}

bool InputHooks::testMouse(WPARAM wp, POINT pt) {
    MSLLHOOKSTRUCT m{};
    m.pt = pt;
    m.time = GetTickCount();
    return handleMouse(wp, m);
}

bool InputHooks::testKey(WPARAM wp, DWORD vk, bool alt) {
    KBDLLHOOKSTRUCT k{};
    k.vkCode = vk;
    k.time = GetTickCount();
    if (wp == WM_KEYUP || wp == WM_SYSKEYUP) k.flags = LLKHF_UP;
    if (alt) k.flags |= LLKHF_ALTDOWN;
    testing_ = true;
    const bool swallowed = onKey(wp, k);
    testing_ = false;
    return swallowed;
}

// The DComp menu is mouse-transparent. Remote desktops and accessibility
// pointers can therefore reach ordinary buttons but miss every menu item.
// Route software input strictly to the already-open menu or popup dismissal.
// Never apply desktop actions, hot corners, shortcuts, gestures or key handling.
bool InputHooks::softwareMouse(WPARAM wp,const MSLLHOOKSTRUCT& m) {
    if ((m.flags&LLMHF_LOWER_IL_INJECTED) || m.dwExtraInfo==kTahoePointerReplay) return false;
    const auto bit=buttonBit(wp);
    if(wp!=WM_MOUSEMOVE && bit!=kLeft && bit!=kRight) return false;
    const bool tracking=menu_.load();
    const uint32_t current=menuEpoch_.load();
    const bool ready=target_ && !stallBypass_ && !stalled();
    const auto pt=MAKELPARAM(SHORT(m.pt.x),SHORT(m.pt.y));
    auto send=[&](WPARAM flags=0) {
        if(!ready) return false;
        const auto payload=(WPARAM(current)<<18)|flags|wp;
        ULONGLONG empty=0;
        oldestUnacked_.compare_exchange_strong(empty,GetTickCount64());
        return PostMessageW(target_,WM_APP_MENU_POINTER,payload,pt)!=FALSE;
    };
    if(wp==WM_MOUSEMOVE) {
        if(!tracking || !ready) return false;
        menuPoint_.store(pt);
        if(!menuMovePosted_.exchange(true) && !send()) menuMovePosted_=false;
        return false;
    }
    auto& press=menuPress_[bit==kRight?1:0];
    if(buttonDown(wp)) {
        press=0;
        openerPress_&=~bit;
        if(!tracking) {
            openerPress_|=bit;
            if(popup_) send(1u<<17);
            return false; // normal WM_*BUTTONDOWN opens the menu
        }
        if(!send()) return false;
        press=current;
        return true;
    }
    const auto held=std::exchange(press,0u);
    const bool opened=(openerPress_&bit)!=0;
    openerPress_&=~bit;
    if(held) {
        if(tracking && current==held) send();
        return true; // match swallowed down, also when an outside click closed the menu
    }
    if(tracking && opened) send(1u<<16);
    return false; // the down went to the original window, so must its release
}

InputHooks::MenuPointer InputHooks::takeMenuPointer(WPARAM wp,LPARAM lp) {
    acknowledge();
    const auto msg=UINT(LOWORD(wp));
    if(msg==WM_MOUSEMOVE) {
        menuMovePosted_=false;
        lp=menuPoint_.load();
    }
    const bool popup=(wp&(1u<<17))!=0;
    if(uint32_t(wp>>18)!=menuEpoch_ || (popup?(!popup_ || menu_):!menu_)) return {};
    return {msg,{GET_X_LPARAM(lp),GET_Y_LPARAM(lp)},(wp&(1u<<16))!=0,popup};
}

bool InputHooks::onMouse(WPARAM wp, const MSLLHOOKSTRUCT& m) {
    const bool injected = (m.flags & LLMHF_INJECTED) != 0;
    const LPARAM pt = MAKELPARAM((SHORT)m.pt.x, (SHORT)m.pt.y);
    const unsigned bit = buttonBit(wp);
    const bool down = buttonDown(wp);
    if (menu_ && !stallBypass_ && stalled()) {
        // Интерфейс не отвечает — отпускаем мышь, чтобы не заблокировать всю систему
        stallBypass_ = true;
        TLOG("hooks: UI thread stalled, input released");
    }
    const bool menu = menu_ && !stallBypass_;
    if(!injected && shakeEnabled_) {
        if(menu || captureSession_ || wp==WM_LBUTTONUP || wp==WM_RBUTTONDOWN) shake_.end();
        else if(wp==WM_LBUTTONDOWN) shake_.begin(m.pt,m.time,GetDpiForWindow(GetForegroundWindow()));
        else if(wp==WM_MOUSEMOVE && (passed_&kLeft) && shake_.update(m.pt,m.time))
            post(WM_APP_SHELF_NEAR,0,pt);
    }
    if (bit && !injected) {
        // Отпускание — той же судьбы, что нажатие: нажатие проглочено — отпускание тоже. Иначе окно под курсором
        // получило бы отпускание без нажатия, а правое отпускание для Windows — «покажи своё меню»: так второй правый
        // клик по рабочему столу закрывал наше меню, а его отпускание открывало меню Windows
        if (!down && (swallowed_ & bit)) {
            swallowed_ &= ~bit;
            if (bit == kRight && rightDesktop_) {
                // Нажал на рабочем столе, повёл к пункту нашего меню и отпустил — пункт выбран (как в macOS);
                // просто щелчок — меню остаётся открытым
                if (rightDrag_ && menu) post(WM_APP_HOOK_MOUSE, wp, pt);
                rightDesktop_ = rightDrag_ = false;
            } else if (menu_ || popup_) {
                post(WM_APP_HOOK_MOUSE, wp, pt); // отпускание над пунктом меню выбирает его
            }
            return true;
        }
        if (down) {
            swallowed_ &= ~bit; // новое нажатие — прежнее отпускание уже было (мы могли его не видеть)
            if (bit == kRight) rightDesktop_ = rightDrag_ = false;
        }
    }
    // Правый клик по рабочему столу — наше меню, даже если какое-то меню уже открыто: оно закрывается, новое
    // открывается у курсора (как у Finder и Windows). Показать его некому (интерфейс завис, Проводник не отвечает) —
    // клик Windows, как без TahoeShell, а потоку интерфейса — почему (в журнал)
    const bool desktopPress = wp == WM_RBUTTONDOWN && desktop_ && !injected && (GetAsyncKeyState(VK_SHIFT) & 0x8000) == 0 && desktopAt(m.pt);
    if (desktopPress && (stalled() || (desktopBusy && desktopBusy()))) PostMessageW(target_, WM_APP_DESKTOP_RCLICK, 2, stalled() ? 1 : 2);
    else if (desktopPress) {
        swallowed_ |= kRight;
        rightDesktop_ = true;
        rightDown_ = m.pt;
        rightDrag_ = false;
        closeNativeMenus();
        if (menu_ || popup_) post(WM_APP_HOOK_MOUSE, wp, pt); // наше меню или окно (Пункт управления) закрывается, как от щелчка мимо
        post(WM_APP_DESKTOP_RCLICK, 0, pt);
        return true;
    }
    // Кнопка мыши — сочетание Mission Control: нажатие и отпускание — наши
    if (mouseShortcuts_ && !injected && !menu_ && !popup_) {
        int btn = 0;
        if (wp == WM_RBUTTONDOWN || wp == WM_RBUTTONUP) btn = 1;
        else if (wp == WM_MBUTTONDOWN || wp == WM_MBUTTONUP) btn = 2;
        else if (wp == WM_XBUTTONDOWN || wp == WM_XBUTTONUP) btn = HIWORD(m.mouseData) == XBUTTON1 ? 3 : 4;
        if (btn) {
            const unsigned bitB = 1u << btn;
            if (!down && (shortcutSwallowed_ & bitB)) {
                shortcutSwallowed_ &= ~bitB;
                return true;
            }
            if (down) {
                int action = 0;
                {
                    std::lock_guard lock(shortcutsMutex_);
                    for (const Shortcut& s : shortcuts_)
                        if (s.mouse == btn) action = s.action;
                }
                if (action) {
                    shortcutSwallowed_ |= bitB;
                    post(WM_APP_SHORTCUT, (WPARAM)action, 0);
                    return true;
                }
            }
        }
    }
    // Двойное нажатие на строку заголовка чужого окна — наше действие (настройка «Рабочий стол и Dock»), второе нажатие
    // окну не достаётся. Строку заголовка спрашиваем у самого окна (WM_NCHITTEST): так узнаются и нарисованные
    // программой заголовки (браузеры). Обои: запоминаем нажатие, щелчок — когда отпустили там же
    if (wp == WM_LBUTTONDOWN && !injected && !menu_ && !popup_) {
        const bool dbl = lastLeftTime_ != 0 && m.time - lastLeftTime_ <= GetDoubleClickTime() &&
                         std::abs(m.pt.x - lastLeft_.x) <= GetSystemMetrics(SM_CXDOUBLECLK) / 2 &&
                         std::abs(m.pt.y - lastLeft_.y) <= GetSystemMetrics(SM_CYDOUBLECLK) / 2;
        lastLeftTime_ = dbl ? 0 : m.time;
        lastLeft_ = m.pt;
        if (dbl && title_ && !stalled()) {
            HWND w = WindowFromPoint(m.pt);
            HWND root = w ? GetAncestor(w, GA_ROOT) : nullptr;
            DWORD_PTR hit = HTNOWHERE;
            if (root && !desktopAt(m.pt) &&
                SendMessageTimeoutW(root, WM_NCHITTEST, 0, MAKELPARAM((SHORT)m.pt.x, (SHORT)m.pt.y), SMTO_ABORTIFHUNG, 50, &hit) &&
                hit == HTCAPTION) {
                swallowed_ |= kLeft;
                post(WM_APP_TITLE_DBLCLK, 0, (LPARAM)root);
                return true;
            }
        }
        // Двойное нажатие по активному окну — Windows развернёт его (или вернёт размер), если это заголовок: пусть со своей
        // анимацией (анимации у активного окна выключены заранее — Dock::armMinimize)
        if (dbl && minimize_ && !stalled())
            if (HWND w = WindowFromPoint(m.pt); w && GetAncestor(w, GA_ROOT) == armed_.load()) letWindowsAnimate(armed_);
        // Нажатие у правого верхнего угла чужого окна — может быть кнопка «Свернуть» (окно свернётся, когда её отпустят):
        // поток интерфейса спросит окно и заранее выключит анимацию сворачивания Windows («Джинн» свой)
        if (minimize_ && !stalled()) {
            HWND w = WindowFromPoint(m.pt);
            HWND root = w ? GetAncestor(w, GA_ROOT) : nullptr;
            DWORD pid = 0;
            RECT r{};
            if (root && GetWindowThreadProcessId(root, &pid) && pid != GetCurrentProcessId() && GetWindowRect(root, &r)) {
                const float s = (float)std::max<UINT>(96, GetDpiForWindow(root)) / 96.0f;
                if (m.pt.y < r.top + (LONG)(72 * s) && m.pt.x > r.right - (LONG)(240 * s)) {
                    post(WM_APP_MINIMIZE_SOON, 0, pt);
                    minPress_ = true;
                }
            }
        }
        wallDown_ = wallpaper_ && desktopAt(m.pt);
        wallDownPt_ = m.pt;
    }
    // Отпустили после такого нажатия: окно сворачивается сейчас (или не свернётся вовсе) — картинку окна долго не держать
    if (wp == WM_LBUTTONUP && !injected && minPress_) {
        minPress_ = false;
        post(WM_APP_MINIMIZE_SOON, 2, pt);
    }
    if (wp == WM_LBUTTONUP && !injected && wallDown_) {
        wallDown_ = false;
        if (!menu_ && !popup_ && std::abs(m.pt.x - wallDownPt_.x) <= GetSystemMetrics(SM_CXDRAG) &&
            std::abs(m.pt.y - wallDownPt_.y) <= GetSystemMetrics(SM_CYDRAG) && desktopAt(m.pt))
            post(WM_APP_WALLPAPER_CLICK, 0, pt);
    }
    if (wp == WM_MOUSEMOVE) {
        // Активные углы: упёрся в угол — действие; снова — когда ушёл от угла дальше 8 px и вернулся
        if (!injected && corners_.load()) {
            const int c = cornerAt(m.pt);
            if (cornerIn_ >= 0) {
                if (c != cornerIn_ && (std::abs(m.pt.x - cornerPt_.x) > 8 || std::abs(m.pt.y - cornerPt_.y) > 8)) {
                    post(WM_APP_HOT_CORNER, (WPARAM)cornerIn_, 0);
                    cornerIn_ = -1;
                }
            } else if (c >= 0 && (corners_.load() & (1u << c)) && !menu_) {
                cornerIn_ = c;
                cornerPt_ = m.pt;
                post(WM_APP_HOT_CORNER, (WPARAM)c, 1);
            }
        }
        // Верхний край (автоскрытие строки меню): у самого верха монитора — «вошёл», на 2 px ниже — «вышел»
        if (!injected && topEdge_.load()) {
            HMONITOR mon = MonitorFromPoint(m.pt, MONITOR_DEFAULTTONULL);
            MONITORINFO mi{sizeof(mi)};
            if (mon && GetMonitorInfoW(mon, &mi)) {
                if (!topIn_ && m.pt.y <= mi.rcMonitor.top) {
                    topIn_ = true;
                    post(WM_APP_TOP_EDGE, 1, pt);
                } else if (topIn_ && m.pt.y > mi.rcMonitor.top + 2) {
                    topIn_ = false;
                    post(WM_APP_TOP_EDGE, 0, pt);
                }
            }
        }
        // Край экрана у Dock: вошёл в зону — Dock (или переезд Dock на этот монитор), ушёл из всех — тоже сообщить
        if (!injected && dockEdgesOn_.load()) {
            int in = -1;
            {
                std::lock_guard lock(dockEdgesMutex_);
                for (size_t i = 0; i < dockEdges_.size(); ++i)
                    if (PtInRect(&dockEdges_[i], m.pt)) {
                        in = (int)i;
                        break;
                    }
            }
            if (in != dockEdgeIn_) {
                dockEdgeIn_ = in;
                post(WM_APP_DOCK_EDGE, (WPARAM)(in + 1), pt);
            }
        }
        if (rightDesktop_ && !rightDrag_ &&
            (std::abs(m.pt.x - rightDown_.x) > GetSystemMetrics(SM_CXDRAG) || std::abs(m.pt.y - rightDown_.y) > GetSystemMetrics(SM_CYDRAG)))
            rightDrag_ = true;
        if ((menu || (moves_ && !injected)) && !movePending_.exchange(true)) post(WM_APP_HOOK_MOUSE, wp, pt);
        return false;
    }
    if (bit && (menu_ || popup_)) {
        post(WM_APP_HOOK_MOUSE, wp, pt);
        if (menu) {
            if (down) swallowed_ |= bit;
            return true; // пока открыто меню, нажатия принадлежат ему (как в macOS)
        }
    }
    return false;
}

// Alt+Tab — переключатель программ (как Cmd+Tab). Alt, нажатый и отпущенный без других клавиш, Windows считает
// «в меню программы» (Tab мы проглотили — программа его не видела): подкладываем незначащую клавишу 0xE8 (не назначена),
// как делают программы с Alt-сочетаниями. Само нажатие и отпускание Alt — программе, как обычно
int InputHooks::switcherKey(WPARAM wp, const KBDLLHOOKSTRUCT& k) {
    const bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
    const DWORD vk = k.vkCode;
    const bool held = [](int key) { return (GetAsyncKeyState(key) & 0x8000) != 0; }(VK_SHIFT);
    if (switching_) {
        if (stalled()) {
            switching_ = false; // интерфейс не отвечает — клавиатуру не держим
            return -1;
        }
        if (vk == VK_MENU || vk == VK_LMENU || vk == VK_RMENU) {
            if (!down) {
                switching_ = false;
                post(WM_APP_SWITCHER, (WPARAM)SwitcherKey::Commit, 0);
            }
            return 0;
        }
        // Alt уже не держат, а его отпускания мы не видели (его проглотил чужой хук) — выбор закончен, клавиатуру не держим
        if (!(k.flags & LLKHF_ALTDOWN) && !testing_ && (GetAsyncKeyState(VK_MENU) & 0x8000) == 0) {
            switching_ = false;
            post(WM_APP_SWITCHER, (WPARAM)SwitcherKey::Commit, 0);
            return -1;
        }
        if (vk == VK_SHIFT || vk == VK_LSHIFT || vk == VK_RSHIFT) return 0;
        if (!down) return 1; // отпускания наших клавиш — тоже наши
        switch (vk) {
        case VK_TAB: post(WM_APP_SWITCHER, (WPARAM)(held ? SwitcherKey::Prev : SwitcherKey::Next), 0); break;
        case VK_RIGHT: post(WM_APP_SWITCHER, (WPARAM)SwitcherKey::Next, 0); break;
        case VK_LEFT: case VK_OEM_3: post(WM_APP_SWITCHER, (WPARAM)SwitcherKey::Prev, 0); break;
        case VK_ESCAPE:
            switching_ = false;
            post(WM_APP_SWITCHER, (WPARAM)SwitcherKey::Cancel, 0);
            break;
        case 'Q': post(WM_APP_SWITCHER, (WPARAM)SwitcherKey::Quit, 0); break;
        case 'H': post(WM_APP_SWITCHER, (WPARAM)SwitcherKey::Hide, 0); break;
        case VK_UP:
        case VK_DOWN:
            // [M] Как ⌘Tab, ↓ у Mac: окна выбранной программы; дальше клавиши — им (отпускание Alt — уже не выбор)
            switching_ = false;
            post(WM_APP_SWITCHER, (WPARAM)SwitcherKey::Windows, 0);
            break;
        default: break; // остальные клавиши, пока держат Alt, — ничьи (как у Mac с ⌘)
        }
        return 1;
    }
    if (!switcher_ || !down || vk != VK_TAB || !(k.flags & LLKHF_ALTDOWN) || stalled()) return -1;
    auto key = [](int v) { return (GetAsyncKeyState(v) & 0x8000) != 0; };
    if (key(VK_CONTROL) || key(VK_LWIN) || key(VK_RWIN)) return -1; // Ctrl+Alt+Tab, Win+… — Windows
    switching_ = true;
    if (!testing_) {
        INPUT in[2]{};
        in[0].type = in[1].type = INPUT_KEYBOARD;
        in[0].ki.wVk = in[1].ki.wVk = 0xE8;
        in[1].ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(2, in, sizeof(INPUT));
    }
    post(WM_APP_SWITCHER, (WPARAM)(held ? SwitcherKey::Prev : SwitcherKey::Next), 0);
    return 1;
}

bool InputHooks::onKey(WPARAM wp, const KBDLLHOOKSTRUCT& k) {
    // Громкость и музыка — до проверки «впрыснуто»: такие нажатия шлют и программы клавиатур (G Hub, Synapse), и мультимедийные
    // кнопки через драйверы. Windows их не получает — её индикатора нет; громкость меняет оболочка (шаги как у Mac)
    if (mediaKeys_ && !stalled()) {
        const DWORD vk = k.vkCode;
        const bool volume = vk == VK_VOLUME_UP || vk == VK_VOLUME_DOWN || vk == VK_VOLUME_MUTE;
        const bool media = vk == VK_MEDIA_PLAY_PAUSE || vk == VK_MEDIA_NEXT_TRACK || vk == VK_MEDIA_PREV_TRACK || vk == VK_MEDIA_STOP;
        if (volume || (media && mediaSession_)) {
            if (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN) {
                const bool fine = ((GetAsyncKeyState(VK_MENU) & GetAsyncKeyState(VK_SHIFT)) & 0x8000) != 0;
                if (!testing_) post(WM_APP_MEDIAKEY, vk, fine ? 1 : 0);
            }
            return true;
        }
    }
    const bool injected = (k.flags & LLKHF_INJECTED) != 0;
    if (injected && !islandInjected_) return false;
    // «Остров»: Caps Lock и смена раскладки (Alt+Shift, Ctrl+Shift, Win+Пробел…) — по отпусканию клавиши; что сменилось,
    // решает поток интерфейса (раскладка меняется у окна чуть позже нажатия)
    if (islandKeys_) {
        const DWORD vk = k.vkCode;
        const bool chord = vk == VK_LSHIFT || vk == VK_RSHIFT || vk == VK_SHIFT || vk == VK_LMENU || vk == VK_RMENU || vk == VK_MENU ||
                           vk == VK_LCONTROL || vk == VK_RCONTROL || vk == VK_CONTROL || vk == VK_SPACE || vk == VK_LWIN || vk == VK_RWIN;
        if (wp == WM_KEYUP || wp == WM_SYSKEYUP) {
            if (vk == VK_CAPITAL) post(WM_APP_KEYBOARD, 1, 0);
            else if (chord) post(WM_APP_KEYBOARD, 2, 0);
        } else if (chord) {
            // Первая клавиша сочетания (остальные отпущены; у автоповтора она сама уже нажата — хук видит состояние до
            // этого нажатия): раскладку до смены — запомнить (wParam 3)
            auto held = [](int v) { return (GetAsyncKeyState(v) & 0x8000) != 0; };
            if (!held(VK_SHIFT) && !held(VK_CONTROL) && !held(VK_MENU) && !held(VK_LWIN) && !held(VK_RWIN) && !held(VK_SPACE))
                post(WM_APP_KEYBOARD, 3, 0);
        }
    }
    if (injected) return false; // подложенные — только для острова (--island-demo)
    if (const int c = captureKey(wp, k); c >= 0) return c != 0;
    if (const int s = switcherKey(wp, k); s >= 0) return s != 0;
    // Win+↓ сворачивает активное окно — анимацию Windows выключить заранее (см. setMinimizeWatch); клавиша — дальше
    if (minimize_ && (wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN) && ((GetAsyncKeyState(VK_LWIN) | GetAsyncKeyState(VK_RWIN)) & 0x8000) &&
        !stalled()) {
        // Win+↑ ← → (и Win+↓ у развёрнутого окна — вернёт обычный размер): окно разворачивает или прилепляет Windows —
        // пусть со своей анимацией
        const HWND armed = armed_;
        const bool zoomed = armed && IsZoomed(armed);
        if (k.vkCode == VK_DOWN && !zoomed) post(WM_APP_MINIMIZE_SOON, 1, 0);
        else if (armed && (k.vkCode == VK_UP || k.vkCode == VK_LEFT || k.vkCode == VK_RIGHT || k.vkCode == VK_DOWN)) letWindowsAnimate(armed);
        // [M] Win+D, Win+M: окна сворачивает Проводник из своего рабочего потока без окон (замер глобальным крючком:
        // HCBT_MINMAX в explorer.exe — крючок сворачивания на потоках окон программ его не видит), и активное окно исчезало
        // раньше своей картинки. Сочетание — у нас: оболочка ставит картинку активного окна, потом нажимает его сама
        // (App::showDesktop). Win отпустят «пустым» для Windows — пустая клавиша 0xE8, чтобы не открылось меню «Пуск»
        const bool ctrlAlt = ((GetAsyncKeyState(VK_CONTROL) | GetAsyncKeyState(VK_MENU)) & 0x8000) != 0;
        if (!ctrlAlt && (k.vkCode == 'D' || (k.vkCode == 'M' && !(GetAsyncKeyState(VK_SHIFT) & 0x8000)))) {
            if (keySwallowed_ != k.vkCode) { // не автоповтор
                keySwallowed_ = k.vkCode;
                if (!testing_) {
                    INPUT in[2]{};
                    in[0].type = in[1].type = INPUT_KEYBOARD;
                    in[0].ki.wVk = in[1].ki.wVk = 0xE8;
                    in[1].ki.dwFlags = KEYEVENTF_KEYUP;
                    SendInput(2, in, sizeof(INPUT));
                }
                post(WM_APP_MINIMIZE_SOON, 4, k.vkCode);
            }
            return true;
        }
    }
    const bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
    // Клавиша меню и Shift+F10 на рабочем столе — наше меню, как правый клик. Повтор при удержании и отпускание — тоже наши
    if (keySwallowed_ && k.vkCode == keySwallowed_) {
        if (!down) keySwallowed_ = 0;
        return true;
    }
    // Сочетания Mission Control («Рабочий стол и Dock → Сочетания клавиш…»)
    if (keyShortcuts_ && !menu_) {
        int action = 0;
        bool modOnly = false, swallow = false;
        {
            std::lock_guard lock(shortcutsMutex_);
            for (const Shortcut& s : shortcuts_) {
                if (s.mouse || s.vk != k.vkCode) continue;
                if (s.modifierOnly) {
                    modOnly = true;
                    action = s.action;
                } else if (down && ((GetAsyncKeyState(VK_CONTROL) & 0x8000) != 0) == s.ctrl && (GetAsyncKeyState(VK_MENU) & 0x8000) == 0 &&
                           (GetAsyncKeyState(VK_LWIN) & 0x8000) == 0 && (GetAsyncKeyState(VK_RWIN) & 0x8000) == 0) {
                    action = s.action;
                    swallow = true;
                }
            }
        }
        if (modOnly) {
            // Модификатор один: нажали — ждём; отпустили, ничего не нажав с ним, — действие
            if (down) {
                if (modPending_ != k.vkCode) modPending_ = k.vkCode;
            } else if (modPending_ == k.vkCode) {
                modPending_ = 0;
                post(WM_APP_SHORTCUT, (WPARAM)action, 0);
            }
            return false; // сам модификатор Windows получает как обычно
        }
        if (down) modPending_ = 0; // нажата другая клавиша — модификатор был частью сочетания
        if (swallow && action) {
            keySwallowed_ = k.vkCode; // отпускание и автоповтор — тоже наши
            post(WM_APP_SHORTCUT, (WPARAM)action, 0);
            return true;
        }
    }
    if (down && desktop_ && !menu_ && (k.vkCode == VK_APPS || (k.vkCode == VK_F10 && (GetAsyncKeyState(VK_SHIFT) & 0x8000))) &&
        !stalled() && !(desktopBusy && desktopBusy()) && desktopKeys()) {
        keySwallowed_ = k.vkCode;
        POINT cur{};
        GetCursorPos(&cur);
        post(WM_APP_DESKTOP_RCLICK, 1, MAKELPARAM((SHORT)cur.x, (SHORT)cur.y));
        return true;
    }
    if (!menu_ || stallBypass_) return false;
    switch (k.vkCode) {
    case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
    case VK_MENU: case VK_LMENU: case VK_RMENU:
        return false;
    case VK_LWIN: case VK_RWIN:
        if (down) post(WM_APP_HOOK_KEY, k.vkCode, 1); // меню закроется, клавиша уйдёт Windows
        return false;
    default:
        if (stalled()) {
            stallBypass_ = true;
            TLOG("hooks: UI thread stalled, keyboard released");
            return false;
        }
        if (down) post(WM_APP_HOOK_KEY, k.vkCode, 1);
        return true; // пока меню открыто, клавиши принадлежат меню
    }
}

} // namespace tahoe
