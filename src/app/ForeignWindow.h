#pragma once
#include "common.h"

#include <thread>

namespace tahoe {

// «Чужое» окно для проверок (самопроверка): в своём потоке, как окно другой программы, — сплошной цвет. Сворачивается
// и разворачивается само (ShowWindow в своём потоке), и оболочка узнаёт об этом только из событий Windows — как о кнопке,
// которую нарисовала программа (Discord, Steam). Окно в потоке самой оболочки для этого не годится: пока оно сворачивается,
// поток оболочки занят, и события разбираются позже, чем у настоящей программы
class ForeignWindow {
public:
    ~ForeignWindow() { stop(); }
    // Рамка окна: System — системная (заголовок Windows); None — без рамки (WM_NCCALCSIZE: всё окно — содержимое);
    // Chromium — как Chromium/Electron/CEF (Zen, Discord, Steam): заголовок рисует сама программа, невидимые рамки по бокам
    // и снизу остаются, развёрнутое окно — содержимое ровно по рабочей области (рамки за краем экрана)
    enum class Frame { System, None, Chromium };
    bool start(const RECT& rect, COLORREF color, Frame frame = Frame::System);
    void minimize(); // без ожидания; когда окно вызвало ShowWindow — actionQpc()
    void moveBy(int dx); // окно сдвигается само (программа двигает его), вправо на dx; когда — actionQpc()
    void hide();         // окно прячется само (как закрытое); когда — actionQpc()
    void show();         // и появляется снова
    void maximize();     // окно разворачивается само (кнопкой программы); когда — actionQpc()
    void restore();      // и возвращается к своему размеру
    void stop();
    HWND hwnd() const { return hwnd_; }
    int64_t actionQpc() const { return qpc_; }

private:
    std::thread thread_;
    HWND hwnd_ = nullptr;
    std::atomic<int64_t> qpc_{0};
};

} // namespace tahoe
