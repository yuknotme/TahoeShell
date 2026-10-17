#pragma once
#include "common.h"

#include <thread>

namespace tahoe {

// Тикает синхронно с композитором Windows (DCompositionWaitForCompositorClock, Windows 11),
// но только пока кто-то анимируется. В простое поток спит на событии — 0% CPU.
class FrameClock {
public:
    void start();
    void stop();
    void setRunning(bool running);
    bool running() const { return running_; }
    HANDLE tickEvent() const { return tick_; }

private:
    void loop();

    std::thread thread_;
    HANDLE tick_ = nullptr;   // auto-reset: «пора рисовать кадр»
    HANDLE run_ = nullptr;    // manual-reset: «нужно тикать»
    HANDLE quit_ = nullptr;
    std::atomic<bool> running_{false};
};

} // namespace tahoe
