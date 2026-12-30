#pragma once
#include "common.h"
#include "platform/AppIdentity.h"

#include <set>

namespace tahoe {

struct TrackedWindow {
    HWND hwnd = nullptr;
    AppIdentity app;
    bool minimized = false;
    // Порядок появления (больше — новее). Окнам, что были до запуска оболочки, — по порядку окон снизу вверх (верхнее
    // считается новее): когда окно создано, Windows не говорит
    uint64_t created = 0;
    DWORD ownerPid = 0, ownerTid = 0;
};

// Список окон «как на панели задач» (правила Alt+Tab). Источники событий:
// shell hook (создание/уничтожение/вспышка окна) и WinEvent (фокус, сворачивание, cloak).
// Никаких таймеров: пересканируем только по событию, не чаще одного раза за пачку сообщений.
class WindowTracker {
public:
    bool start(HWND messageWindow);
    void stop();
    // Вызывать из оконной процедуры messageWindow; true — сообщение обработано.
    bool handleMessage(UINT msg, WPARAM wp, LPARAM lp, LRESULT& result);

    void excludeWindow(HWND hwnd) { if (hwnd) excluded_.insert(hwnd); }
    void forgetWindow(HWND hwnd) { excluded_.erase(hwnd); }
    const std::vector<TrackedWindow>& windows() const { return windows_; }
    HWND foreground() const { return foreground_; }
    uint64_t createdOrder(HWND hwnd) const; // TrackedWindow::created (0 — окна нет в списке)
    // Ключ приложения активного окна
    std::wstring foregroundAppKey() const;

    std::function<void()> onChanged;              // состав окон изменился
    std::function<void(HWND)> onHidden;           // ранее отслеживаемое окно исчезло без предупреждения
    std::function<void(HWND)> onFlash;            // окно просит внимания (FlashWindowEx)
    std::function<void(HWND)> onForeground;       // сменилось активное окно
    std::function<void()> onLanguage;             // смена языка ввода, в том числе мышью
    // Окно только что свернулось или развернулось, анимация ещё не началась (HSHELL_GETMINRECT, синхронно).
    // Вернуть true и прямоугольник (экранные координаты), куда Windows анимирует окно, —
    // так сворачивание «улетает» в Dock, как на Mac. IsIconic(hwnd) == true — это сворачивание.
    std::function<bool(HWND, RECT&)> onMinRect;
    // Окно начало сворачиваться (EVENT_SYSTEM_MINIMIZESTART — и у окон самой оболочки). Асинхронно: окно уже исчезает.
    // [M] У окна с выключенными анимациями DWM HSHELL_GETMINRECT не приходит вовсе — тогда «Джинн» отсюда
    std::function<void(HWND)> onMinimizeStart;
    std::function<void()> onMoved;                // окно из списка сдвинулось или изменило размер
    std::function<void(HWND)> onMoveStart;        // окно начали тащить или тянуть за край
    // Окно, которое сейчас тащат или тянут за край (между началом и концом движения), иначе nullptr
    HWND movingWindow() const { return moving_; }

    static bool isTaskbarWindow(HWND hwnd);
    // Окно полностью прозрачно (WS_EX_LAYERED, прозрачность 0): на экране его нет, а в захвате — непрозрачный фон
    static bool isInvisible(HWND hwnd);

private:
    static void CALLBACK winEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD);
    void scheduleRescan();
    void rescan();

    HWND msgWnd_ = nullptr;
    UINT shellHookMsg_ = 0;
    std::vector<HWINEVENTHOOK> hooks_;
    std::vector<TrackedWindow> windows_;
    struct WindowOwner { DWORD pid,tid; AppIdentity app; };
    std::unordered_map<HWND, WindowOwner> identityCache_;
    std::unordered_map<HWND, uint64_t> createdOrder_; // порядок появления окон (TrackedWindow::created)
    uint64_t createdCounter_ = 0;
    std::set<HWND> excluded_;
    HWND foreground_ = nullptr;
    bool rescanPending_ = false;
    bool movedPending_ = false;
    bool foregroundPending_ = false;
    bool moveStartPending_ = false;
    std::vector<HWND> minimizeStarts_; // EVENT_SYSTEM_MINIMIZESTART, ещё не разобранные
public:
    int64_t lastMinimizeEventQpc = 0; // когда пришло последнее EVENT_SYSTEM_MINIMIZESTART (проверка --genie-lab)
    // Проверка --genie-lab: за этим окном — когда о его сворачивании сказали другие события (первые после clearLab)
    HWND labWatch = nullptr;
    int64_t labIconicMoveQpc = 0, labForegroundQpc = 0;
    void testRescan() { rescan(); } // самопроверка: список окон заново (закрытие окон самой оболочки его не будит)
private:
    void flushMinimizeStarts();
    HWND moving_ = nullptr;
    bool inRescan_ = false, rescanAgain_ = false;
    void rescanOnce();
};

} // namespace tahoe
