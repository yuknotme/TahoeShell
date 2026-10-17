#include "platform/Monitors.h"

#include <shellscalingapi.h>

namespace tahoe {

std::vector<MonitorInfo> enumerateMonitors() {
    std::vector<MonitorInfo> out;
    EnumDisplayMonitors(nullptr, nullptr, [](HMONITOR hm, HDC, LPRECT, LPARAM lp) -> BOOL {
        auto& list = *reinterpret_cast<std::vector<MonitorInfo>*>(lp);
        MONITORINFOEXW mi{};
        mi.cbSize = sizeof(mi);
        if (!GetMonitorInfoW(hm, &mi)) return TRUE;
        MonitorInfo m;
        m.handle = hm;
        m.rect = mi.rcMonitor;
        m.work = mi.rcWork;
        m.primary = (mi.dwFlags & MONITORINFOF_PRIMARY) != 0;
        m.device = mi.szDevice;
        UINT dx = 96, dy = 96;
        if (SUCCEEDED(GetDpiForMonitor(hm, MDT_EFFECTIVE_DPI, &dx, &dy))) m.dpi = dx;
        m.scale = m.dpi / 96.0f;
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (EnumDisplaySettingsW(mi.szDevice, ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1)
            m.refreshHz = (int)dm.dmDisplayFrequency;
        list.push_back(m);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&out));
    return out;
}

MonitorInfo primaryMonitor() {
    for (auto& m : enumerateMonitors())
        if (m.primary) return m;
    auto all = enumerateMonitors();
    return all.empty() ? MonitorInfo{} : all.front();
}

} // namespace tahoe
