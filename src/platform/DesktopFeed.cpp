#include "platform/DesktopFeed.h"
#include "platform/DesktopShell.h"
#include "platform/LocalPreview.h"

namespace tahoe::board {
namespace {
uint64_t ticks(FILETIME f){return (uint64_t(f.dwHighDateTime)<<32)|f.dwLowDateTime;}
}
Folder readFolder(const std::vector<MonitorInfo>& monitors,const std::atomic<bool>& stop) {
    Folder out;
    if(monitors.empty() || stop) return out;
    desk::View source;
    if(!source.attach() || stop) return out;
    if(source.info().iconsHidden) {out.state=Folder::Hidden;return out;}
    bool complete=false;
    auto items=source.items(2048,&complete,&stop);
    if(!complete) {out.state=Folder::TooLarge;return out;}
    int primary=0;
    for(int i=0;i<int(monitors.size());++i) if(monitors[i].primary) primary=i;
    for(auto& entry:items) {
        if(stop) return {};
        File item;
        item.special=!entry.fileSystem;
        item.folder=entry.folder;
        item.link=entry.link;
        item.path=item.special?entry.parsing:entry.path;
        item.name=entry.name;
        if(item.path.empty() || item.name.empty()) return {};
        if(item.special && !item.path.starts_with(L"::{") && !item.path.starts_with(L"shell:::")) return {};
        item.screen=IsRectEmpty(&entry.icon)?primary:destination(monitors,{entry.icon.left,entry.icon.top});
        if(item.screen<0) item.screen=primary;
        if(!item.special && preview::fixedDisk(item.path)) {
            WIN32_FILE_ATTRIBUTE_DATA attr{};
            if(GetFileAttributesExW(item.path.c_str(),GetFileExInfoStandard,&attr)) {
                item.local=preview::present(attr.dwFileAttributes);
                item.write=ticks(attr.ftLastWriteTime);
                SYSTEMTIME utc{},local{};
                if(FileTimeToSystemTime(&attr.ftLastWriteTime,&utc) && SystemTimeToTzSpecificLocalTime(nullptr,&utc,&local))
                    item.day=dayNumber(local);
            }
        }
        out.files.push_back(std::move(item));
    }
    out.state=Folder::Ready;
    return out;
}
void Load::sample(bool usage,bool power) {
    if(usage) {
        FILETIME i{},k{},u{};
        if(GetSystemTimes(&i,&k,&u)) {
            auto elapsed=ticks(k)+ticks(u),rest=ticks(i);
            if(totalTime && elapsed>totalTime && rest>=idle)
                cpu=std::clamp(1.f-float(rest-idle)/float(elapsed-totalTime),0.f,1.f);
            totalTime=elapsed;idle=rest;
        } else cpu=-1;
        MEMORYSTATUSEX m{sizeof(m)};
        if(GlobalMemoryStatusEx(&m) && m.ullTotalPhys) {
            total=double(m.ullTotalPhys)/1073741824.;
            used=total-double(m.ullAvailPhys)/1073741824.;
            ram=float(used/total);
        } else ram=-1;
    }
    if(power) {
        SYSTEM_POWER_STATUS p{};
        battery=charging=plugged=false;percent=255;
        if(GetSystemPowerStatus(&p)) {
            battery=(p.BatteryFlag!=255 && !(p.BatteryFlag&128)) || p.BatteryLifePercent<=100;
            charging=battery && p.BatteryFlag!=255 && (p.BatteryFlag&8);
            plugged=p.ACLineStatus==1;
            if(battery && p.BatteryLifePercent<=100) percent=p.BatteryLifePercent;
        }
    }
}
} // namespace tahoe::board
