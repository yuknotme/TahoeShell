#pragma once
#include "common.h"

namespace tahoe {

enum class CloseStyle { Classic, Dissolve, Depth, Lift, Tube, None };

struct CloseTuning {
    float depthScale = 0.86f, depthMaxInset = 104;
    float liftScale = 0.914f, liftFraction = 0.038f, liftMax = 34;
};

inline CloseStyle closeStyle(std::string_view name) {
    if (name == "dissolve") return CloseStyle::Dissolve;
    if (name == "depth") return CloseStyle::Depth;
    if (name == "lift") return CloseStyle::Lift;
    if (name == "tube") return CloseStyle::Tube;
    if (name == "none") return CloseStyle::None;
    return CloseStyle::Classic;
}

inline bool windowMotionAllowed(bool respectWindows = true) {
    if (!respectWindows) return true;
    BOOL on = TRUE;
    return !SystemParametersInfoW(SPI_GETCLIENTAREAANIMATION, 0, &on, 0) || on;
}

struct WindowPose {
    float scale, opacity, offsetY, scaleY;
    constexpr WindowPose(float x = 1, float a = 1, float dy = 0, float y = -1)
        : scale(x), opacity(a), offsetY(dy), scaleY(y < 0 ? x : y) {}
};

inline WindowPose reopenPose(const WindowPose& from, float k) {
    k = std::clamp(k, 0.f, 1.f);
    return {from.scale + (1 - from.scale) * k, from.opacity + (1 - from.opacity) * k, from.offsetY * (1 - k), from.scaleY + (1 - from.scaleY) * k};
}

// Снимок параметров в начале закрытия. Панель настроек и эскизы DWM используют одну траекторию.
// Время — секунды с начала, а не номер кадра. У эффектов общий предел ожидания, как у исходного закрытия.
struct CloseMotion {
    CloseStyle style = CloseStyle::Classic;
    double duration = 0.165;
    float target = 0.98f;
    float rise = 0, tubeLine = 0;
    WindowPose from;

    static CloseMotion make(CloseStyle style, double seconds, double classicScale, float w, float h, float dpi,
                            WindowPose initial = {}, CloseTuning tuning = {}) {
        CloseMotion m;
        m.style = style;
        m.from = initial;
        const double length = style == CloseStyle::Tube ? 1.82 : style == CloseStyle::Dissolve ? 1.25 :
                              style == CloseStyle::Depth || style == CloseStyle::Lift ? 1.4 : 1.0;
        m.duration = std::isfinite(seconds) ? std::clamp(seconds * length, 0.0, 0.4) : 0;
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
        case CloseStyle::Tube:
            m.tubeLine = std::min(initial.scaleY, 2.5f * dpi / std::max(h,1.f));
            m.target = std::min(initial.scale, 2.5f * dpi / std::max(w,1.f));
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
        if (duration <= 0 || age >= duration) return {target, 0, -rise, style == CloseStyle::Tube ? tubeLine : target};
        if (age <= 0) return from;
        const float t = (float)std::clamp(age / duration, 0.0, 1.0);
        if (style == CloseStyle::Tube) {
            // Кинескоп. Около 60% времени занимает вертикальная развёртка, затем
            // недолго видна линия. В конце остаётся точка без белой вспышки.
            auto ease = [](float x) {
                x = std::clamp(x,0.f,1.f);
                return x*x*(3.f-2.f*x);
            };
            const float flatten = ease(t / 0.57f);
            const float squeeze = ease((t - 0.57f) / 0.35f);
            const float width = from.scale * (1.f - 0.065f * flatten);
            return {std::max(target,width + (target-width)*squeeze),
                    from.opacity * (1.f - 0.11f*flatten) * (1.f - ease((t-0.86f)/0.14f)),
                    from.offsetY*(1.f-flatten), std::max(tubeLine,from.scaleY+(tubeLine-from.scaleY)*flatten)};
        }
        float move = spring, fade = spring;
        if (style != CloseStyle::Classic) {
            // s(t)=6t^5−15t^4+10t^3. Скорость и ускорение прозрачности на обоих концах нулевые.
            const float f = style == CloseStyle::Dissolve ? t : std::max(0.f,(t-0.18f)/0.82f);
            fade = std::clamp(f * f * f * (10.f + f * (6.f * f - 15.f)), 0.f, 1.f);
            // Мягкое торможение без отскока. Уход в глубину опережает затухание, подъём движется с ним.
            move = style == CloseStyle::Depth ? t * t * (6.f - 8.f * t + 3.f * t * t) : t * t * (3.f - 2.f * t);
        }
        move = std::clamp(move, 0.f, 1.f);
        return {from.scale + (target - from.scale) * move, from.opacity * (1 - std::clamp(fade, 0.f, 1.f)),
                from.offsetY * (1 - move) - rise * move};
    }
};

} // namespace tahoe
