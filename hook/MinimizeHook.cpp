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
// Живёт в чужом процессе: только Windows, никаких исключений и памяти из кучи, ничего не держит
#include <windows.h>
#include <dwmapi.h>
#include "HookProtocol.h"

namespace {

UINT g_message = 0;

bool minimizing(int cmd) {
    return cmd == SW_MINIMIZE || cmd == SW_SHOWMINIMIZED || cmd == SW_SHOWMINNOACTIVE || cmd == SW_FORCEMINIMIZE;
}

} // namespace

// Имя без украшений и в 32-битной сборке (_tahoeCbt@12) — TahoeHook.def
extern "C" LRESULT CALLBACK tahoeCbt(int code, WPARAM wp, LPARAM lp) {
    if (code == HCBT_MINMAX && minimizing(LOWORD(lp))) {
        HWND hwnd = reinterpret_cast<HWND>(wp);
        // Только окно верхнего уровня, которое сейчас на экране (дочерние «сворачиваются» внутри своих окон — MDI)
        if (IsWindowVisible(hwnd) && !IsIconic(hwnd) && GetAncestor(hwnd, GA_ROOT) == hwnd) {
            if (!g_message) g_message = RegisterWindowMessageW(tahoehook::kMinimizingMessage);
            if (HWND gate = FindWindowExW(HWND_MESSAGE, nullptr, tahoehook::kGateClass, nullptr)) {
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
    }
    return CallNextHookEx(nullptr, code, wp, lp);
}

// DisableThreadLibraryCalls — нельзя: CRT собрана в библиотеку (статически), ей нужны уведомления о потоках
BOOL WINAPI DllMain(HINSTANCE, DWORD, LPVOID) { return TRUE; }
