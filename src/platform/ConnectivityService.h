#pragma once
#include "common.h"

#include <condition_variable>
#include <thread>

namespace tahoe {

struct ConnectivityState {
    bool hasWifi = false, wifiOn = false;
    std::wstring ssid;              // сеть Wi-Fi, к которой подключены
    bool hasBluetooth = false, bluetoothOn = false;
    bool online = false;            // есть интернет (любой)
};

// Wi-Fi / Bluetooth (Windows.Devices.Radios), имя сети (WlanAPI), наличие интернета (Network List Manager).
// Всё асинхронное — в своём MTA-потоке; изменения → WM_APP_RADIO окну notify.
class ConnectivityService {
public:
    void start(HWND notify);
    void stop();
    ConnectivityState state() const;
    void setWifi(bool on);
    void setBluetooth(bool on);
    void refresh(); // перечитать (например, при открытии Пункта управления)

private:
    struct Impl;
    void worker();

    HWND notify_ = nullptr;
    std::thread thread_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    ConnectivityState state_;
    int wantWifi_ = -1, wantBluetooth_ = -1;
    bool refresh_ = true, quit_ = false;
};

} // namespace tahoe
