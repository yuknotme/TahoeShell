#include "render/FrameClock.h"
#include "core/Log.h"

namespace tahoe {

namespace {
using WaitForCompositorClockFn = DWORD(WINAPI*)(UINT, const HANDLE*, DWORD);
}

void FrameClock::start() {
    tick_ = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    run_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    quit_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    thread_ = std::thread([this] { loop(); });
}

void FrameClock::stop() {
    if (quit_) SetEvent(quit_);
    if (thread_.joinable()) thread_.join();
    for (HANDLE h : {tick_, run_, quit_})
        if (h) CloseHandle(h);
    tick_ = run_ = quit_ = nullptr;
}

void FrameClock::setRunning(bool running) {
    if (running_ == running) return;
    running_ = running;
    if (running) SetEvent(run_);
    else ResetEvent(run_);
}

void FrameClock::loop() {
    SetThreadDescription(GetCurrentThread(), L"TahoeShell FrameClock");
    SetThreadPriority(GetCurrentThread(), THREAD_PRIORITY_TIME_CRITICAL);
    auto waitClock = reinterpret_cast<WaitForCompositorClockFn>(
        GetProcAddress(GetModuleHandleW(L"dcomp.dll"), "DCompositionWaitForCompositorClock"));
    TLOG("frameclock: %s", waitClock ? "compositor clock" : "DwmFlush fallback");

    HANDLE startWait[2] = {quit_, run_};
    for (;;) {
        // Спим, пока не попросят тикать
        if (WaitForMultipleObjects(2, startWait, FALSE, INFINITE) != WAIT_OBJECT_0 + 1) break;
        bool unavailable = false;
        if (waitClock) {
            const DWORD r = waitClock(1, &quit_, 100);
            if (WaitForSingleObject(quit_, 0) == WAIT_OBJECT_0) break;
            unavailable = (LONG)r < 0;
        } else {
            unavailable = FAILED(DwmFlush());
        }
        // При отключённом экране часы DComp могут сразу вернуть STATUS_GRAPHICS_PRESENT_OCCLUDED.
        // Не раскручивать поток с высоким приоритетом, пока дисплей спит или драйвер меняет режим.
        if (unavailable && WaitForSingleObject(quit_, 80) != WAIT_TIMEOUT) break;
        if (running_) SetEvent(tick_);
    }
}

} // namespace tahoe
