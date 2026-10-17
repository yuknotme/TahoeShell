#pragma once
#include "common.h"

#include <thread>

namespace tahoe {

// Глобальные хуки мыши и клавиатуры (WH_MOUSE_LL / WH_KEYBOARD_LL) в отдельном потоке.
//
// Зачем отдельный поток: пока стоит низкоуровневый хук, Windows ждёт его ответа на КАЖДОЕ движение
// и нажатие во всей системе. Если хук живёт в потоке интерфейса, а тот на мгновение занят (пересылка
// значков трея Проводнику, сборка меню приложения, драйвер), мышь «умирает» во всех программах.
// Здесь поток хуков ничем, кроме хуков, не занят: решение «проглотить или пропустить» он принимает
// сам по атомарным флагам, а сами события пересылает в поток интерфейса через PostMessage.
//
// Страховка: если поток интерфейса не разбирает присланные события дольше stallMs, хук перестаёт
// глотать нажатия — клики снова доходят до программ, даже если TahoeShell завис.
class InputHooks {
public:
    static InputHooks& get();

    // target — окно потока интерфейса: ему приходят WM_APP_HOOK_MOUSE (wParam = WM_LBUTTONDOWN…,
    // lParam = экранная точка) и WM_APP_HOOK_KEY (wParam = vk, lParam = 1 при нажатии)
    void start(HWND target);
    void stop();

    // Открыто меню: кнопки мыши и клавиши (кроме модификаторов и Win) принадлежат меню
    void setMenuTracking(bool on);
    // Открыто всплывающее окно, которое закрывается кликом мимо: нужны нажатия кнопок
    void setPopupWatch(bool on);
    bool menuTracking() const { return menu_.load(); }

    // Поток интерфейса разобрал событие (для страховки от зависания)
    void acknowledge();
    // Движение разобрано — можно присылать следующее (движения не копятся в очереди)
    void moveConsumed() { movePending_.store(false); }

private:
    InputHooks() = default;
    static LRESULT CALLBACK mouseProc(int code, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK keyProc(int code, WPARAM wp, LPARAM lp);
    void threadMain();
    void updateHooks(); // в потоке хуков
    void post(UINT msg, WPARAM wp, LPARAM lp);
    bool stalled() const;

    HWND target_ = nullptr;
    std::thread thread_;
    DWORD threadId_ = 0;
    HHOOK mouse_ = nullptr, key_ = nullptr;
    std::atomic<bool> menu_{false}, popup_{false}, movePending_{false};
    std::atomic<bool> stallBypass_{false};      // страховка сработала: ничего не глотаем до следующего меню
    std::atomic<ULONGLONG> oldestUnacked_{0};   // время самого старого неразобранного события, мс
    static constexpr ULONGLONG stallMs = 1500;
};

} // namespace tahoe
