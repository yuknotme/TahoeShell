#pragma once
#include "common.h"

#include <atomic>
#include <condition_variable>
#include <thread>

namespace tahoe {

// Что звучит на устройстве вывода, по частотам — для волны «Острова». Захват выхода (WASAPI loopback) и своё БПФ в отдельном
// потоке; только в памяти, микрофон не нужен. Работает, только пока волну видно (setActive): нет звука — нет данных и нет
// кадров. Новые уровни — WM_APP_SPECTRUM окну notify (одно сообщение на непрочитанные уровни, очередь не копится)
class AudioSpectrum {
public:
    static constexpr int kBands = 24; // полосы от 50 Гц до 12 кГц, поровну на октаву

    void start(HWND notify);
    void stop();
    void setActive(bool on);
    void deviceChanged(); // сменилось устройство вывода по умолчанию
    // Уровни полос, дБ от полной шкалы
    bool read(float db[kBands]);

private:
    void worker();
    void captureSession(); // один захват: до выключения или смены устройства
    void addSamples(const BYTE* data, UINT32 frames, bool silent);
    void analyse();

    HWND notify_ = nullptr;
    std::thread thread_;
    std::mutex mutex_;
    std::condition_variable cv_;
    bool active_ = false, quit_ = false;
    std::atomic<bool> restart_{false}, posted_{false};
    float bands_[kBands]{};
    // Поток захвата
    std::vector<float> ring_, window_;
    size_t cursor_ = 0, filled_ = 0, sinceHop_ = 0, hop_ = 800;
    UINT channels_ = 2, bytesPerSample_ = 4, sampleRate_ = 48000;
    bool isFloat_ = true, wasSilent_ = true;
    int firstBin_[kBands]{}, lastBin_[kBands]{};
};

} // namespace tahoe
