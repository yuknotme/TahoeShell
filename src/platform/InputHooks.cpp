#include "platform/InputHooks.h"
#include "core/Log.h"
#include "platform/DesktopShell.h"

namespace tahoe {

namespace {
constexpr UINT kMsgUpdate = WM_APP + 1; // потоку хуков: поставить/снять хуки по флагам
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

void InputHooks::setMenuTracking(bool on) {
    if (on) stallBypass_ = false;
    menu_ = on;
    if (!on) oldestUnacked_ = 0;
    if (threadId_) PostThreadMessageW(threadId_, kMsgUpdate, 0, 0);
}

void InputHooks::setPopupWatch(bool on) {
    popup_ = on;
    if (threadId_) PostThreadMessageW(threadId_, kMsgUpdate, 0, 0);
}

void InputHooks::setDesktopMenu(bool on) {
    desktop_ = on;
    if (threadId_) PostThreadMessageW(threadId_, kMsgUpdate, 0, 0);
}

void InputHooks::acknowledge() { oldestUnacked_ = 0; }

void InputHooks::threadMain() {
    // Хук должен отвечать мгновенно — поток важнее обычных
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_HIGHEST);
    MSG m;
    while (GetMessageW(&m, nullptr, 0, 0) > 0) {
        if (m.message == kMsgUpdate) updateHooks();
    }
    if (mouse_) UnhookWindowsHookEx(mouse_);
    if (key_) UnhookWindowsHookEx(key_);
    mouse_ = key_ = nullptr;
}

void InputHooks::updateHooks() {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    // Клавиатура: пока открыто меню, и всегда при своём меню рабочего стола (клавиша меню, Shift+F10)
    const bool wantMouse = menu_ || popup_ || desktop_, wantKeys = menu_ || desktop_;
    if (wantMouse && !mouse_) {
        mouse_ = SetWindowsHookExW(WH_MOUSE_LL, mouseProc, inst, 0);
        swallowed_ = 0; // без хука отпускания могли пройти мимо — старые отметки не в счёт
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

bool InputHooks::desktopAt(POINT pt) const {
    if (testDesktopAt) return testDesktopAt(pt);
    return desk::isDesktopWindow(WindowFromPoint(pt), desk::findWindows());
}

bool InputHooks::desktopKeys() const {
    if (testDesktopKeys) return testDesktopKeys();
    return desk::desktopHasKeyboard();
}

LRESULT CALLBACK InputHooks::mouseProc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && get().onMouse(wp, *reinterpret_cast<MSLLHOOKSTRUCT*>(lp))) return 1;
    return CallNextHookEx(nullptr, code, wp, lp);
}

LRESULT CALLBACK InputHooks::keyProc(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION && get().onKey(wp, *reinterpret_cast<KBDLLHOOKSTRUCT*>(lp))) return 1;
    return CallNextHookEx(nullptr, code, wp, lp);
}

bool InputHooks::testMouse(WPARAM wp, POINT pt) {
    MSLLHOOKSTRUCT m{};
    m.pt = pt;
    m.time = GetTickCount();
    return onMouse(wp, m);
}

bool InputHooks::testKey(WPARAM wp, DWORD vk) {
    KBDLLHOOKSTRUCT k{};
    k.vkCode = vk;
    k.time = GetTickCount();
    if (wp == WM_KEYUP || wp == WM_SYSKEYUP) k.flags = LLKHF_UP;
    return onKey(wp, k);
}

bool InputHooks::onMouse(WPARAM wp, const MSLLHOOKSTRUCT& m) {
    const bool injected = (m.flags & LLMHF_INJECTED) != 0;
    const LPARAM pt = MAKELPARAM((SHORT)m.pt.x, (SHORT)m.pt.y);
    const unsigned bit = buttonBit(wp);
    const bool down = wp == WM_LBUTTONDOWN || wp == WM_RBUTTONDOWN || wp == WM_MBUTTONDOWN || wp == WM_XBUTTONDOWN;
    if (menu_ && !stallBypass_ && stalled()) {
        // Интерфейс не отвечает — отпускаем мышь, чтобы не заблокировать всю систему
        stallBypass_ = true;
        TLOG("hooks: UI thread stalled, input released");
    }
    const bool menu = menu_ && !stallBypass_ && !injected;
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
    // открывается у курсора (как у Finder и Windows)
    if (wp == WM_RBUTTONDOWN && desktop_ && !injected && !stalled() && (GetAsyncKeyState(VK_SHIFT) & 0x8000) == 0 &&
        !(desktopBusy && desktopBusy()) && desktopAt(m.pt)) {
        swallowed_ |= kRight;
        rightDesktop_ = true;
        rightDown_ = m.pt;
        rightDrag_ = false;
        closeNativeMenus();
        if (menu_ || popup_) post(WM_APP_HOOK_MOUSE, wp, pt); // наше меню или окно (Пункт управления) закрывается, как от щелчка мимо
        post(WM_APP_DESKTOP_RCLICK, 0, pt);
        return true;
    }
    if (wp == WM_MOUSEMOVE) {
        if (rightDesktop_ && !rightDrag_ &&
            (std::abs(m.pt.x - rightDown_.x) > GetSystemMetrics(SM_CXDRAG) || std::abs(m.pt.y - rightDown_.y) > GetSystemMetrics(SM_CYDRAG)))
            rightDrag_ = true;
        if (menu && !movePending_.exchange(true)) post(WM_APP_HOOK_MOUSE, wp, pt);
        return false;
    }
    if (bit && !injected && (menu_ || popup_)) {
        post(WM_APP_HOOK_MOUSE, wp, pt);
        if (menu) {
            if (down) swallowed_ |= bit;
            return true; // пока открыто меню, нажатия принадлежат ему (как в macOS)
        }
    }
    return false;
}

bool InputHooks::onKey(WPARAM wp, const KBDLLHOOKSTRUCT& k) {
    if (k.flags & LLKHF_INJECTED) return false;
    const bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
    // Клавиша меню и Shift+F10 на рабочем столе — наше меню, как правый клик. Повтор при удержании и отпускание — тоже наши
    if (keySwallowed_ && k.vkCode == keySwallowed_) {
        if (!down) keySwallowed_ = 0;
        return true;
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
