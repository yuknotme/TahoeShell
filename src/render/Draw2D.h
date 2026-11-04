#pragma once
#include "render/Device.h"

namespace tahoe {

// Сквиркл (суперэллипс |x|^n + |y|^n = 1) — форма иконок Apple. Геометрия в квадрате [0, size].
ComPtr<ID2D1PathGeometry> makeSquircle(ID2D1Factory1* factory, float size, float exponent = 5.0f);

// Прямоугольник с «непрерывными» углами (суперэллипс степени exponent, 2 — обычная дуга), как у стекла.
// corners — какие углы скруглять: 1 — левый верхний, 2 — правый верхний, 4 — правый нижний, 8 — левый нижний
ComPtr<ID2D1PathGeometry> makeContinuousRect(ID2D1Factory1* factory, D2D1_RECT_F r, float radius, float exponent, int corners = 15);
// То же, у каждого угла свой радиус: левый верхний, правый верхний, правый нижний, левый нижний (вложенное концентрично углу
// внешнего — у края большой, в середине маленький)
ComPtr<ID2D1PathGeometry> makeContinuousRect(ID2D1Factory1* factory, D2D1_RECT_F r, const float radii[4], float exponent);

// Зажатая ручка ползунка [M]: белая «таблетка» (knobW × knobH, может быть и вертикальной) вырастает в стеклянный
// скруглённый прямоугольник того же центра; g — 0 (таблетка) … 1 (стекло), переход — плавный рост формы и перекрёстное
// растворение. Одна на весь проект (ui/Slider.h): Пункт управления, Системные настройки, «Параметры вида»
struct GlassKnobStyle {
    float width = 0, height = 0, radius = 0;   // форма зажатой ручки, px
    float fill = 0;                            // белая заливка середины
    float edge = 0;                            // белая подсветка левой и правой граней (свет ловят бока)
    // Кромка 1 px (альфа 0 — нет): светлая внутри по низу (rimLight) и справа (rimSide), тёмная снаружи по верху (rimShade)
    D2D1_COLOR_F rimLight{}, rimSide{}, rimShade{};
    D2D1_COLOR_F glow{};                       // мягкое свечение под стеклом (кольца по 1 px, сдвинуто вниз на glowDy)
    float glowDy = 0;
};
D2D1_ROUNDED_RECT glassKnobShape(D2D1_POINT_2F c, float knobW, float knobH, float g, const GlassKnobStyle& s);
void drawGlassKnob(ID2D1DeviceContext* d2d, D2D1_POINT_2F c, float knobW, float knobH, float g, float a, const GlassKnobStyle& s,
                   D2D1_COLOR_F knob, ID2D1SolidColorBrush* brush);

// Кружок «Многоцветный» акцента [M] s5 — плавная радуга по кругу (конический градиент узкими секторами): «Оформление»
// «Системных настроек» и ассистент первого запуска
void drawMulticolorDot(ID2D1DeviceContext* d2d, ID2D1Factory1* factory, ID2D1SolidColorBrush* brush, float cx, float cy, float radius, float alpha);

// Руна Bluetooth линиями толщины символов SF (в SF Symbols нет публичного значка Bluetooth)
void drawBluetoothRune(ID2D1DeviceContext* d2d, ID2D1Factory1* factory, ID2D1Brush* brush, float cx, float cy, float sizePx);

// Значок «Программ» Spotlight — «A» из трёх палочек, как у App Store (в публичных SF Symbols его нет); heightPx — высота
// значка (у Mac ≈ кегль символов рядом)
void drawAppsGlyph(ID2D1DeviceContext* d2d, ID2D1Factory1* factory, ID2D1Brush* brush, float cx, float cy, float heightPx);

// Шестерёнка «Основные» Системных настроек macOS: зубчатое кольцо (18 зубцов), втулка и три спицы
// sizePx — сторона значка, под которым она рисуется [M] s3
void drawSettingsGear(ID2D1RenderTarget* d2d, ID2D1Factory1* factory, ID2D1Brush* brush, float cx, float cy, float sizePx);

// Текстовый формат с первым установленным шрифтом из списка
ComPtr<IDWriteTextFormat> makeTextFormat(IDWriteFactory* dw, const std::vector<std::wstring>& families, float sizePx,
                                         DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_REGULAR);

std::wstring pickFontFamily(IDWriteFactory* dw, const std::vector<std::wstring>& families);
// Шрифты программы: системные плюс файлы из папки fonts рядом с exe (или в папке данных), если SF Pro в Windows нет —
// так переносная версия показывает SF Pro без установки шрифтов. Все текстовые форматы — из этой коллекции
IDWriteFontCollection* appFontCollection(IDWriteFactory* dw);

// Есть ли символ в шрифте (например, логотип U+F8FF есть только в шрифтах Apple)
bool fontHasChar(IDWriteFactory* dw, const std::wstring& family, UINT32 ch);

} // namespace tahoe
