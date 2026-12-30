#pragma once
#include "common.h"
#include "core/IslandEvents.h"

#include <condition_variable>
#include <thread>

struct _L2_NOTIFICATION_DATA; // WLAN_NOTIFICATION_DATA (wlanapi.h)

namespace tahoe {

struct WifiNetwork {
    std::wstring ssid;
    std::wstring profile;   // сохранённый профиль Windows (можно подключиться без пароля)
    int signal = 0;         // 0..100
    bool secured = false, connected = false;
    GUID iface{};
};

struct BluetoothDevice {
    std::wstring name;
    bool connected = false;
    std::string symbol;     // символ SF по классу устройства
    std::wstring kind;      // тип по классу устройства: «Наушники», «Клавиатура»…
    std::wstring address;   // AA:BB:CC:DD:EE:FF
    std::wstring lastUsed;  // когда подключали в последний раз (местное время), пусто — неизвестно
};

struct AudioOutput {
    std::wstring id, name;
    bool isDefault = false;
};

// Списки для подробных панелей Пункта управления: сети Wi-Fi (WlanAPI), сопряжённые устройства
// Bluetooth (BluetoothAPIs), выходы звука (Core Audio). Опрос — в своём потоке; готовность →
// WM_APP_DEVICES окну notify (wParam: 1 — Wi-Fi, 2 — Bluetooth, 3 — звук).
class DeviceLists {
public:
    enum Kind { WiFi = 1, Bluetooth = 2, Audio = 3, UsbDevices = 4, Gamepads = 5 };
    void start(HWND notify);
    void stop();
    void request(Kind kind);              // перечитать (Wi-Fi — со сканированием эфира)
    void connectWifi(const WifiNetwork& n);
    void setDefaultOutput(const std::wstring& id);

    std::vector<WifiNetwork> wifi() const;
    std::vector<BluetoothDevice> bluetooth() const;
    std::vector<AudioOutput> outputs() const;
    DeviceNames accessories(Kind kind) const;

private:
    void worker();
    bool readWifi(bool scan); // true — список сетей изменился
    // Уведомление службы WLAN (чужой поток пула): только поставить в очередь перечитывание без сканирования
    // (_L2_NOTIFICATION_DATA* — это PWLAN_NOTIFICATION_DATA, без wlanapi.h в заголовке)
    static void CALLBACK onWlanNotify(_L2_NOTIFICATION_DATA* data, PVOID ctx);
    static constexpr int kWifiRefresh = 1 << 8; // бит want_: перечитать Wi-Fi без нового сканирования
    bool readBluetooth();
    void readAccessories(int want);
    DeviceNames usb_,gamepads_;
    void readOutputs();

    HWND notify_ = nullptr;
    std::thread thread_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool quit_ = false;
    int want_ = 0;                        // биты Kind
    std::vector<std::pair<int, std::wstring>> jobs_; // 1 — подключить Wi-Fi (профиль), 2 — выход звука (id)
    std::vector<WifiNetwork> wifi_;
    std::vector<BluetoothDevice> bt_;
    std::vector<AudioOutput> outputs_;
    GUID wifiIface_{};
    ULONGLONG lastScan_ = 0;
};

} // namespace tahoe
