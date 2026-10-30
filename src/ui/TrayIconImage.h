#pragma once
#include "render/Device.h"

namespace tahoe {

// Значок трея (HICON другого приложения) → картинка D2D для строки меню и полосы скрытых значков.
// Color — как есть; MonoLight / MonoDark — одноцветная маска под белый / чёрный текст, как «шаблоны» значков
// строки меню macOS: форма × яркость деталей (detail — сколько рисунка внутри значка сохраняется).
// Маска белая и премультиплицированная — рисуется FillOpacityMask кистью цвета текста.
// Значок «почти шаблон» (TrayIconKind::Mixed) рисуется двумя слоями: TemplateLight / TemplateDark — маска только его
// бесцветной части (цветом текста), ColorPart — только цветные пиксели, как есть (красная точка, значок записи)
enum class TrayIconStyle { Color = 0, MonoLight = 1, MonoDark = 2, ColorPart = 3, TemplateLight = 4, TemplateDark = 5 };
ComPtr<ID2D1Bitmap> makeTrayIconBitmap(Device& dev, HICON icon, TrayIconStyle style, float detail);

// Какой значок: Mono — одноцветный (белый/серый/чёрный рисунок без цвета, типичный значок Windows под тёмную панель;
// в macOS такие — «шаблоны», их красят цветом текста); Mixed — такой же рисунок с цветной меткой (точка уведомлений,
// красный индикатор): бесцветное — цветом текста, цветное — как есть; Color — цветной значок программы, как есть.
// [M] Второй ПК пользователя (снимок строки меню над белым окном): белые значки с красной точкой считались цветными и
// рисовались как есть — белым по белому, не разобрать
enum class TrayIconKind { Mono, Mixed, Color };
TrayIconKind trayIconKind(Device& dev, HICON icon);
inline bool trayKindTemplated(TrayIconKind k) { return k != TrayIconKind::Color; }

} // namespace tahoe
