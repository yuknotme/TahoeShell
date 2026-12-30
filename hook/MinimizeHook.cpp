// TahoeHook.dll (TahoeHook32.dll) — крючок WH_CBT на потоки окон программ (ставят его TahoeHookHost-ы, hook/Host.cpp).
//
// [M] Windows убирает свёрнутое окно с экрана раньше любого события, которое видно снаружи (--genie-lab: событие через
// 3–4 мс, окна на экране нет уже через 7–10). Поэтому «вот-вот свернут» оболочка угадывала заранее — по нажатию кнопки,
// Win+↓, своим командам, — а меню заголовка, Win+D, программа сама сворачивались без предупреждения, и окно мигало
// (видео пользователя). HCBT_MINMAX Windows зовёт в потоке окна ДО сворачивания: здесь крючок спрашивает оболочку
// синхронно (окно ждёт ответа), та ставит картинку окна на его место и дожидается композитора. Ответ «картинка на
// экране» — анимации DWM окна выключаем здесь же: в своём процессе это действует сразу, на это же сворачивание
// (прототип 29.10.2026: окно исчезает за 12–17 мс без растворения, иначе растворяется ~130 мс). «Картинки нет» —
// включаем, и окно уводит Windows своей анимацией. Мигания нет ни так, ни так.
//
// Открытие и закрытие окна (ui/WindowTransition): [M] Mac ведёт окно в 0.98 размера — настоящее окно Windows масштабировать
// нельзя, но его можно спрятать (DWMWA_CLOAK — только из своего процесса, поэтому здесь), а оболочка показывает на его месте
// живую картинку (эскиз DWM). Перед показом — WM_WINDOWPOSCHANGING с SWP_SHOWWINDOW (крючок WH_CALLWNDPROC), перед закрытием —
// HCBT_DESTROYWND, перед скрытием — SWP_HIDEWINDOW (Discord и Chromium прячут окно раньше, чем закрыть). Прячем на ответ
// оболочки, и время вышло — окно видно, что бы ни случилось с оболочкой: снимает прятанье свой поток (unhide), он не ждёт
// ни поток окна, ни оболочку. Эскиз жив, только пока живо само окно, поэтому закрытие ждёт конца анимации здесь же: программа
// закрывается на ~0.13 с позже, и этого не видно — её окна на экране уже нет.
//
// Живёт в чужом процессе: только Windows, никаких исключений, ничего не держит
#include <windows.h>
#include <dwmapi.h>
#include "HookProtocol.h"
#include "WindowKind.h"

