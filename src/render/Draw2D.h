#pragma once
#include "render/Device.h"

namespace tahoe {

// Сквиркл (суперэллипс |x|^n + |y|^n = 1) — форма иконок Apple. Геометрия в квадрате [0, size].
ComPtr<ID2D1PathGeometry> makeSquircle(ID2D1Factory1* factory, float size, float exponent = 5.0f);

// Текстовый формат с первым установленным шрифтом из списка
ComPtr<IDWriteTextFormat> makeTextFormat(IDWriteFactory* dw, const std::vector<std::wstring>& families, float sizePx,
                                         DWRITE_FONT_WEIGHT weight = DWRITE_FONT_WEIGHT_REGULAR);

std::wstring pickFontFamily(IDWriteFactory* dw, const std::vector<std::wstring>& families);

// Есть ли символ в шрифте (например, логотип U+F8FF есть только в шрифтах Apple)
bool fontHasChar(IDWriteFactory* dw, const std::wstring& family, UINT32 ch);

} // namespace tahoe
