#pragma once
#include "common.h"

namespace tahoe {

// Затемнение экрана в режиме правки Пункта управления [M] (rec13: обои, Dock и строка меню темнеют на ~11 % вместе
// с появлением пустых ячеек). Чёрное окно поверх всех, прозрачное для мыши; Пункт управления и галерея — над ним
class ScreenDim {
public:
    // amount — доля чёрного (0 — окна нет); raise — поднять окна, которые должны быть над затемнением
    void set(float amount, const std::function<void()>& raise);
    void destroy();

private:
    HWND hwnd_ = nullptr;
    BYTE alpha_ = 0;
};

} // namespace tahoe