namespace {

UINT g_message = 0, g_transition = 0;
using tahoehook::kOwnedCloak;
constexpr wchar_t kClosingSeen[] = L"TahoeShell.ClosingSeen";

bool minimizing(int cmd) {
    return cmd == SW_MINIMIZE || cmd == SW_SHOWMINIMIZED || cmd == SW_SHOWMINNOACTIVE || cmd == SW_FORCEMINIMIZE;
}

HWND gateWindow() { return FindWindowExW(HWND_MESSAGE, nullptr, tahoehook::kGateClass, nullptr); }

// Окно, у которого есть что анимировать: верхнего уровня, не панель инструментов и не всплывающее без рамки (меню, подсказки).
// Своя рамка Electron, Telegram и Steam — без WS_CAPTION, но растягивается или с кнопками; оболочка проверит остальное
bool transitionWindow(HWND hwnd) {
    const LONG_PTR style = GetWindowLongPtrW(hwnd, GWL_STYLE), ex = GetWindowLongPtrW(hwnd, GWL_EXSTYLE);
    if ((style & WS_CHILD) || (ex & (WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE)) || !tahoehook::desktopRoot(hwnd)) return false;
    return (style & WS_CAPTION) == WS_CAPTION || (style & (WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX));
}

bool setCloak(HWND hwnd, BOOL on) { return SUCCEEDED(DwmSetWindowAttribute(hwnd, DWMWA_CLOAK, &on, sizeof(on))); }

// Снимаем только своё скрытие. HWND может успеть перейти другому окну, а та же программа
// может открыть прежнее окно сразу после сворачивания в трей.
// Владелец операции снимается последним. Иначе повторный SW_SHOW успевает
// между RemoveProp и обработкой FALSE в DWM и окно остаётся невидимым.
void restoreOwned(HWND hwnd,HANDLE token,bool verify=false) {
    if (!token || GetPropW(hwnd,kOwnedCloak)!=token) return;
    for (int n=0;n<5;++n) {
        if (GetPropW(hwnd,kOwnedCloak)!=token) return;
        const bool ok=setCloak(hwnd,FALSE);
        if (!verify) break;
        // Только в страховочном потоке, никогда в UI программы. Даже после S_OK
        // у композитора может оставаться предыдущее состояние скрытого окна.
        Sleep(16);
        if (GetPropW(hwnd,kOwnedCloak)!=token) return;
        DWORD mask=0;
        const HRESULT hr=DwmGetWindowAttribute(hwnd,DWMWA_CLOAKED,&mask,sizeof(mask));
        if (ok && (FAILED(hr) || !(mask&DWM_CLOAKED_APP))) break;
    }
    if (GetPropW(hwnd,kOwnedCloak)==token) {
        RemovePropW(hwnd,tahoehook::kRevealProp);
        RemovePropW(hwnd,kOwnedCloak);
    }
}

void revealEarly(HWND hwnd) {
    if (HANDLE token=GetPropW(hwnd,kOwnedCloak)) {
        SetPropW(hwnd,tahoehook::kRevealProp,token);
        setCloak(hwnd,FALSE);
    }
}

bool cloaked(HWND hwnd) {
    DWORD c = 0;
    return SUCCEEDED(DwmGetWindowAttribute(hwnd, DWMWA_CLOAKED, &c, sizeof(c))) && c != 0;
}

struct Unhide {
    HWND hwnd;
    DWORD ms;
    bool closing;
    HANDLE token; // номер операции, не адрес памяти процесса
    HMODULE self; // библиотеку держит сам поток: пока он спит, Windows может её выгрузить (снятие крючка)
};

// Снять прятанье: через ms или раньше, когда оболочка скажет (открытие ждёт, пока программа дорисует окно, — сколько, заранее не
// известно), а у закрытия — ещё и когда окна уже нет на экране (иначе оно мелькнуло бы между концом анимации и скрытием).
// Спрятанное окно без этого потока осталось бы невидимым навсегда
DWORD WINAPI unhideThread(void* param) {
    const Unhide u = *static_cast<Unhide*>(param);
    if (u.closing) {
        Sleep(u.ms);
    } else {
        for (const ULONGLONG end = GetTickCount64() + u.ms; GetTickCount64() < end && GetPropW(u.hwnd,kOwnedCloak)==u.token && GetPropW(u.hwnd,tahoehook::kRevealProp)!=u.token;) Sleep(2);
    }
    for (int i = 0; u.closing && i < 60 && GetPropW(u.hwnd,kOwnedCloak) == u.token &&
        GetPropW(u.hwnd,tahoehook::kRevealProp)!=u.token && IsWindowVisible(u.hwnd); ++i) Sleep(5);
    restoreOwned(u.hwnd,u.token,true);
    HeapFree(GetProcessHeap(),0,param);
    FreeLibraryAndExitThread(u.self, 0);
}

// Спрятать окно на ms и запустить поток, который вернёт его. Поток не запустился — не прячем
bool hideFor(HWND hwnd, DWORD ms, bool closing) {
    auto* u = static_cast<Unhide*>(HeapAlloc(GetProcessHeap(), 0, sizeof(Unhide)));
    if (!u) return false;
    HMODULE self = nullptr;
    if (!GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS, reinterpret_cast<LPCWSTR>(&unhideThread), &self)) {
        HeapFree(GetProcessHeap(), 0, u);
        return false;
    }
    static volatile LONG next = 0;
    DWORD id = (DWORD)InterlockedIncrement(&next);
    if (!id) id=(DWORD)InterlockedIncrement(&next);
    const HANDLE token = reinterpret_cast<HANDLE>((UINT_PTR)id);
    *u = Unhide{hwnd, ms, closing, token, self};
    RemovePropW(hwnd, tahoehook::kRevealProp);
    if (!SetPropW(hwnd,kOwnedCloak,token) || !setCloak(hwnd,TRUE)) {
        if (GetPropW(hwnd,kOwnedCloak) == token) RemovePropW(hwnd,kOwnedCloak);
        FreeLibrary(self);
        HeapFree(GetProcessHeap(),0,u);
        return false;
    }
    HANDLE t = CreateThread(nullptr, 0, unhideThread, u, 0, nullptr);
    if (!t) {
        restoreOwned(hwnd,token);
        FreeLibrary(self);
        HeapFree(GetProcessHeap(), 0, u);
        return false;
    }
    CloseHandle(t);
    return true;
}

