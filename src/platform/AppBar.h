#pragma once
#include "common.h"

namespace tahoe {

// Резервирует полосу у края монитора (SHAppBarMessage), чтобы развёрнутые окна не заходили
// под Dock / Menu Bar. Использует собственное невидимое окно — оно только принимает уведомления.
class AppBar {
public:
    using FullscreenCallback = std::function<void(bool fullscreen)>;

    AppBar();
    ~AppBar();
    AppBar(const AppBar&) = delete;
    AppBar& operator=(const AppBar&) = delete;
    // edge: ABE_TOP / ABE_BOTTOM / ABE_LEFT / ABE_RIGHT; thickness — физические пиксели
    bool reserve(UINT edge, const RECT& monitor, int thickness);
    void remove();
    // Место не резервируется (Dock в «Погружении», с автоскрытием), но полноэкранная программа на этом мониторе его
    // всё равно прячет: какой монитор
    void track(const RECT& monitor);
    void onFullscreen(FullscreenCallback cb) { fullscreenCb_ = std::move(cb); }
    // Своё окно во весь экран (затемнение в режиме правки Пункта управления) Windows тоже считает «полноэкранной
    // программой» — пока оно показано, такие сообщения не прячут панели
    static void setSuppressFullscreen(bool on);
    // Сменилось активное окно: пока Windows считает, что на мониторе полноэкранная программа, проверить это заново
    static void recheckFullscreen();
    // Своя проверка (App): на каком мониторе активное окно — полноэкранная программа (видео во весь экран, игра,
    // демонстрация экрана Discord); nullptr — нигде. [M] ABN_FULLSCREENAPP приходит только панелям с резервом места —
    // Dock в «Погружении» его не получал, а с панелью задач Windows, спрятанной оболочкой, Windows шлёт его не всегда
    static void setActiveFullscreen(HMONITOR monitor);
    // Резерв живёт в Проводнике: после его перезапуска (TaskbarCreated) он о нас не знает, а после сна, смены мониторов
    // или пересчёта рабочей области (SPI_SETWORKAREA) может её пересчитать без нас — развёрнутые окна тогда доходят до
    // края экрана, под строку меню и Dock. Проверить рабочие области мониторов и, где резерва нет, встать заново
    static void verifyAll(const char* why);
    // Развёрнутые окна монитора — по его новой рабочей области (была was): Windows сама их не двигает. Сколько подвинуто
    static int refitMaximized(HMONITOR monitor, const RECT& was);
    // Самопроверка: окно панели (у Проводника резерв — по нему) и пауза в проверках резерва
    HWND window() const { return hwnd_; }
    static void suspendVerifyForTest(bool on);

private:
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    bool registerBar();
    void applyPos();
    bool workAreaRespected() const;
    void verify(const char* why);
    void rememberWorkArea();
    void evaluateFullscreen();

    HWND hwnd_ = nullptr;
    bool registered_ = false;
    bool wanted_ = false;          // резерв нужен (reserve), даже если Проводник пока не ответил
    ULONGLONG lastRepair_ = 0;     // когда последний раз вставали заново — не чаще раза в kRepairGapMs
    int repairs_ = 0;              // подряд без успеха — после нескольких не спорим с Проводником до следующего события
    ULONGLONG lastApply_ = 0;      // когда последний раз ставили резерв (ABM_SETPOS)
    RECT setRect_{};               // что тогда поставили (тот же и соблюдается — ставить заново не нужно)
    bool reapplied_ = false;       // резерв уже ставили повторно — дальше только встать заново
    HMONITOR refitMonitor_ = nullptr; // встали заново — развёрнутые окна этого монитора подогнать (была refitWas_)
    RECT refitWas_{};
    UINT edge_ = ABE_BOTTOM;
    RECT monitor_{};
    int thickness_ = 0;
    FullscreenCallback fullscreenCb_;
    bool systemFullscreen_ = false; // что говорит Windows (ABN_FULLSCREENAPP)
    bool activeFullscreen_ = false; // своя проверка: активное окно во весь этот монитор
    bool reportedFullscreen_ = false;
};

} // namespace tahoe
