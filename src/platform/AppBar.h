#pragma once
#include "common.h"

namespace tahoe {

// Резервирует полосу у края монитора (SHAppBarMessage), чтобы развёрнутые окна не заходили
// под Dock / Menu Bar. Использует собственное невидимое окно — оно только принимает уведомления.
class AppBar {
public:
    using FullscreenCallback = std::function<void(bool fullscreen)>;

    ~AppBar() { remove(); }
    // edge: ABE_TOP / ABE_BOTTOM / ABE_LEFT / ABE_RIGHT; thickness — физические пиксели
    bool reserve(UINT edge, const RECT& monitor, int thickness);
    void remove();
    void onFullscreen(FullscreenCallback cb) { fullscreenCb_ = std::move(cb); }
    // Своё окно во весь экран (затемнение в режиме правки Пункта управления) Windows тоже считает «полноэкранной
    // программой» — пока оно показано, такие сообщения не прячут панели
    static void setSuppressFullscreen(bool on);
    // Сменилось активное окно: пока Windows считает, что на мониторе полноэкранная программа, проверить это заново
    static void recheckFullscreen();

private:
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    void applyPos();
    void evaluateFullscreen();

    HWND hwnd_ = nullptr;
    bool registered_ = false;
    UINT edge_ = ABE_BOTTOM;
    RECT monitor_{};
    int thickness_ = 0;
    FullscreenCallback fullscreenCb_;
    bool systemFullscreen_ = false; // что говорит Windows (ABN_FULLSCREENAPP)
    bool reportedFullscreen_ = false;
};

} // namespace tahoe