// Ждать, отвечая на присланные окну сообщения: так же ждёт SendMessageTimeout. Иначе оболочка, спросив окно, ждала бы вместе с ним
void waitAnswering(DWORD ms) {
    const ULONGLONG end = GetTickCount64() + ms;
    for (;;) {
        const ULONGLONG now = GetTickCount64();
        if (now >= end) return;
        if (MsgWaitForMultipleObjects(0, nullptr, FALSE, (DWORD)(end - now), QS_SENDMESSAGE) == WAIT_OBJECT_0) {
            MSG m;
            PeekMessageW(&m, nullptr, 0, 0, PM_NOREMOVE | PM_QS_SENDMESSAGE);
        }
    }
}

void setTransitions(HWND hwnd, BOOL off) { DwmSetWindowAttribute(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof(off)); }

void transition(HWND hwnd, tahoehook::Transition what) {
    // Уже спрятано (нами, оболочкой, другой рабочий стол) — не наше дело
    if (!transitionWindow(hwnd)) return;
    if (what == tahoehook::kOpening && RemovePropW(hwnd,kClosingSeen)) revealEarly(hwnd);
    if (GetPropW(hwnd,kOwnedCloak) || cloaked(hwnd) || (what == tahoehook::kClosing && GetPropW(hwnd,kClosingSeen))) return;
    HWND gate = gateWindow();
    if (!gate) return;
    const bool resize=what==tahoehook::kMaximizing || what==tahoehook::kRestoring;
    if (resize && !GetPropW(gate,tahoehook::kResizeEnabled)) return;
    if (!g_transition) g_transition = RegisterWindowMessageW(tahoehook::kTransitionMessage);
    DWORD_PTR reply = tahoehook::kTransitionLeave;
    if (!SendMessageTimeoutW(gate, g_transition, reinterpret_cast<WPARAM>(hwnd), what, SMTO_NORMAL | SMTO_ABORTIFHUNG,
                             tahoehook::kTransitionTimeoutMs, &reply) ||
        reply == tahoehook::kTransitionLeave)
        return;
    if (what == tahoehook::kClosing) SetPropW(hwnd,kClosingSeen,reinterpret_cast<HANDLE>(1));
    if (!resize) setTransitions(hwnd, TRUE);
    if (reply == tahoehook::kTransitionNone) return;
    const DWORD ms = (DWORD)(reply < (DWORD_PTR)tahoehook::kTransitionMaxMs ? reply : tahoehook::kTransitionMaxMs);
    if (hideFor(hwnd, ms, what == tahoehook::kClosing) && what == tahoehook::kClosing) waitAnswering(ms);
}

} // namespace

