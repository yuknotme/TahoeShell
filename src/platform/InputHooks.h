#pragma once
#include "common.h"
#include "core/Shelf.h"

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
    // Хуки — заново (снять и поставить, в потоке хуков). Windows молча снимает низкоуровневый хук, не уложившийся в
    // LowLevelHooksTimeout (пробуждение после сна, сильная нагрузка), а дескриптор остаётся — узнать об этом нельзя, и до
    // перезапуска оболочки Win+Shift+S, Alt+Tab, клавиши громкости уходили Windows. Зовётся по пробуждению и
    // разблокировке сеанса (App)
    void reinstall();

    // Открыто меню: кнопки мыши и клавиши (кроме модификаторов и Win) принадлежат меню
    void setMenuTracking(bool on);
    // Открыто всплывающее окно, которое закрывается кликом мимо: нужны нажатия кнопок
    void setPopupWatch(bool on);
    // Нужны движения мыши по всему экрану (Spotlight: повели мышью — выплывают кнопки режимов): WM_APP_HOOK_MOUSE с
    // WM_MOUSEMOVE, по одному в очереди; подложенные программами движения (самопроверка) — нет
    void setShelfShake(bool on);
    void setMoveWatch(bool on);
    // Правый клик по рабочему столу — своё меню вместо меню Windows (ui/DesktopMenu): нажатие и отпускание правой
    // кнопки над рабочим столом не доходят до Проводника, в поток интерфейса приходит WM_APP_DESKTOP_RCLICK
    // (wParam = 0, lParam — точка). Так же — клавиша меню и Shift+F10, когда клавиатура у рабочего стола (wParam = 1,
    // lParam — курсор). Shift+правый клик, занятый поток рабочего стола (desktopBusy) или зависший интерфейс — меню
    // Windows, как было; тогда в поток интерфейса — WM_APP_DESKTOP_RCLICK с wParam 2 (lParam: 1 — интерфейс не отвечал,
    // 2 — поток рабочего стола занят), только для журнала
    void setDesktopMenu(bool on);
    std::function<bool()> desktopBusy; // задать до setDesktopMenu(true); зовётся из потока хуков
    // Активные углы (биты 1, 2, 4, 8 — левый верхний, правый верхний, левый нижний, правый нижний): курсор упёрся в угол
    // монитора — WM_APP_HOT_CORNER (wParam — угол, lParam — 1), ушёл от него — lParam 0; снова сработает, когда уйдёт
    void setHotCorners(unsigned mask);
    // Верхний край монитора (автоскрытие строки меню): курсор упёрся в верх — WM_APP_TOP_EDGE (wParam 1, lParam — точка),
    // ушёл ниже на 2 px — wParam 0
    void setTopEdge(bool on);
    // Край экрана у Dock (InputHooks, а не окно Dock: окно под ним — развёрнутое на весь экран — перехватывало курсор
    // своей рамкой «растянуть», пользователь): зоны — экранные прямоугольники у края монитора. Курсор вошёл в зону —
    // WM_APP_DOCK_EDGE (wParam — номер зоны + 1, lParam — точка), ушёл из всех — wParam 0. Пусто — хук не нужен
    void setDockEdges(const std::vector<RECT>& zones);
    // Двойное нажатие на строку заголовка чужого окна — наше (WM_APP_TITLE_DBLCLK, lParam — окно), а не Windows
    void setTitleDoubleClick(bool on);
    // Щелчок по обоям без перетаскивания — WM_APP_WALLPAPER_CLICK (lParam — точка); значок ли там — решает поток
    // интерфейса (щелчок не проглатывается: Проводник снимает выделение, как обычно)
    void setWallpaperClick(bool on);
    // Сочетания Mission Control: клавиша или кнопка мыши → действие (WM_APP_SHORTCUT, wParam — действие 1…3).
    // Клавиша-модификатор одна (rshift…) срабатывает, когда её отпустили, ничего не нажав вместе с ней
    struct Shortcut {
        DWORD vk = 0;            // клавиша; для кнопки мыши — 0
        bool ctrl = false;       // нужен Ctrl (^↑, ^↓)
        bool modifierOnly = false;
        int mouse = 0;           // 1 — правая, 2 — средняя, 3 — X1, 4 — X2
        int action = 0;
    };
    void setShortcuts(std::vector<Shortcut> list);
    // Переключатель программ (ui/AppSwitcher): Alt+Tab — наш, переключатель Windows не появляется. Пока держат Alt —
    // Tab, Shift+Tab, ← →, ` (назад), Esc, Q, H тоже наши (остальные клавиши ничьи, как у Mac); отпустили Alt — Commit.
    // В поток интерфейса — WM_APP_SWITCHER (wParam — SwitcherKey)
    // Windows — ↑ или ↓: окна выбранной программы («Показать все окна»), переключатель закрывается, Alt больше не держим
    enum class SwitcherKey : WPARAM { Next = 1, Prev, Commit, Cancel, Quit, Hide, Windows };
    void setAppSwitcher(bool on);
    // «Остров»: отпускание Caps Lock и клавиш смены раскладки — WM_APP_KEYBOARD (wParam 1 — Caps Lock, 2 — проверить раскладку);
    // первая клавиша сочетания нажата — wParam 3 (запомнить раскладку до смены)
    void setIslandKeys(bool on);
    // Только живая проверка подсказок клавиатуры (--island-demo).
    void setIslandInjected(bool on) { islandInjected_ = on; }
    // Клавиши громкости и музыки — оболочке (индикатор громкости и медиа-панель Windows не появляются): нажатие глотается и
    // уходит в поток интерфейса — WM_APP_MEDIAKEY (wParam — VK, lParam — 1, если зажаты Alt и Shift: мелкий шаг, как ⌥⇧ у Mac).
    // Клавиши музыки глотаются, только пока есть что ими переключать (setMediaSession); интерфейс завис — всё уходит Windows
    void setMediaKeys(bool on);
    void setMediaSession(bool on) { mediaSession_ = on; }
    // «Снимок экрана» в острове: Win+Shift+S и Win+Shift+5, Print Screen — панель (WM_APP_CAPTURE_KEY, wParam 0); Win+Shift+4 —
    // сразу область (1); Win+Shift+3, Win+Print Screen — весь экран (2). «Ножницы» Windows их не получают; Win отпустят «пустым»
    // (клавиша 0xE8), чтобы не открылось меню «Пуск». Alt+Print Screen и Ctrl+… — Windows, как было
    void setCaptureKeys(bool on);
    // Идёт выбор снимка: Esc, Return и Пробел — наши (wParam 3, lParam — VK), пока не открыто меню
    void setCaptureSession(bool on);
    // «Джинн» (ui/GenieEffect::prepare): окно вот-вот свернут — анимацию Windows выключить заранее. В поток интерфейса —
    // WM_APP_MINIMIZE_SOON: wParam 0 — левое нажатие у правого верхнего угла окна (lParam — точка; кнопка ли это
    // «Свернуть», спросит поток интерфейса — WM_NCHITTEST), 2 — его отпускание, 1 — Win+↓ (сворачивает активное окно),
    // 3 — см. setGenieArmed. Ничего не глотается
    void setMinimizeWatch(bool on);
    // Активное окно, у которого анимации Windows выключены заранее (Dock::armMinimize). Двойное нажатие по нему (Windows
    // развернёт его по заголовку) и Win+↑ ← → (и Win+↓ у развёрнутого: вернёт обычный размер) — анимацию Windows включить
    // прямо здесь, раньше, чем Windows их разберёт, и сообщить потоку интерфейса: WM_APP_MINIMIZE_SOON, wParam 3,
    // lParam — окно
    void setGenieArmed(HWND window) { armed_ = window; }
    bool menuTracking() const { return menu_.load(); }
    struct MenuPointer {UINT message=0;POINT point{};bool opener=false,popup=false;};
    MenuPointer takeMenuPointer(WPARAM wp,LPARAM lp);

    // Поток интерфейса разобрал событие (для страховки от зависания)
    void acknowledge();
    // Движение разобрано — можно присылать следующее (движения не копятся в очереди)
    void moveConsumed() { movePending_.store(false); }

    // Самопроверка: событие мыши или клавиши «как от человека» через ту же логику, что у хуков (true — проглочено).
    // testDesktopAt / testDesktopKeys подменяют вопросы «под курсором рабочий стол?» и «клавиатура у рабочего стола?»
    // (зовётся из потока интерфейса — только пока человек не трогает мышь)
    bool testMouse(WPARAM wp, POINT pt);
    bool testKey(WPARAM wp, DWORD vk, bool alt = false); // alt — Alt держат (флаг LLKHF_ALTDOWN, как у настоящего)
    bool testStalled() const { return stalled(); }        // страховка сочла интерфейс зависшим (клавиши уходят Windows)
    std::function<bool(POINT)> testDesktopAt;
    std::function<bool()> testDesktopKeys;

