#pragma once
#include "core/Config.h"
#include "render/Draw2D.h"

#include <algorithm>
#include <cmath>

namespace tahoe {

// Ползунок — одна логика и одна ручка на всю оболочку [M] (Пункт управления rec8, Системные настройки s8): плитки и
// подробные панели Пункта управления, Системные настройки, «Параметры вида» рабочего стола.
//  · Полоса — от x0 до x1, центр ручки ходит от x0 + knobW / 2 до x1 − knobW / 2: значение — по центру ручки.
//  · Нажали на ручку — она не прыгает к курсору (смещение курсора от её центра держится, пока кнопка зажата);
//    нажали на полосу — ручка встаёт центром под курсор.
//  · Пока держат, ручку рисуют там, куда её тянут (shown), а не по значению, которое вернула система: громкость,
//    яркость монитора, размер значков применяются с задержкой — ручка не отстаёт от курсора и не дёргается.
//  · Зажатая ручка становится стеклом (пружина motion.slider.knobGlass у владельца, вид — sliderGlassStyle).
struct SliderTrack {
    float x0 = 0, x1 = 0, knobW = 0;
    float knobX(float t) const { return x0 + knobW / 2 + (x1 - x0 - knobW) * std::clamp(t, 0.0f, 1.0f); }
    float fraction(float knobCenter) const { return std::clamp((knobCenter - x0 - knobW / 2) / std::max(1.0f, x1 - x0 - knobW), 0.0f, 1.0f); }
};

class SliderDrag {
public:
    // Нажатие в x при нынешней доле t; slop — запас вокруг ручки, в котором нажатие считается «за ручку». → новая доля
    float press(const SliderTrack& tr, float x, float t, float slop) {
        const float kx = tr.knobX(t);
        grab_ = std::abs(x - kx) <= tr.knobW / 2 + slop ? kx - x : 0.0f;
        held_ = true;
        return t_ = tr.fraction(x + grab_);
    }
    float drag(const SliderTrack& tr, float x) { return t_ = tr.fraction(x + grab_); } // перетаскивание → новая доля
    void show(float t) { t_ = std::clamp(t, 0.0f, 1.0f); } // ползунок с шагом: ручка встаёт на шаг, а не под курсор
    void release() { held_ = false; }
    bool held() const { return held_; }
    float shown(float stored) const { return held_ ? t_ : stored; } // где рисовать ручку

private:
    bool held_ = false;
    float grab_ = 0, t_ = 0;
};

// Стекло зажатой ручки: размеры — свои у каждого ползунка (стекло больше «таблетки» на ~5 по ширине и 3–4 по высоте
// [M]), цвета — общие, colors.light/dark.knobGlass* [M] rec8 (светлое), s8 #462 (тёмное). px — уже в пикселях
inline GlassKnobStyle sliderGlassStyle(const Palette& p, float widthPx, float heightPx, float radiusPx, float glowDyPx) {
    auto c = [](const Color& v) { return D2D1::ColorF(v.r, v.g, v.b, v.a); };
    GlassKnobStyle st;
    st.width = widthPx, st.height = heightPx, st.radius = radiusPx;
    st.fill = p.knobGlassFill.a;
    st.edge = p.knobGlassEdge.a;
    st.rimLight = c(p.knobGlassRimLight);
    st.rimSide = c(p.knobGlassRimSide);
    st.rimShade = c(p.knobGlassRimShade);
    st.glow = c(p.knobGlassGlow);
    st.glowDy = glowDyPx;
    return st;
}

} // namespace tahoe
