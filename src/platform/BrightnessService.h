#pragma once
#include "common.h"

#include <condition_variable>
#include <thread>

namespace tahoe {

// Яркость мониторов через DDC/CI (как кнопки на самом мониторе) и встроенного экрана ноутбука — через WMI
// (root\WMI: WmiMonitorBrightness, WmiSetBrightness — то же, что клавиши яркости). Монитор отвечает десятки
// миллисекунд, поэтому всё в отдельном потоке: при перетаскивании ползунка применяется только последнее значение.
// Ни DDC/CI, ни встроенного экрана — supported() == false. Значение ползунка — встроенного экрана, если он есть
// (как у Mac: ползунок — яркость дисплея самого компьютера), иначе первого монитора.
// Монитор может промолчать (занят, только что проснулся, его как раз спрашивает другая программа): пустой опрос
// повторяется через 1, 3, 10 и 30 с, новый опрос — по reprobe() (смена мониторов, выход из сна); о каждом изменении
// поток сообщает окну WM_APP_BRIGHTNESS
class BrightnessService {
public:
    void start(HWND notify);
    void stop();
    void reprobe();
    bool supported() const { return supported_; }
    float brightness() const { return value_; } // 0..1
    void setBrightness(float v);

private:
    void worker();

    HWND notify_ = nullptr;
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable cv_;
    float pending_ = -1;
    bool reprobe_ = false;
    std::atomic<float> value_{0.5f};
    std::atomic<bool> supported_{false};
    bool quit_ = false;
};

} // namespace tahoe
