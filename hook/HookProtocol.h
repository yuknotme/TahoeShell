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
// Процедуры крючков в TahoeHook(32).dll (GetProcAddress): WH_CBT и WH_CALLWNDPROC
constexpr char kHookProc[] = "tahoeCbt";
constexpr char kWndHookProc[] = "tahoeCallWnd";

enum Reply : LRESULT {
    kLeave = 0,             // ничего не менять (окно сворачивает оболочка сама — «Скрыть»)
    kPictureUp = 1,         // картинка окна уже на экране: анимации DWM окна выключить — исчезнет под картинкой
    kLetWindowsAnimate = 2, // картинки нет: анимации включить — окно уведёт Windows («Масштабирование» в Dock)
};

// Окно вот-вот появится или исчезнет (открытие и закрытие, как у Mac): RegisterWindowMessage, wParam — окно, lParam — Transition.
// Ответ — TransitionReply или больше: столько мс окно спрятано (DWMWA_CLOAK в своём процессе), а оболочка показывает его
// живую картинку (ui/WindowTransition). Больше kTransitionMaxMs окно не прячем, что бы ни ответили
constexpr wchar_t kTransitionMessage[] = L"TahoeShell.WindowTransition";
enum Transition : LPARAM { kOpening=1, kClosing=2, kMaximizing=3, kRestoring=4 };
constexpr wchar_t kResizeEnabled[] = L"TahoeShell.ResizeAnimation";
constexpr wchar_t kOwnedCloak[] = L"TahoeShell.OwnedCloak";
enum TransitionReply : LRESULT {
    kTransitionLeave = 0, // ничего не менять
    kTransitionNone = 1,  // без анимации, и без анимации Windows: окно появляется или исчезает сразу
};
constexpr LRESULT kTransitionMaxMs = 450;
// Свойство окна: анимация открытия доиграла раньше срока — окно можно вернуть. Не вышло (окно администратора) — вернётся по сроку
constexpr wchar_t kRevealProp[] = L"TahoeShell.Reveal";
// Показ окна ждёт ответа — долго ждать нельзя: окно просто появится без анимации
constexpr UINT kTransitionTimeoutMs = 60;

// Дольше программа ответа не ждёт (зависшая оболочка — SMTO_ABORTIFHUNG ещё раньше). Обычно ответ — за кадр-два:
// картинка ставится и дожидается композитора (DwmFlush)
constexpr UINT kGateTimeoutMs = 250;

// Задание планировщика: помощник с правами администратора (крючок в программы администратора)
constexpr wchar_t kElevatedTask[] = L"TahoeShell Elevated";

// «Снимок экрана» в острове над окнами администратора. Хук клавиатуры оболочки (обычные права) их нажатий не видит — Windows
// не пускает (UIPI), и Win+Shift+S над Диспетчером задач уходил «Ножницам». Помощник администратора (64-битный) держит свой
// хук клавиатуры и, пока впереди окно администратора, берёт сочетания снимка себе и сообщает шлюзу (PostMessage):
// RegisterWindowMessage, wParam — что (0 панель, 1 область, 2 весь экран, 3 клавиша панели, 4 активное окно, 5 прошлая
// область), lParam — VK. Что брать — свойство
// шлюза kCaptureProp (CaptureFlags): сочетания у оболочки; идёт выбор снимка (Esc, Return, Пробел)
constexpr wchar_t kCaptureKeyMessage[] = L"TahoeShell.CaptureKey";
constexpr wchar_t kCaptureProp[] = L"TahoeShell.CaptureKeys";
enum CaptureFlags : UINT_PTR { kCaptureKeysOn = 1, kCaptureSessionOn = 2 };

// Заряд трекпада Apple (драйвер MagicTrackpad2ForWindows): его канал по USB (\\.\pipe\AmtPtpControlPanelUsbUmInterface) и
// устройство по Bluetooth (\\.\AmtPtpControlDeviceUm) открыты только администратору — спрашивает помощник администратора.
// Оболочка просит событием kBatteryRequestEvent (создаёт его сама вместе со шлюзом), помощник отвечает шлюзу (PostMessage):
// RegisterWindowMessage, wParam — заряд 0…100 или kBatteryNone (трекпада нет), lParam — BatterySource
constexpr wchar_t kBatteryMessage[] = L"TahoeShell.TrackpadBattery";
constexpr wchar_t kBatteryRequestEvent[] = L"Local\\TahoeShell.TrackpadBatteryRequest";
constexpr WPARAM kBatteryNone = 0xFFFF;
enum BatterySource : LPARAM { kBatteryUnknown = 0, kBatteryUsb = 1, kBatteryBluetooth = 2 };

} // namespace tahoehook