private:
    friend struct PointerTestPeer;
    InputHooks() = default;
    bool softwareMouse(WPARAM wp,const MSLLHOOKSTRUCT& m);
    std::atomic<uint32_t> menuEpoch_{1};
    std::atomic<LPARAM> menuPoint_{0};
    std::atomic<bool> menuMovePosted_{false};
    uint32_t menuPress_[2]{}; // owned down, per left/right button, independent of hardware
    unsigned openerPress_=0;
    static LRESULT CALLBACK mouseProc(int code, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK keyProc(int code, WPARAM wp, LPARAM lp);
    bool handleMouse(WPARAM wp, const MSLLHOOKSTRUCT& m); // true — проглотить; отпускание прошедшего нажатия — пропустить
    bool onMouse(WPARAM wp, const MSLLHOOKSTRUCT& m);
    bool onKey(WPARAM wp, const KBDLLHOOKSTRUCT& k);
    int switcherKey(WPARAM wp, const KBDLLHOOKSTRUCT& k); // −1 — не переключателя; 0 — пропустить; 1 — проглотить
    bool desktopAt(POINT pt) const;
    bool desktopKeys() const;
    void threadMain();
    void updateHooks(); // в потоке хуков
    void reinstallHooks(); // в потоке хуков (reinstall)
    void post(UINT msg, WPARAM wp, LPARAM lp);
    bool stalled() const;

    HWND target_ = nullptr;
    std::thread thread_;
    DWORD threadId_ = 0;
    HHOOK mouse_ = nullptr, key_ = nullptr;
    std::atomic<bool> shakeEnabled_{false};
    shelf::Shake shake_;
    std::atomic<bool> menu_{false}, popup_{false}, movePending_{false}, desktop_{false}, moves_{false};
    std::atomic<unsigned> corners_{0};
    std::atomic<bool> topEdge_{false};
    bool topIn_ = false;
    std::mutex dockEdgesMutex_;
    std::vector<RECT> dockEdges_;       // под dockEdgesMutex_
    std::atomic<bool> dockEdgesOn_{false};
    std::atomic<int> dockEdgeIn_{-1};   // зона, в которой курсор (−1 — ни в какой); новые зоны — заново (setDockEdges)
    std::mutex shortcutsMutex_;
    std::vector<Shortcut> shortcuts_;   // под shortcutsMutex_
    std::atomic<bool> keyShortcuts_{false}, mouseShortcuts_{false};
    DWORD modPending_ = 0;              // только поток хуков: нажат модификатор-сочетание, других клавиш ещё не было
    unsigned shortcutSwallowed_ = 0;    // кнопка мыши сочетания: её отпускание тоже наше
    std::atomic<bool> title_{false}, wallpaper_{false};
    std::atomic<bool> switcher_{false}, minimize_{false}, islandKeys_{false}, mediaKeys_{false}, mediaSession_{false};
    std::atomic<bool> islandInjected_{false};
    std::atomic<bool> captureKeys_{false}, captureSession_{false};
    int captureKey(WPARAM wp, const KBDLLHOOKSTRUCT& k); // −1 — не снимка; 0 — пропустить; 1 — проглотить
    std::atomic<HWND> armed_{nullptr};
    void letWindowsAnimate(HWND window); // поток хуков: анимации Windows у окна — включить, интерфейсу — wParam 3
    bool switching_ = false;            // только поток хуков: Alt+Tab нажали, Alt ещё держат
    bool minPress_ = false;             // только поток хуков: нажатие у кнопок окна ушло в интерфейс, ждём отпускания
    bool testing_ = false;              // событие от самопроверки: ничего не подкладывать в систему
    // Только поток хуков: угол, в котором курсор (−1 — ни в каком), и где он в него вошёл; прошлое левое нажатие (для
    // двойного); левое нажатие на обоях
    int cornerIn_ = -1;
    POINT cornerPt_{};
    DWORD lastLeftTime_ = 0;
    POINT lastLeft_{};
    bool wallDown_ = false;
    POINT wallDownPt_{};
    // Только поток хуков: кнопки, чьё нажатие проглочено (биты kLeft…), — их отпускание тоже наше; где нажата правая
    // на рабочем столе и повели ли мышь (тогда отпускание над пунктом меню выбирает его); клавиша меню, ушедшая нам
    unsigned swallowed_ = 0;
    unsigned passed_ = 0;       // кнопки, чьё нажатие ушло окну, — их отпускание тоже ему (handleMouse)
    bool rightDesktop_ = false; // правое нажатие — правый клик по рабочему столу (а не щелчок в меню или мимо него)
    POINT rightDown_{};
    bool rightDrag_ = false;
    DWORD keySwallowed_ = 0;
    std::atomic<bool> stallBypass_{false};      // страховка сработала: ничего не глотаем до следующего меню
    std::atomic<ULONGLONG> oldestUnacked_{0};   // время самого старого неразобранного события, мс
    static constexpr ULONGLONG stallMs = 1500;
};

} // namespace tahoe
