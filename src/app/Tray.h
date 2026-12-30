#pragma once
#include "common.h"

namespace tahoe {

// Иконка в области уведомлений: выход, перечитать настройки, отладка.
class Tray {
public:
    enum Command : UINT {
        kReload = 100,
        kFps,
        kOpenConfig,
        kSnapshot,
        kQuit,
        kRestart,
        kGlassOff = 200, // + GlassDebug
    };

    bool create(HWND owner);
    void destroy();
    void notice(const std::wstring& detail);
    void readd(); // после перезапуска Explorer
    // Показать меню; возвращает выбранную команду или 0
    UINT showMenu(bool fpsOn, int glassDebug);

private:
    HICON makeIcon();
    HWND owner_ = nullptr;
    HICON icon_ = nullptr;
    bool added_ = false;
};

} // namespace tahoe
