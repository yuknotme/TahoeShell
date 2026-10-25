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
    // frameless — без системной рамки (WM_NCCALCSIZE: всё окно — содержимое), как Steam, Discord и прочие Electron/CEF
    bool start(const RECT& rect, COLORREF color, bool frameless = false);
    void minimize(); // без ожидания; когда окно вызвало ShowWindow — actionQpc()
    void moveBy(int dx); // окно сдвигается само (программа двигает его), вправо на dx; когда — actionQpc()
    void hide();         // окно прячется само (как закрытое); когда — actionQpc()
    void stop();
    HWND hwnd() const { return hwnd_; }
    int64_t actionQpc() const { return qpc_; }

private:
    std::thread thread_;
    HWND hwnd_ = nullptr;
    std::atomic<int64_t> qpc_{0};
};

} // namespace tahoe
