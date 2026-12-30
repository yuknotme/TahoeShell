#pragma once
#include "platform/Monitors.h"

namespace tahoe::placement {
std::vector<MonitorInfo> ordered(std::vector<MonitorInfo> list);
uint64_t identity(const std::vector<MonitorInfo>& list);
RECT project(RECT old,const MonitorInfo& from,const MonitorInfo& dest,bool resizable=true);
bool movable(HWND w,bool allowMinimized=false);
bool move(HWND w,const MonitorInfo& dest,bool allowMinimized=false);
} // namespace tahoe::placement
