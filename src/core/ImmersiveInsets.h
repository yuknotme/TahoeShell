#pragma once
#include "common.h"

namespace tahoe {

struct ImmersiveInsets {
    float left = 0, right = 0;
};

struct CaptionMetrics {
    float icon = 28, close = 72, group = 144, clearance = 3;
};

// bounds — окно на виртуальном рабочем столе, buttons — локальный DWM-прямоугольник относительно окна.
// dpi — масштаб экрана самого окна, а не выбранное в настройках увеличение интерфейса TahoeShell.
inline ImmersiveInsets titleInsets(RECT screen, float dpi, bool rtl, RECT bounds, RECT buttons, CaptionMetrics metrics = {}) {
    dpi = std::max(0.75f, dpi);
    const float width = (float)(screen.right - screen.left);
    const float icon = metrics.icon * dpi, button = metrics.close * dpi, typicalGroup = metrics.group * dpi;
    if (width > 0 && buttons.right > buttons.left && buttons.bottom > buttons.top) {
        const float x = (float)bounds.left - screen.left;
        const float left = x + buttons.left, right = x + buttons.right;
        if (left > 0.5f * width && left < width && right >= width - 24 * dpi && right <= width + 32 * dpi)
            return {icon, std::max(button, width - left + metrics.clearance * dpi)};
        if (right > 0 && right < 0.5f * width && left <= 24 * dpi && left >= -32 * dpi)
            return {std::max(button, right + metrics.clearance * dpi), icon};
    }
    // Своя рамка (Chromium, Qt): цвета меняют также две соседние кнопки.
    return rtl ? ImmersiveInsets{typicalGroup, icon} : ImmersiveInsets{icon, typicalGroup};
}
} // namespace tahoe
