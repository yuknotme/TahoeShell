#pragma once
#include <atomic>

namespace tahoe {

// Счётчики для диагностики нагрузки (пишутся в лог раз в 5 с, если была активность).
struct Stats {
    std::atomic<unsigned> ticks{0};          // тиков FrameClock
    std::atomic<unsigned> dockRenders{0};
    std::atomic<unsigned> barRenders{0};
    std::atomic<unsigned> panelRenders{0};
    std::atomic<unsigned> captureFrames{0};  // кадров WGC (FrameArrived)
    std::atomic<unsigned> backdropUpdates{0};
    std::atomic<unsigned> regionCopies{0};
    std::atomic<unsigned> lumaReads{0};
};

inline Stats g_stats;

} // namespace tahoe