// Имя без украшений и в 32-битной сборке (_tahoeCbt@12) — TahoeHook.def
extern "C" LRESULT CALLBACK tahoeCbt(int code, WPARAM wp, LPARAM lp) {
    if (code == HCBT_MINMAX && minimizing(LOWORD(lp))) {
        HWND hwnd = reinterpret_cast<HWND>(wp);
        // Только окно верхнего уровня, которое сейчас на экране (дочерние «сворачиваются» внутри своих окон — MDI)
        if (IsWindowVisible(hwnd) && !IsIconic(hwnd) && GetAncestor(hwnd, GA_ROOT) == hwnd) {
            if (!g_message) g_message = RegisterWindowMessageW(tahoehook::kMinimizingMessage);
            if (HWND gate = gateWindow()) {
                // Сворачивают чужое окно (Проводник — Win+D): анимации окна отсюда вовремя не выключить — оболочке сказать
                DWORD pid = 0;
                GetWindowThreadProcessId(hwnd, &pid);
                const bool foreign = pid != GetCurrentProcessId();
                const LPARAM what = LOWORD(lp) | (foreign ? tahoehook::kForeignFlag : 0);
                DWORD_PTR reply = tahoehook::kLeave;
                // Без SMTO_BLOCK: пока ждём, поток окна отвечает на присланные ему сообщения (оболочка спрашивает окно)
                if (SendMessageTimeoutW(gate, g_message, wp, what, SMTO_NORMAL | SMTO_ABORTIFHUNG, tahoehook::kGateTimeoutMs, &reply) &&
                    reply != tahoehook::kLeave && !foreign) {
                    BOOL off = reply == tahoehook::kPictureUp;
                    DwmSetWindowAttribute(hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &off, sizeof(off));
                }
            }
        }
    } else if (code==HCBT_MINMAX) {
        // Geometry changes are opt-in. Exclude restoring a minimized window:
        // the Dock already owns that transition.
        HWND hwnd=reinterpret_cast<HWND>(wp);
        DWORD pid=0;
        if (GetWindowThreadProcessId(hwnd,&pid) && pid==GetCurrentProcessId() &&
            IsWindowVisible(hwnd) && !IsIconic(hwnd) && (GetWindowLongPtrW(hwnd,GWL_STYLE)&WS_MAXIMIZEBOX)) {
            const auto cmd=LOWORD(lp);
            if (cmd==SW_MAXIMIZE && !IsZoomed(hwnd)) transition(hwnd,tahoehook::kMaximizing);
            if ((cmd==SW_RESTORE || cmd==SW_SHOWNORMAL) && IsZoomed(hwnd)) transition(hwnd,tahoehook::kRestoring);
        }
    } else if (code == HCBT_DESTROYWND) {
        HWND hwnd = reinterpret_cast<HWND>(wp);
        if (IsWindowVisible(hwnd) && !IsIconic(hwnd)) transition(hwnd, tahoehook::kClosing);
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

// WM_WINDOWPOSCHANGING приходит и от ShowWindow, и от SetWindowPos, пока окно ещё не появилось и не исчезло
extern "C" LRESULT CALLBACK tahoeCallWnd(int code, WPARAM wp, LPARAM lp) {
    if (code == HC_ACTION) {
        const auto* c = reinterpret_cast<const CWPSTRUCT*>(lp);
        if (c->message == WM_SHOWWINDOW && c->wParam && RemovePropW(c->hwnd,kClosingSeen))
            revealEarly(c->hwnd);
        if (c->message == WM_NCDESTROY) {
            RemovePropW(c->hwnd,kClosingSeen);
            RemovePropW(c->hwnd,kOwnedCloak);
            RemovePropW(c->hwnd,tahoehook::kRevealProp);
        }
        if (c->message == WM_WINDOWPOSCHANGING && c->lParam) {
            const UINT flags = reinterpret_cast<const WINDOWPOS*>(c->lParam)->flags;
            if ((flags & SWP_SHOWWINDOW) && !IsWindowVisible(c->hwnd)) transition(c->hwnd, tahoehook::kOpening);
            else if ((flags & SWP_HIDEWINDOW) && IsWindowVisible(c->hwnd) && !IsIconic(c->hwnd)) transition(c->hwnd, tahoehook::kClosing);
        }
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

// DisableThreadLibraryCalls — нельзя: CRT собрана в библиотеку (статически), ей нужны уведомления о потоках
BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
