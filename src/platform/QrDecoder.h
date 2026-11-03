#pragma once
#include "common.h"

namespace tahoe {

// QR-код, найденный на картинке: текст и где он (точки картинки)
struct QrCode {
    std::wstring text;
    RECT box{};
};

// Найти и прочитать QR-коды на картинке BGRA (stride — байт на строку): снимок экрана — «Скопировать текст» в острове и
// в «Разметке» отдаёт и ссылки из QR-кодов (как Live Text у Mac). Коды на экране ровные, без перспективы, любого размера и
// масштаба (точка модуля — от ~1.5 px, нецелый масштаб, сглаживание), тёмные на светлом и светлые на тёмном, повёрнутые на
// 90/180/270°. Несколько кодов на картинке — все. Реализация — platform/QrDecoder.cpp, без сторонних библиотек
std::vector<QrCode> findQrCodes(const uint8_t* bgra, UINT width, UINT height, UINT stride);

} // namespace tahoe
