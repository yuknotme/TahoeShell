#pragma once
// Общее для оболочки (src/platform/MinimizeGate) и крючка в чужих программах (hook/MinimizeHook.cpp → TahoeHook.dll,
// TahoeHook32.dll; ставят его hook/Host.cpp → TahoeHookHost.exe, TahoeHookHost32.exe). Только имена и числа: крючок
// живёт в чужом процессе и ничего, кроме Windows, не знает
#include <windows.h>

namespace tahoehook {

// Окно-сообщение оболочки (HWND_MESSAGE, поток окон): ему крючок задаёт вопрос «окно вот-вот свернут»
constexpr wchar_t kGateClass[] = L"TahoeShell.MinimizeGate";
// RegisterWindowMessage: wParam — окно, lParam — команда ShowWindow (| kForeignFlag). Отвечает оболочка — Reply
constexpr wchar_t kMinimizingMessage[] = L"TahoeShell.Minimizing";
// Окно сворачивает другой процесс (Проводник — Win+D): анимации DWM окна крючку вовремя не выключить (из другого процесса
// это действует через ~0.2 с) — картинку стоит ставить, только если они у окна уже выключены (активное окно)
constexpr LPARAM kForeignFlag = 0x10000;
// Процедура крючка в TahoeHook(32).dll (GetProcAddress)
constexpr char kHookProc[] = "tahoeCbt";

enum Reply : LRESULT {
    kLeave = 0,             // ничего не менять (окно сворачивает оболочка сама — «Скрыть»)
    kPictureUp = 1,         // картинка окна уже на экране: анимации DWM окна выключить — исчезнет под картинкой
    kLetWindowsAnimate = 2, // картинки нет: анимации включить — окно уведёт Windows («Масштабирование» в Dock)
};

// Дольше программа ответа не ждёт (зависшая оболочка — SMTO_ABORTIFHUNG ещё раньше). Обычно ответ — за кадр-два:
// картинка ставится и дожидается композитора (DwmFlush)
constexpr UINT kGateTimeoutMs = 250;

// Задание планировщика: помощник с правами администратора (крючок в программы администратора)
constexpr wchar_t kElevatedTask[] = L"TahoeShell Elevated";

} // namespace tahoehook
