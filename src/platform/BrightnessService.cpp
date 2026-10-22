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

void BrightnessService::reprobe() {
    {
        std::lock_guard lock(mutex_);
        reprobe_ = true;
    }
    cv_.notify_one();
}

namespace {

struct Phys { HANDLE h; DWORD min, max; };

// Физические мониторы, которые отвечают на DDC/CI. Ответ «нет» бывает разовым — каждого спрашиваем до трёх раз
std::vector<Phys> probeMonitors(float& value) {
    std::vector<Phys> list;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR hm, HDC, LPRECT, LPARAM lp) -> BOOL {
        auto& out = *reinterpret_cast<std::vector<Phys>*>(lp);
        DWORD count = 0;
        if (!GetNumberOfPhysicalMonitorsFromHMONITOR(hm, &count) || !count) return TRUE;
        std::vector<PHYSICAL_MONITOR> pm(count);
        if (!GetPhysicalMonitorsFromHMONITOR(hm, count, pm.data())) return TRUE;
        for (auto& m : pm) {
            bool ok = false;
            DWORD mn = 0, cur = 0, mx = 0;
            for (int i = 0; i < 3 && !ok; ++i) {
                if (i) Sleep(40);
                ok = GetMonitorBrightness(m.hPhysicalMonitor, &mn, &cur, &mx) && mx > mn;
            }
            if (ok) out.push_back({m.hPhysicalMonitor, mn, mx});
            else DestroyPhysicalMonitor(m.hPhysicalMonitor);
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&list));
    if (!list.empty()) {
        DWORD mn = 0, cur = 0, mx = 0;
        if (GetMonitorBrightness(list.front().h, &mn, &cur, &mx) && mx > mn) value = float(cur - mn) / float(mx - mn);
    }
    return list;
}

void release(std::vector<Phys>& list) {
    for (auto& m : list) DestroyPhysicalMonitor(m.h);
    list.clear();
}

} // namespace

void BrightnessService::worker() {
    SetThreadDescription(GetCurrentThread(), L"TahoeShell Brightness");
    // [M] монитор не ответил при запуске (его как раз опрашивал другой процесс) — яркость пропадала до перезапуска.
    // Пустой опрос повторяем через 1, 3, 10 и 30 с; дальше — только по reprobe()
    static const int kRetryMs[] = {1000, 3000, 10000, 30000};
    std::vector<Phys> monitors;
    int retry = 0;
    bool probe = true;
    for (;;) {
        if (probe) {
            probe = false;
            release(monitors);
            float v = value_;
            monitors = probeMonitors(v);
            const bool had = supported_;
            supported_ = !monitors.empty();
            if (supported_) value_ = v;
            TLOG("brightness: %zu DDC/CI monitors, value %.2f (try %d)", monitors.size(), (float)value_, retry + 1);
            if (supported_ || had) PostMessageW(notify_, WM_APP_BRIGHTNESS, 0, 0);
            if (supported_) retry = 0;
        }
        float v;
        {
            std::unique_lock lock(mutex_);
            auto ready = [&] { return quit_ || reprobe_ || pending_ >= 0; };
            if (monitors.empty() && retry < (int)std::size(kRetryMs)) {
                if (!cv_.wait_for(lock, std::chrono::milliseconds(kRetryMs[retry]), ready)) {
                    ++retry;
                    probe = true;
                    continue;
                }
            } else {
                cv_.wait(lock, ready);
            }
            if (quit_) break;
            if (reprobe_) {
                reprobe_ = false;
                retry = 0;
                probe = true;
                continue; // несделанная установка яркости остаётся в pending_ и применится после опроса
            }
            v = pending_;
            pending_ = -1;
        }
        for (auto& m : monitors) {
            const DWORD level = m.min + (DWORD)std::lround(v * (m.max - m.min));
            if (!SetMonitorBrightness(m.h, level)) {
                Sleep(40);
                SetMonitorBrightness(m.h, level);
            }
        }
    }
    release(monitors);
}

} // namespace tahoe
