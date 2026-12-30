#pragma once
#include "common.h"
#include "platform/CallbackTarget.h"
#include "platform/SerialJobs.h"

#include <condition_variable>
#include <thread>

namespace tahoe {

// Проводной сетевой адаптер (физический, не виртуальный)
struct EthernetAdapter {
    std::wstring alias;       // имя подключения в Windows («Ethernet», «Ethernet 2») — по нему включают и выключают
    std::wstring description; // модель адаптера («Realtek PCIe 2.5GbE Family Controller»)
    bool enabled = true;      // адаптер включён (выключенный — как «Отключить» в «Сетевых подключениях»)
    bool up = false;          // кабель подключён, есть связь
    uint64_t speed = 0;       // бит/с
    std::wstring ipv4;
};

struct ConnectivityState {
    bool hasWifi = false, wifiOn = false;
    std::wstring ssid;              // сеть Wi-Fi, к которой подключены
    bool hasBluetooth = false, bluetoothOn = false;
    bool online = false;            // есть интернет (любой)
    std::vector<EthernetAdapter> ethernet;
    bool ethernetUp() const {
        return std::any_of(ethernet.begin(), ethernet.end(), [](const EthernetAdapter& a) { return a.up; });
    }
};

// Wi-Fi / Bluetooth (Windows.Devices.Radios), имя сети (WlanAPI), наличие интернета (Network List Manager).
// Всё асинхронное — в своём MTA-потоке; изменения → WM_APP_RADIO окну notify.
class ConnectivityService {
public:
    ~ConnectivityService() { stop(); }
    void start(HWND notify);
    void stop();
    ConnectivityState state() const;
    void setWifi(bool on);
    void setBluetooth(bool on);
    // Включить / выключить проводной адаптер (нужны права администратора — Windows спросит; в своём потоке)
    void setEthernet(const std::wstring& alias, bool on);
    void refresh(); // перечитать (например, при открытии Пункта управления)

private:
    CallbackTarget<ConnectivityService> signals_;
    SerialJobs switches_;
    void worker();
    HANDLE ipNotify_ = nullptr; // NotifyIpInterfaceChange: адаптер подключили, отключили, сменился адрес

    HWND notify_ = nullptr;
    std::thread thread_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    ConnectivityState state_;
    int wantWifi_ = -1, wantBluetooth_ = -1;
    bool refresh_ = true;
    std::atomic<bool> quit_ = false;
    bool rescanRadios_ = false;                 // модуль Wi-Fi / Bluetooth появился или пропал — найти заново
    std::atomic<bool> radiosEnumerated_{false}; // наблюдатель модулей перечислил уже имеющиеся (дальше — настоящие перемены)
};

} // namespace tahoe
