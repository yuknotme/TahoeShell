#include "platform/InputHooks.h"
#include "core/Log.h"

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
    const bool wantMouse = menu_ || popup_, wantKeys = menu_.load();
    if (wantMouse && !mouse_) mouse_ = SetWindowsHookExW(WH_MOUSE_LL, mouseProc, inst, 0);
    if (!wantMouse && mouse_) {
        UnhookWindowsHookEx(mouse_);
        mouse_ = nullptr;
    }
    if (wantKeys && !key_) key_ = SetWindowsHookExW(WH_KEYBOARD_LL, keyProc, inst, 0);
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

LRESULT CALLBACK InputHooks::mouseProc(int code, WPARAM wp, LPARAM lp) {
    InputHooks& self = get();
    if (code == HC_ACTION) {
        auto* m = reinterpret_cast<MSLLHOOKSTRUCT*>(lp);
        const bool injected = (m->flags & LLMHF_INJECTED) != 0;
        const LPARAM pt = MAKELPARAM((SHORT)m->pt.x, (SHORT)m->pt.y);
        const bool button = wp == WM_LBUTTONDOWN || wp == WM_LBUTTONUP || wp == WM_RBUTTONDOWN || wp == WM_RBUTTONUP ||
                            wp == WM_MBUTTONDOWN || wp == WM_MBUTTONUP || wp == WM_XBUTTONDOWN || wp == WM_XBUTTONUP;
        if (self.menu_ && !self.stallBypass_ && self.stalled()) {
            // Интерфейс не отвечает — отпускаем мышь, чтобы не заблокировать всю систему
            self.stallBypass_ = true;
            TLOG("hooks: UI thread stalled, input released");
        }
        const bool menu = self.menu_ && !self.stallBypass_ && !injected;
        if (wp == WM_MOUSEMOVE) {
            if (menu && !self.movePending_.exchange(true)) self.post(WM_APP_HOOK_MOUSE, wp, pt);
        } else if (button && !injected && (self.menu_ || self.popup_)) {
            self.post(WM_APP_HOOK_MOUSE, wp, pt);
            if (menu) return 1; // пока открыто меню, нажатия принадлежат ему (как в macOS)
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

LRESULT CALLBACK InputHooks::keyProc(int code, WPARAM wp, LPARAM lp) {
    InputHooks& self = get();
    if (code == HC_ACTION && self.menu_ && !self.stallBypass_) {
        auto* k = reinterpret_cast<KBDLLHOOKSTRUCT*>(lp);
        if (!(k->flags & LLKHF_INJECTED)) {
            const bool down = wp == WM_KEYDOWN || wp == WM_SYSKEYDOWN;
            switch (k->vkCode) {
            case VK_SHIFT: case VK_LSHIFT: case VK_RSHIFT: case VK_CONTROL: case VK_LCONTROL: case VK_RCONTROL:
            case VK_MENU: case VK_LMENU: case VK_RMENU:
                break;
            case VK_LWIN: case VK_RWIN:
                if (down) self.post(WM_APP_HOOK_KEY, k->vkCode, 1); // меню закроется, клавиша уйдёт Windows
                break;
            default:
                if (self.stalled()) {
                    self.stallBypass_ = true;
                    TLOG("hooks: UI thread stalled, keyboard released");
                    break;
                }
                if (down) self.post(WM_APP_HOOK_KEY, k->vkCode, 1);
                return 1; // пока меню открыто, клавиши принадлежат меню
            }
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

} // namespace tahoe
