#pragma once
#include "common.h"

namespace tahoe {

struct MonitorInfo {
    HMONITOR handle = nullptr;
    RECT rect{};        // физические пиксели
    RECT work{};
    UINT dpi = 96;
    float scale = 1.0f; // dpi / 96
    bool primary = false;
    int refreshHz = 60;
    std::wstring device;
};

std::vector<MonitorInfo> enumerateMonitors();
MonitorInfo primaryMonitor();

} // namespace tahoe
