#pragma once
#include "common.h"

namespace tahoe {

enum class CloseStyle { Classic, Dissolve, Depth, Lift, None };

struct CloseTuning {
    float depthScale = 0.938f, depthMaxInset = 39;
    float liftScale = 0.97f, liftFraction = 0.012f, liftMax = 12;
};

inline CloseStyle closeStyle(std::string_view name) {
    if (name == "dissolve") return CloseStyle::Dissolve;
    if (name == "depth") return CloseStyle::Depth;
    if (name == "lift") return CloseStyle::Lift;
    if (name == "none") return CloseStyle::None;
    return CloseStyle::Classic;
}

inline bool windowMotionAllowed() {
    BOOL on = TRUE;
    return !SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0) || on;
}

struct WindowPose {
    float scale = 1, opacity = 1, offsetY = 0;
};

inline WindowPose reopenPose(const WindowPose& from, float k) {
    k = std::clamp(k, 0.f, 1.f);
    return {from.scale + (1 - from.scale) * k, from.opacity + (1 - from.opacity) * k, from.offsetY * (1 - k)};
}

// Снимок параметров в начале закрытия. Панель настроек и эскизы DWM используют одну траекторию.
// Время — секунды с начала, а не номер кадра. У эффектов общий предел ожидания, как у исходного закрытия.
struct CloseMotion {
    CloseStyle style = CloseStyle::Classic;
    double duration = 0.165;
    float target = 0.98f;
    float rise = 0;
    WindowPose from;

    static CloseMotion make(CloseStyle style, double seconds, double classicScale, float w, float h, float dpi,
                            WindowPose initial = {}, CloseTuning tuning = {}) {
        CloseMotion m;
        m.style = style;
        m.from = initial;
        m.duration = std::clamp(seconds, 0.0, 0.4);
        dpi = std::clamp(dpi, 0.5f, 6.f);
        switch (style) {
        case CloseStyle::Dissolve:
            m.target = initial.scale;
            break;
        case CloseStyle::Depth:
            // У большого окна ограничиваем перемещение каждого края в логических пикселях.
            m.target = std::min(initial.scale, std::max(tuning.depthScale,
                1.f - 2.f * tuning.depthMaxInset * dpi / std::max({1.f, w, h})));
            break;
        case CloseStyle::Lift:
            // Верх остаётся в пределах исходного окна даже у маленького диалога.
            m.target = std::min(initial.scale, tuning.liftScale);
            m.rise = std::min({tuning.liftMax * dpi, h * tuning.liftFraction, h * (1.f - m.target) * 0.5f});
            break;
        case CloseStyle::None:
            m.duration = 0;
            break;
        default:
            m.target = (float)classicScale;
            break;
        }
        return m;
    }

    WindowPose at(double age, float spring) const {
        if (duration <= 0 || age >= duration) return {target, 0, -rise};
        if (age <= 0) return from;
        const float t = (float)std::clamp(age / duration, 0.0, 1.0);
        float move = spring, fade = spring;
        if (style != CloseStyle::Classic) {
            // s(t)=6t^5−15t^4+10t^3. Скорость и ускорение прозрачности на обоих концах нулевые.
            fade = std::clamp(t * t * t * (10.f + t * (6.f * t - 15.f)), 0.f, 1.f);
            // Мягкое торможение без отскока. Уход в глубину опережает затухание, подъём движется с ним.
            move = style == CloseStyle::Depth ? t * t * (6.f - 8.f * t + 3.f * t * t) : t * t * (3.f - 2.f * t);
        }
        move = std::clamp(move, 0.f, 1.f);
        return {from.scale + (target - from.scale) * move, from.opacity * (1 - std::clamp(fade, 0.f, 1.f)),
                from.offsetY * (1 - move) - rise * move};
    }
};

} // namespace tahoe
