#pragma once
#include "render/Device.h"

namespace tahoe {

// Сохраняет PNG «как видит пользователь»: наш кадр (премультиплицированный) поверх захваченного фона.
// Нужен потому, что в режиме screenCapture: "hidden" окна TahoeShell исключены из скриншотов (WDA_EXCLUDEFROMCAPTURE).
bool saveCompositePng(Device& dev, ID3D11Texture2D* foreground, ID3D11Texture2D* background, const std::wstring& path);
// Снимок экрана (GDI, как его видит пользователь — в режиме screenCapture: "visible" с нашими окнами)
bool saveScreenPng(Device& dev, const RECT& screenRect, const std::wstring& path);
// Те же точки экрана в память: BGRA, строка за строкой (альфа — 255)
bool readScreenPixels(const RECT& screenRect, std::vector<uint8_t>& bgra);
// Текстура целиком в PNG (непрозрачный)
bool saveTexturePng(Device& dev, ID3D11Texture2D* tex, const std::wstring& path);
// Пиксели BGRA (обычная, не премультиплицированная альфа) в PNG
bool writePngFile(Device& dev, const std::vector<uint8_t>& px, UINT w, UINT h, const std::wstring& path);

} // namespace tahoe
