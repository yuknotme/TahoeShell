#pragma once
#include "common.h"

#include <condition_variable>
#include <thread>

namespace tahoe {

// Яркость мониторов через DDC/CI (как кнопки на самом мониторе). Монитор отвечает десятки миллисекунд,
// поэтому всё в отдельном потоке: при перетаскивании ползунка применяется только последнее значение.
// Ноутбучные экраны (WMI) — TODO; если DDC/CI нет ни у одного монитора, supported() == false.
class BrightnessService {
public:
    void start(HWND notify);
    void stop();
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
    std::atomic<float> value_{0.5f};
    std::atomic<bool> supported_{false};
    bool quit_ = false;
};

} // namespace tahoe
