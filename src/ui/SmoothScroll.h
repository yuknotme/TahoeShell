#pragma once
#include "core/Spring.h"
#include "common.h"

namespace tahoe {

// Плавная прокрутка [M] rec15 (Mac): колесо мыши задаёт цель, а видимое положение догоняет её пружиной
// (motion.json → scroll.wheel). Щелчки подряд складываются в одно движение — пружина наследует скорость.
// Бегунок полосы прокрутки и сброс (новый поиск, другой раздел) двигают содержимое сразу.
class SmoothScroll {
public:
    SmoothScroll() { shown_.setEpsilon(0.25); }
    float value() const { return (float)shown_.value(); } // что видно сейчас, px
    float target() const { return target_; }               // куда едет, px
    float max() const { return max_; }
    // Предел прокрутки сменился (раскладка, размер окна): цель и видимое положение — в пределах
    void setMax(float max) {
        max_ = std::max(0.0f, max);
        if (target_ > max_ || shown_.value() > max_) {
            target_ = std::min(target_, max_);
            const double v = std::min(shown_.value(), (double)max_);
            shown_.snap(v);
            shown_.setTarget(target_);
        }
    }
    // Колесо: сдвинуть цель на px (вниз — плюс); false — упёрлись в край
    bool scrollBy(float px, const SpringParams& p) {
        const float next = std::clamp(target_ + px, 0.0f, max_);
        if (next == target_) return false;
        target_ = next;
        shown_.setTarget(target_, p);
        return true;
    }
    void jumpTo(float px) {
        target_ = std::clamp(px, 0.0f, max_);
        shown_.snap(target_);
    }
    bool step(double dt) { return shown_.step(dt); }
    bool moving() const { return !shown_.resting(); }

private:
    Spring shown_{0};
    float target_ = 0, max_ = 0;
};

// Сколько px прокрутить за поворот колеса delta (WHEEL_DELTA = щелчок): «строк за щелчок» — из настроек мыши
// Windows, строка — linePx; «по странице» — pagePx за щелчок. Плюс — вниз (колесо к себе)
inline float wheelPixels(int delta, float linePx, float pagePx) {
    UINT lines = 3;
    SystemParametersInfoW(SPI_GETWHEELSCROLLLINES, 0, &lines, 0);
    const float notches = -(float)delta / WHEEL_DELTA;
    if (lines == WHEEL_PAGESCROLL) return notches * pagePx;
    return notches * linePx * (float)std::max(1u, lines);
}

} // namespace tahoe
