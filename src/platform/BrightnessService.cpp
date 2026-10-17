#include "platform/BrightnessService.h"
#include "core/Log.h"

#include <highlevelmonitorconfigurationapi.h>
#include <physicalmonitorenumerationapi.h>

namespace tahoe {

void BrightnessService::start(HWND notify) {
    notify_ = notify;
    quit_ = false;
    thread_ = std::thread([this] { worker(); });
}

void BrightnessService::stop() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void BrightnessService::setBrightness(float v) {
    v = std::clamp(v, 0.0f, 1.0f);
    value_ = v;
    {
        std::lock_guard lock(mutex_);
        pending_ = v;
    }
    cv_.notify_one();
}

void BrightnessService::worker() {
    SetThreadDescription(GetCurrentThread(), L"TahoeShell Brightness");
    struct Phys { HANDLE h; DWORD min, max; };
    std::vector<Phys> monitors;
    // Собираем физические мониторы, которые отвечают на DDC/CI
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR hm, HDC, LPRECT, LPARAM lp) -> BOOL {
        auto& list = *reinterpret_cast<std::vector<Phys>*>(lp);
        DWORD count = 0;
        if (!GetNumberOfPhysicalMonitorsFromHMONITOR(hm, &count) || !count) return TRUE;
        std::vector<PHYSICAL_MONITOR> pm(count);
        if (!GetPhysicalMonitorsFromHMONITOR(hm, count, pm.data())) return TRUE;
        for (auto& m : pm) {
            DWORD mn = 0, cur = 0, mx = 0;
            if (GetMonitorBrightness(m.hPhysicalMonitor, &mn, &cur, &mx) && mx > mn) list.push_back({m.hPhysicalMonitor, mn, mx});
            else DestroyPhysicalMonitor(m.hPhysicalMonitor);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&monitors));
    if (!monitors.empty()) {
        DWORD mn = 0, cur = 0, mx = 0;
        if (GetMonitorBrightness(monitors.front().h, &mn, &cur, &mx) && mx > mn) value_ = float(cur - mn) / float(mx - mn);
        supported_ = true;
    }
    TLOG("brightness: %zu DDC/CI monitors, value %.2f", monitors.size(), (float)value_);
    PostMessageW(notify_, WM_APP_BRIGHTNESS, 0, 0);

    for (;;) {
        float v;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [&] { return quit_ || pending_ >= 0; });
            if (quit_) break;
            v = pending_;
            pending_ = -1;
        }
        for (auto& m : monitors) SetMonitorBrightness(m.h, m.min + (DWORD)std::lround(v * (m.max - m.min)));
    }
    for (auto& m : monitors) DestroyPhysicalMonitor(m.h);
}

} // namespace tahoe
