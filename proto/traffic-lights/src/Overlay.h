// Накладка-светофор над окном чужой программы: своё маленькое слоистое окно (по-пиксельная прозрачность) в нашем
// процессе, владелец — окно программы (стоит прямо над ним по z-порядку, прячется вместе с ним при сворачивании).
// Закрывает родные кнопки заголовка подложкой цвета заголовка и рисует светофор Tahoe.
//
// Поток на каждое окно: окно-накладка с владельцем из чужого потока делит с ним очередь ввода (как AttachThreadInput),
// а общая очередь на все программы склеила бы их ввод в одну группу — зависла бы одна, «замёрз» бы ввод у всех.
#pragma once
#include "Common.h"
#include "Probe.h"

#include <d2d1.h>
#include <wrl/client.h>

#include <atomic>
#include <mutex>
#include <thread>
#include <vector>

namespace tl {

enum class Side { Right, Left };

struct OverlayOptions {
    Side side = Side::Right;
    bool forceActive = false;  // всегда цветные (замер: испытуемое окно не в фокусе)
    bool forceHover = false;   // всегда со значками × − +
    bool child = false;        // опыт: накладка — дочернее окно программы (двигается вместе с ним, но только в клиентской области)
    bool leftPatch = true;     // слева — подложка цвета заголовка под светофором (закрывает то, что там нарисовано)
    bool hookGlobal = true;    // события о сдвиге окна — от всех процессов (сдвиг из другого процесса: Win+стрелки, Dock)
    bool follow = true;        // опыт: false — не следить за сдвигами окна вовсе (двигает ли Windows накладку сам?)
    bool logMoves = false;     // журнал каждого сдвига (замер задержки)
    bool allowUia = true;
    HWND notify = nullptr;     // кому сообщить о завершении (поток менеджера), WM_APP+50
    DWORD notifyThread = 0;
};

// Сдвиг окна программы → наша накладка сдвинута: отметки QPC и левый край окна в тот момент
struct MoveRecord {
    int64_t eventQpc = 0, doneQpc = 0;
    int x = 0, y = 0;
};

class Overlay {
public:
    Overlay(HWND target, OverlayOptions opt);
    ~Overlay();
    void start();
    void stop();
    void join();
    int state() const { return state_; } // 0 запуск, 1 работает, 2 нет кнопок / не вышло, 3 закончил
    HWND target() const { return target_; }
    HWND lightsWindow() const { return lightsWnd_; }
    std::vector<MoveRecord> moves();
    Buttons buttons();
    POINT redCenterScreen();             // центр красной кнопки на экране (для замера)
    std::wstring summary();

    // Сообщение для проверок без мыши (из другого процесса: traffic-lights.exe --test):
    // wParam 0/1/2 — щелчок по красной/жёлтой/зелёной, 10 — наведение вкл/выкл, 11 — «активно» вкл/выкл
    static UINT testMessage();

private:
    struct Canvas {
        HDC dc = nullptr;
        HBITMAP bmp = nullptr;
        HGDIOBJ old = nullptr;
        void* bits = nullptr;
        int w = 0, h = 0;
        Microsoft::WRL::ComPtr<ID2D1DCRenderTarget> rt;
        void ensure(int w, int h);
        void release();
    };

    void threadMain();
    bool waitOrQuit(DWORD ms);
    void computeGeometry();
    void createWindows();
    void installHooks();
    void place(int64_t eventQpc = 0);
    void updateVisibility();
    void updateActive();
    void sampleBackground();
    void render();
    void renderWindow(HWND w, Canvas& c, bool lights, bool mask);
    void drawLights(ID2D1RenderTarget* rt, float ox, float oy);
    int lightAt(HWND w, int x, int y);
    void act(int k);
    void checkAction();
    void reprobe();
    void onEvent(DWORD ev, HWND h, LONG obj, LONG child);
    LRESULT wndProc(HWND w, UINT msg, WPARAM wp, LPARAM lp);
    static LRESULT CALLBACK staticWndProc(HWND w, UINT msg, WPARAM wp, LPARAM lp);
    static void CALLBACK staticWinEvent(HWINEVENTHOOK, DWORD ev, HWND h, LONG obj, LONG child, DWORD, DWORD);

    // Геометрия: прямоугольники относительно окна программы (x — от правого края, y — от верхнего)
    struct Geo {
        RECT relUnion{};        // родные кнопки вместе
        float cyRel = 0;        // середина ряда кнопок от верха окна
        int frameLeftInset = 0; // видимый левый край − GetWindowRect.left
        int frameRightInset = 0; // GetWindowRect.right − видимый правый край
        int frameTopInset = 0;   // видимый верх − GetWindowRect.top
        bool zoomed = false;     // развёрнутое окно — без скругления и рамки
        float scale = 1;
        UINT dpi = 96;
        SIZE lightsSize{}, maskSize{};
    };

    HWND target_;
    OverlayOptions opt_;
    std::thread th_;
    std::atomic<DWORD> tid_{0};
    std::atomic<int> state_{0};
    std::atomic<bool> quit_{false};
    DWORD targetPid_ = 0, targetTid_ = 0;
    std::mutex mx_; // buttons_, geo_, moves_ — для чтения из других потоков
    Buttons buttons_;
    Geo geo_;
    std::vector<MoveRecord> moves_;
    HWND lightsWnd_ = nullptr, maskWnd_ = nullptr;
    POINT lastLights_{}, lastMask_{};
    Canvas lightsCanvas_, maskCanvas_;
    std::vector<HWINEVENTHOOK> hooks_;
    Color bg_{1, 1, 1, 1};
    bool active_ = false, hover_ = false, visible_ = false, zoomed_ = false, inMoveSize_ = false;
    bool testHover_ = false, testActive_ = false;
    int press_ = -1;
    int pendingAct_ = -1;
    bool pendingWasZoomed_ = false;
    bool sharedQueueLogged_ = false;
    std::wstring name_;
};

} // namespace tl
