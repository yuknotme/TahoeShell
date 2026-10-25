#pragma once
#include "common.h"

namespace tahoe {

// Запись экрана по кадрам композитора — для проверок (самопроверка, --genie-lab): захват монитора (Windows.Graphics.
// Capture), каждый пришедший кадр — копия области в память (свой D3D-device и свой поток кадров: поток окон в это время
// занят тем, что проверяем). Видно то же, что пользователь, кадр за кадром: мигание (кадр, где окна уже нет, а его
// картинки ещё нет) и «призрак» (растворение окна Windows вокруг воронки)
class ScreenProbe {
public:
    ScreenProbe();
    ~ScreenProbe();
    // area — экранные координаты внутри монитора mon; в память — каждая scale-я точка по обеим осям
    bool start(HMONITOR mon, const RECT& area, int scale);
    void stop();
    struct Frame {
        double ms = 0; // когда композитор вывел кадр, мс от start() (часы — те же, что у nowMs)
        int w = 0, h = 0;
        std::vector<uint8_t> bgra;
    };
    std::vector<Frame> frames() const;
    double nowMs() const;
    double msAtQpc(int64_t qpc) const; // миг QPC — по часам кадров
    // Цвет 0xRRGGBB точки экрана p в кадре f (ближайшая записанная точка)
    uint32_t colorAt(const Frame& f, POINT p) const;
    const RECT& area() const { return area_; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    RECT area_{};
    int scale_ = 1;
};

} // namespace tahoe
