#pragma once
#include "core/Config.h"

#include <algorithm>
#include <cmath>

namespace tahoe {

// CIELAB цвета sRGB и обратно — как toLab / fromLab в шейдере стекла. Фон окон с оттенком обоев («Системные настройки»,
// «Об этом компьютере») считается в нём
struct Lab {
    float L, a, b;
};
inline float srgbToLinear(float v) { return v <= 0.04045f ? v / 12.92f : std::pow((v + 0.055f) / 1.055f, 2.4f); }
inline float linearToSrgb(float v) {
    v = std::clamp(v, 0.0f, 1.0f);
    return v <= 0.0031308f ? v * 12.92f : 1.055f * std::pow(v, 1 / 2.4f) - 0.055f;
}
inline Lab toLab(const Color& c) {
    const float r = srgbToLinear(c.r), g = srgbToLinear(c.g), b = srgbToLinear(c.b);
    const float xyz[3] = {(0.4124f * r + 0.3576f * g + 0.1805f * b) / 0.95047f, 0.2126f * r + 0.7152f * g + 0.0722f * b,
                          (0.0193f * r + 0.1192f * g + 0.9505f * b) / 1.08883f};
    float f[3];
    for (int i = 0; i < 3; ++i) {
        const float t = std::max(xyz[i], 0.0f);
        f[i] = t > 0.008856f ? std::cbrt(t) : t * 7.787f + 16.0f / 116.0f;
    }
    return Lab{116.0f * f[1] - 16.0f, 500.0f * (f[0] - f[1]), 200.0f * (f[1] - f[2])};
}
inline Color fromLab(const Lab& l) {
    const float fy = (l.L + 16.0f) / 116.0f;
    const float f[3] = {fy + l.a / 500.0f, fy, fy - l.b / 200.0f};
    float xyz[3];
    for (int i = 0; i < 3; ++i) xyz[i] = f[i] > 0.206893f ? f[i] * f[i] * f[i] : (f[i] - 16.0f / 116.0f) / 7.787f;
    xyz[0] *= 0.95047f;
    xyz[2] *= 1.08883f;
    return Color{linearToSrgb(3.2406f * xyz[0] - 1.5372f * xyz[1] - 0.4986f * xyz[2]),
                 linearToSrgb(-0.9689f * xyz[0] + 1.8758f * xyz[1] + 0.0415f * xyz[2]),
                 linearToSrgb(0.0557f * xyz[0] - 0.2040f * xyz[1] + 1.0570f * xyz[2]), 1};
}

} // namespace tahoe
