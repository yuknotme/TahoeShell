#include "platform/Monitors.h"
#include "core/Log.h"

#include <shellscalingapi.h>

namespace tahoe {

std::wstring monitorPnpId(const std::wstring& device) {
    // Путь интерфейса монитора: \\?\DISPLAY#WAM2700#5&29470f0a&0&UID4353#{…} — код модели — второй кусок
    DISPLAY_DEVICEW dd{sizeof(dd)};
    if (device.empty() || !EnumDisplayDevicesW(device.c_str(), 0, &dd, EDD_GET_DEVICE_INTERFACE_NAME)) return {};
    std::wstring id = dd.DeviceID;
    const size_t a = id.find(L'#');
    if (a == std::wstring::npos) return {};
    const size_t b = id.find(L'#', a + 1);
    return id.substr(a + 1, b == std::wstring::npos ? std::wstring::npos : b - a - 1);
}

bool validDisplays(const std::vector<MonitorInfo>& monitors) {
    int primary = 0;
    for (const auto& m : monitors) {
        if (!m.handle || IsRectEmpty(&m.rect) || !m.dpi || m.scale <= 0) return false;
        if (m.primary) ++primary;
    }
    return primary == 1;
}

bool sameDisplays(const std::vector<MonitorInfo>& a, const std::vector<MonitorInfo>& b) {
    if (a.size() != b.size()) return false;
    // EnumDisplayMonitors не обещает порядка. Собственный резерв меняет rcWork — это не смена экранов.
    for (const auto& x : a)
        if (std::none_of(b.begin(), b.end(), [&](const MonitorInfo& y) {
                return x.handle == y.handle && x.device == y.device && EqualRect(&x.rect, &y.rect) &&
                       x.primary == y.primary && x.dpi == y.dpi && x.refreshHz == y.refreshHz;
            })) return false;
    return true;
}

MonitorInfo primaryDisplay(const std::vector<MonitorInfo>& monitors) {
    for (const auto& m : monitors)
        if (m.primary) return m;
    return monitors.empty() ? MonitorInfo{} : monitors.front();
}

void measureDisplays(std::vector<MonitorInfo>& monitors) {
    auto side = [](const MonitorInfo& x) {
        return std::min(x.rect.right - x.rect.left, x.rect.bottom - x.rect.top) / std::max(0.5f, x.scale);
    };
    const float home = side(primaryDisplay(monitors));
    for (auto& m : monitors) m.relativeSize = !m.primary && home > 0 ? side(m) / home : 1.0f;
}

RECT placementOnScreen(RECT r, const RECT& monitor, const RECT& work, bool toolWindow) {
    if (!toolWindow) OffsetRect(&r, work.left - monitor.left, work.top - monitor.top);
    return r;
}

RECT fitToWorkArea(RECT r, const RECT& work, float ratio) {
    if (IsRectEmpty(&work) || IsRectEmpty(&r)) return r;
    const LONG w = std::clamp(std::lround((r.right - r.left) * ratio), 1L, work.right - work.left);
    const LONG h = std::clamp(std::lround((r.bottom - r.top) * ratio), 1L, work.bottom - work.top);
    const LONG x = std::clamp(r.left + (r.right - r.left - w) / 2, work.left, work.right - w);
    const LONG y = std::clamp(r.top + (r.bottom - r.top - h) / 2, work.top, work.bottom - h);
    return {x, y, x + w, y + h};
}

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
    measureDisplays(out);
    return out;
}

bool setDisplayPositions(const std::vector<std::pair<std::wstring, POINT>>& positions) {
    UINT32 np = 0, nm = 0;
    if (GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &np, &nm) != ERROR_SUCCESS) return false;
    std::vector<DISPLAYCONFIG_PATH_INFO> paths(np);
    std::vector<DISPLAYCONFIG_MODE_INFO> modes(nm);
    if (QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &np, paths.data(), &nm, modes.data(), nullptr) != ERROR_SUCCESS) return false;
    paths.resize(np);
    modes.resize(nm);
    int changed = 0;
    for (const DISPLAYCONFIG_PATH_INFO& p : paths) {
        DISPLAYCONFIG_SOURCE_DEVICE_NAME src{};
        src.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
        src.header.size = sizeof(src);
        src.header.adapterId = p.sourceInfo.adapterId;
        src.header.id = p.sourceInfo.id;
        if (DisplayConfigGetDeviceInfo(&src.header) != ERROR_SUCCESS) continue;
        const UINT32 mi = p.sourceInfo.modeInfoIdx;
        if (mi == DISPLAYCONFIG_PATH_MODE_IDX_INVALID || mi >= modes.size() || modes[mi].infoType != DISPLAYCONFIG_MODE_INFO_TYPE_SOURCE)
            continue;
        for (const auto& [device, at] : positions)
            if (_wcsicmp(device.c_str(), src.viewGdiDeviceName) == 0) {
                modes[mi].sourceMode.position = POINTL{at.x, at.y};
                ++changed;
            }
    }
    if (!changed) return false;
    const LONG r = SetDisplayConfig(np, paths.data(), nm, modes.data(),
                                    SDC_APPLY | SDC_USE_SUPPLIED_DISPLAY_CONFIG | SDC_ALLOW_CHANGES | SDC_SAVE_TO_DATABASE);
    TLOG("displays: SetDisplayConfig for %d monitor(s): %ld", changed, r);
    return r == ERROR_SUCCESS;
}

MonitorInfo primaryMonitor() {
    return primaryDisplay(enumerateMonitors());
}

} // namespace tahoe
