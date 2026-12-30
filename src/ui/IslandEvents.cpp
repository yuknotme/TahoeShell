#include "ui/Island.h"
#include "core/Lang.h"
#include "core/Focus.h"

namespace tahoe {
void Island::clearSystemEvents(unsigned keepMask) {
    const auto remove=[&](const Banner& b) {
        return (b.kind==BannerKind::Device || b.kind==BannerKind::Charging || b.kind==BannerKind::LowBattery) &&
               !(keepMask&sourceBit(b.source));
    };
    if(!banners_.empty() && remove(banners_.front())) bannerVisible(false);
    if(std::erase_if(banners_,remove)) apply();
    if(!(keepMask&sourceBit(EventSource::Power))) lastBattery_=-1;
}

void Island::systemEvent(const IslandEvent& event) {
    const auto& t=env_.cfg->theme().island;
    if(!t.enabled || suppressed_ || expanded_ || dropping_ || capture_.on || focus::active(t.focusUntil)) return;
    const bool on=event.change!=IslandEvent::Disconnected && event.change!=IslandEvent::Unplugged;
    const wchar_t* title=nullptr;
    switch(event.source) {
    case EventSource::Audio:
        if(t.audioEvents) title=on?L"Вывод звука":L"Устройство вывода отключено";
        break;
    case EventSource::Network:
        if(t.networkEvents) title=on?L"Подключено к сети":L"Нет подключения к сети";
        break;
    case EventSource::Power:
        if(t.charging) title=on?L"Аккумулятор заряжен":L"Работа от аккумулятора";
        break;
    case EventSource::Bluetooth:
        if(t.bluetoothEvents) title=on?L"Bluetooth подключён":L"Bluetooth отключён";
        break;
    case EventSource::Gamepad:
        if(t.gamepadEvents) title=on?L"Геймпад подключён":L"Геймпад отключён";
        break;
    case EventSource::Usb:
        if(t.usbEvents) title=on?L"USB подключён":L"USB отключён";
        break;
    default: return;
    }
    if(!title) return;
    Banner b;
    b.kind=BannerKind::Device;b.connected=on;b.source=event.source;
    b.title=lang::tr(title);b.text=event.name;b.received=GetTickCount64();
    if(event.count>1) b.text+=L"  +"+std::to_wstring(event.count-1);
    b.hold=std::clamp(env_.cfg->motion().island.chargeHold,1.6,3.0);
    // Изменение звукового выхода и уведомление от Bluetooth могут прийти в любом порядке.
    auto pair=[](EventSource a,EventSource c) {
        if(a==EventSource::Usb && c==EventSource::Gamepad) return true;
        return (a==EventSource::Bluetooth || a==EventSource::Usb) && c==EventSource::Audio;
    };
    for(const auto& old:banners_) {
        if(old.kind==BannerKind::Device && b.received-old.received<1400 && old.connected==on && pair(b.source,old.source)) return;
    }
    const auto replace=[&](const Banner& old){
        if(old.kind!=BannerKind::Device) return false;
        return old.source==b.source || (b.received-old.received<1400 && old.connected==on && pair(old.source,b.source));
    };
    if(!banners_.empty() && replace(banners_.front())) bannerVisible(false);
    std::erase_if(banners_,replace);
    pushBanner(std::move(b));
}
} // namespace tahoe
