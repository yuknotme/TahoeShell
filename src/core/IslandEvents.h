#pragma once
#include "common.h"
#include <array>
#include <map>

namespace tahoe {
enum class EventSource : unsigned { Audio, Network, Bluetooth, Usb, Gamepad, Power, Count };
struct IslandEvent {
    EventSource source{};
    enum Change {Connected,Disconnected,Changed,Charged,Unplugged} change=Connected;
    std::wstring name;
    unsigned count=1;
};
constexpr unsigned sourceBit(EventSource source){return 1u<<unsigned(source);}
using DeviceNames=std::map<std::wstring,std::wstring>;

// Сравниваем только две последовательные достоверные выборки одного источника.
// Первый снимок после включения или разблокировки не создаёт баннеров.
class IslandEvents {
    struct Sample {DeviceNames devices;bool valid=false;};
    std::array<Sample,size_t(EventSource::Count)> samples_{};
    unsigned mask_=0;
public:
    bool wants(EventSource s) const {return (mask_&sourceBit(s))!=0;}
    bool configure(unsigned mask) {
        if(mask_==mask) return false;
        for(unsigned i=0;i<samples_.size();++i)
            if((mask_^mask)&(1u<<i)) samples_[i]={};
        mask_=mask;
        return true;
    }
    std::optional<IslandEvent> update(EventSource source,DeviceNames now) {
        if(!wants(source) || now.size()>256) return {};
        auto& previous=samples_[size_t(source)];
        std::optional<IslandEvent> result;
        if(previous.valid) {
            const auto& old=previous.devices;
            IslandEvent event{source};
            event.count=0;
            unsigned removed=0;
            for(auto& [id,name]:now) if(!old.contains(id)) {event.name=name;++event.count;}
            for(auto& [id,name]:old) if(!now.contains(id)) {if(!event.count) event.name=name;++removed;}
            if(event.count || removed) {
                if(!event.count){event.change=IslandEvent::Disconnected;event.count=removed;}
                else if(removed && (source==EventSource::Network || source==EventSource::Audio)) event.change=IslandEvent::Changed;
                if(event.name.size()>160) event.name.resize(160);
                // Имена из Bluetooth, SSID и описаний драйвера — одна строка.
                for(auto& c:event.name) if(c<L' ' || (c>=0x2028 && c<=0x202e) || (c>=0x2066 && c<=0x2069)) c=L' ';
                if(!event.name.empty() && event.name.back()>=0xd800 && event.name.back()<=0xdbff) event.name.pop_back();
                result=std::move(event);
            }
        }
        previous.devices=std::move(now);
        previous.valid=true;
        return result;
    }
};
} // namespace tahoe
