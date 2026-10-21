#pragma once
#include "render/Device.h"

namespace tahoe {

// Значок трея (HICON другого приложения) → картинка D2D для строки меню и полосы скрытых значков.
// Color — как есть; MonoLight / MonoDark — одноцветная маска под белый / чёрный текст, как «шаблоны» значков
// строки меню macOS: форма × яркость деталей (detail — сколько рисунка внутри значка сохраняется).
// Маска белая и премультиплицированная — рисуется FillOpacityMask кистью цвета текста.
enum class TrayIconStyle { Color = 0, MonoLight = 1, MonoDark = 2 };
ComPtr<ID2D1Bitmap> makeTrayIconBitmap(Device& dev, HICON icon, TrayIconStyle style, float detail);
// Одноцветный ли значок (белый/серый/чёрный рисунок без цвета): такие в macOS — «шаблоны», их красят цветом текста
bool trayIconIsMonochrome(Device& dev, HICON icon);

} // namespace tahoe
