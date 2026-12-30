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
    float relativeSize = 1; // короткая сторона в логических точках относительно главного экрана
};

bool validDisplays(const std::vector<MonitorInfo>& monitors);
bool sameDisplays(const std::vector<MonitorInfo>& a, const std::vector<MonitorInfo>& b);
MonitorInfo primaryDisplay(const std::vector<MonitorInfo>& monitors);
void measureDisplays(std::vector<MonitorInfo>& monitors);
// Координаты WINDOWPLACEMENT обычных окон отсчитываются от рабочей области. WS_EX_TOOLWINDOW — от экрана.
RECT placementOnScreen(RECT normal, const RECT& monitor, const RECT& work, bool toolWindow);
// Сохраним центр и размер в точках, но оставим всё окно в рабочей области нового монитора.
RECT fitToWorkArea(RECT window, const RECT& work, float ratio = 1);
std::vector<MonitorInfo> enumerateMonitors();
// Код модели монитора (PnP: «WAM2700») по имени устройства («\\.\DISPLAY1»); пусто — не узнали
std::wstring monitorPnpId(const std::wstring& device);
MonitorInfo primaryMonitor();
// Расставить мониторы: новый левый верхний угол (px рабочего стола) по имени устройства («\\.\DISPLAY2»). Через
// SetDisplayConfig, как «Параметры» Windows: [M] опыт 27.10.2026 — ChangeDisplaySettingsEx записывал место в реестр, а
// применение отвечало «неверный параметр» (−5), и расстановка оставалась прежней. Основной должен остаться в (0, 0)
bool setDisplayPositions(const std::vector<std::pair<std::wstring, POINT>>& positions);

} // namespace tahoe
