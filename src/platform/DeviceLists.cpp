#include "platform/DeviceLists.h"
#include "core/Log.h"

#include <mmreg.h>
#include <bluetoothapis.h>
#include <functiondiscoverykeys_devpkey.h>
#include <mmdeviceapi.h>
#include <wlanapi.h>

namespace tahoe {

namespace {

// Смена устройства вывода по умолчанию: публичного API нет, этим интерфейсом пользуется панель звука Windows
// (и все известные переключатели устройств) с Windows 7.
MIDL_INTERFACE("f8679f50-850a-41cf-9c72-430f290290c8")
IPolicyConfig : public IUnknown {
public:
    virtual HRESULT STDMETHODCALLTYPE GetMixFormat(PCWSTR, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetDeviceFormat(PCWSTR, INT, WAVEFORMATEX**) = 0;
    virtual HRESULT STDMETHODCALLTYPE ResetDeviceFormat(PCWSTR) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDeviceFormat(PCWSTR, WAVEFORMATEX*, WAVEFORMATEX*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetProcessingPeriod(PCWSTR, INT, PINT64, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetProcessingPeriod(PCWSTR, PINT64) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetShareMode(PCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetShareMode(PCWSTR, void*) = 0;
    virtual HRESULT STDMETHODCALLTYPE GetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetPropertyValue(PCWSTR, const PROPERTYKEY&, PROPVARIANT*) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetDefaultEndpoint(PCWSTR id, ERole role) = 0;
    virtual HRESULT STDMETHODCALLTYPE SetEndpointVisibility(PCWSTR, INT) = 0;
};
const CLSID kPolicyConfigClient = {0x870af99c, 0x171d, 0x4f9e, {0xaf, 0x0d, 0xe6, 0x3d, 0xf4, 0x0c, 0x2b, 0xc9}};

std::string symbolForClass(ULONG cod) {
    const ULONG major = (cod >> 8) & 0x1F, minor = (cod >> 2) & 0x3F;
    switch (major) {
    case 0x01: return "laptopcomputer";
    case 0x02: return "iphone";
    case 0x04: return minor == 0x06 || minor == 0x01 ? "headphones" : "hifispeaker";
    case 0x05: return (minor & 0x10) ? "keyboard" : (minor & 0x20) ? "computermouse" : "gamecontroller";
    default: return "dot.radiowaves.left.and.right";
    }
}

std::wstring kindForClass(ULONG cod) {
    const ULONG major = (cod >> 8) & 0x1F, minor = (cod >> 2) & 0x3F;
    switch (major) {
    case 0x01: return L"Компьютер";
    case 0x02: return L"Телефон";
    case 0x04: return minor == 0x06 || minor == 0x01 ? L"Наушники" : L"Колонка";
    case 0x05: return (minor & 0x10) ? L"Клавиатура" : (minor & 0x20) ? L"Мышь" : L"Игровой контроллер";
    case 0x06: return L"Принтер или сканер";
    default: return L"Устройство";
    }
}

std::wstring formatTime(const SYSTEMTIME& utc) {
    if (utc.wYear < 2000) return {};
    SYSTEMTIME local{};
    if (!SystemTimeToTzSpecificLocalTime(nullptr, &utc, &local)) return {};
    wchar_t date[64] = {}, time[32] = {};
    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_LONGDATE, &local, nullptr, date, 64, nullptr);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &local, nullptr, time, 32);
    return std::wstring(date) + L", " + time;
}

} // namespace

void DeviceLists::start(HWND notify) {
    notify_ = notify;
    thread_ = std::thread([this] { worker(); });
}

void DeviceLists::stop() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void DeviceLists::request(Kind kind) {
    {
        std::lock_guard lock(mutex_);
        want_ |= 1 << kind;
    }
    cv_.notify_all();
}

void DeviceLists::connectWifi(const WifiNetwork& n) {
    {
        std::lock_guard lock(mutex_);
        jobs_.push_back({1, n.profile});
        wifiIface_ = n.iface;
    }
    cv_.notify_all();
}

void DeviceLists::setDefaultOutput(const std::wstring& id) {
    {
        std::lock_guard lock(mutex_);
        jobs_.push_back({2, id});
        for (auto& o : outputs_) o.isDefault = o.id == id; // сразу отметить выбранное
    }
    cv_.notify_all();
}

std::vector<WifiNetwork> DeviceLists::wifi() const {
    std::lock_guard lock(mutex_);
    return wifi_;
}
std::vector<BluetoothDevice> DeviceLists::bluetooth() const {
    std::lock_guard lock(mutex_);
    return bt_;
}
std::vector<AudioOutput> DeviceLists::outputs() const {
    std::lock_guard lock(mutex_);
    return outputs_;
}

void CALLBACK DeviceLists::onWlanNotify(PWLAN_NOTIFICATION_DATA data, PVOID ctx) {
    if (!data || data->NotificationSource != WLAN_NOTIFICATION_SOURCE_ACM) return;
    switch (data->NotificationCode) {
    case wlan_notification_acm_scan_complete:
    case wlan_notification_acm_scan_fail:
    case wlan_notification_acm_connection_complete:
    case wlan_notification_acm_disconnected: break;
    default: return;
    }
    auto* self = static_cast<DeviceLists*>(ctx);
    {
        std::lock_guard lock(self->mutex_);
        self->want_ |= kWifiRefresh;
    }
    self->cv_.notify_all();
}

void DeviceLists::worker() {
    CoInitializeEx(nullptr, COINIT_MULTITHREADED);
    // WlanScan только просит драйвер просканировать эфир, ответ — позже; а список читался сразу после него (старый кэш
    // Windows) и больше не обновлялся, пока панель Wi-Fi не откроют снова: новые сети не появлялись, «Поиск сетей…»
    // висел, после подключения отметка оставалась на прежней сети. Теперь служба слушает WLAN (сканирование закончено
    // или не удалось, подключились, отключились) и по этим событиям перечитывает список — без нового сканирования.
    // Обратный вызов приходит в потоке пула WLAN — он только ставит бит в want_ под замком.
    HANDLE wlanNotify = nullptr;
    {
        DWORD ver = 0;
        if (WlanOpenHandle(2, nullptr, &ver, &wlanNotify) == ERROR_SUCCESS) {
            const DWORD r = WlanRegisterNotification(wlanNotify, WLAN_NOTIFICATION_SOURCE_ACM, TRUE, &DeviceLists::onWlanNotify,
                                                     this, nullptr, nullptr);
            if (r != ERROR_SUCCESS) {
                TLOG("devices: WlanRegisterNotification -> %lu", r);
                WlanCloseHandle(wlanNotify, nullptr);
                wlanNotify = nullptr;
            }
        } else wlanNotify = nullptr; // служба WLAN не запущена (ПК без Wi-Fi) — уведомлений нет
    }
    for (;;) {
        int want = 0;
        std::vector<std::pair<int, std::wstring>> jobs;
        GUID iface{};
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [&] { return quit_ || want_ || !jobs_.empty(); });
            if (quit_) break;
            want = want_;
            want_ = 0;
            jobs.swap(jobs_);
            iface = wifiIface_;
        }
        for (auto& [kind, arg] : jobs) {
            if (kind == 1) {
                // Подключение по сохранённому профилю (как клик по известной сети в macOS)
                HANDLE h = nullptr;
                DWORD ver = 0;
                if (WlanOpenHandle(2, nullptr, &ver, &h) == ERROR_SUCCESS) {
                    WLAN_CONNECTION_PARAMETERS p{};
                    p.wlanConnectionMode = wlan_connection_mode_profile;
                    p.strProfile = arg.c_str();
                    p.dot11BssType = dot11_BSS_type_any;
                    DWORD r = WlanConnect(h, &iface, &p, nullptr);
                    TLOG("devices: wifi connect '%s' -> %lu", narrow(arg).c_str(), r);
                    WlanCloseHandle(h, nullptr);
                }
                // Перечитать без сканирования (сканирование мешает подключению); новое состояние принесёт
                // connection_complete от службы WLAN
                want |= kWifiRefresh;
            } else if (kind == 2) {
                ComPtr<IPolicyConfig> policy;
                if (SUCCEEDED(CoCreateInstance(kPolicyConfigClient, nullptr, CLSCTX_ALL, __uuidof(IPolicyConfig), (void**)&policy))) {
                    for (ERole role : {eConsole, eMultimedia, eCommunications}) policy->SetDefaultEndpoint(arg.c_str(), role);
                }
                want |= 1 << Audio;
            }
        }
        if (want & (1 << WiFi)) {
            readWifi(true);
            PostMessageW(notify_, WM_APP_DEVICES, WiFi, 0);
        } else if (want & kWifiRefresh) {
            // Событие WLAN: окну — только если список правда изменился (Windows сама сканирует эфир в фоне, и
            // каждое такое сканирование будило бы окно зря)
            if (readWifi(false)) PostMessageW(notify_, WM_APP_DEVICES, WiFi, 0);
        }
        if (want & ((1 << UsbDevices) | (1 << Gamepads))) readAccessories(want);
        if ((want & (1 << Bluetooth)) && readBluetooth()) {
            PostMessageW(notify_, WM_APP_DEVICES, Bluetooth, 0);
        }
        if (want & (1 << Audio)) {
            readOutputs();
            PostMessageW(notify_, WM_APP_DEVICES, Audio, 0);
        }
    }
    if (wlanNotify) {
        // Без замка mutex_: отписка ждёт, пока идущий обратный вызов (он берёт mutex_) закончится
        WlanRegisterNotification(wlanNotify, WLAN_NOTIFICATION_SOURCE_NONE, TRUE, nullptr, nullptr, nullptr, nullptr);
        WlanCloseHandle(wlanNotify, nullptr);
    }
    CoUninitialize();
}

bool DeviceLists::readWifi(bool scan) {
    std::vector<WifiNetwork> out;
    HANDLE h = nullptr;
    DWORD ver = 0;
    if (WlanOpenHandle(2, nullptr, &ver, &h) != ERROR_SUCCESS) return false;
    PWLAN_INTERFACE_INFO_LIST ifs = nullptr;
    if (WlanEnumInterfaces(h, nullptr, &ifs) == ERROR_SUCCESS && ifs) {
        for (DWORD i = 0; i < ifs->dwNumberOfItems; ++i) {
            const GUID g = ifs->InterfaceInfo[i].InterfaceGuid;
            // Сканирование эфира — не чаще раза в 8 с (драйвер всё равно отдаёт кэш)
            if (scan && GetTickCount64() - lastScan_ > 8000) {
                WlanScan(h, &g, nullptr, nullptr, nullptr);
                lastScan_ = GetTickCount64();
            }
            PWLAN_AVAILABLE_NETWORK_LIST nets = nullptr;
            if (WlanGetAvailableNetworkList(h, &g, 0, nullptr, &nets) == ERROR_SUCCESS && nets) {
                for (DWORD k = 0; k < nets->dwNumberOfItems; ++k) {
                    const auto& n = nets->Network[k];
                    if (n.dot11Ssid.uSSIDLength == 0) continue; // скрытые сети
                    WifiNetwork w;
                    w.ssid = widen(std::string((const char*)n.dot11Ssid.ucSSID, n.dot11Ssid.uSSIDLength));
                    w.profile = n.strProfileName;
                    w.signal = (int)n.wlanSignalQuality;
                    w.secured = n.bSecurityEnabled != FALSE;
                    w.connected = (n.dwFlags & WLAN_AVAILABLE_NETWORK_CONNECTED) != 0;
                    w.iface = g;
                    // Одна строка на сеть: подключённая или с профилем важнее, затем сильнее сигнал
                    auto it = std::find_if(out.begin(), out.end(), [&](const WifiNetwork& x) { return x.ssid == w.ssid; });
                    if (it == out.end()) out.push_back(w);
                    else if (w.connected || (it->profile.empty() && !w.profile.empty()) || w.signal > it->signal) *it = w;
                }
                WlanFreeMemory(nets);
            }
        }
        WlanFreeMemory(ifs);
    }
    WlanCloseHandle(h, nullptr);
    std::sort(out.begin(), out.end(), [](const WifiNetwork& a, const WifiNetwork& b) {
        if (a.connected != b.connected) return a.connected;
        if (a.profile.empty() != b.profile.empty()) return !a.profile.empty();
        return a.signal > b.signal;
    });
    const auto same = [](const WifiNetwork& a, const WifiNetwork& b) {
        return a.ssid == b.ssid && a.profile == b.profile && a.signal == b.signal && a.secured == b.secured &&
               a.connected == b.connected && IsEqualGUID(a.iface, b.iface);
    };
    std::lock_guard lock(mutex_);
    const bool changed = !std::equal(out.begin(), out.end(), wifi_.begin(), wifi_.end(), same);
    wifi_ = std::move(out);
    return changed;
}

bool DeviceLists::readBluetooth() {
    std::vector<BluetoothDevice> out;
    BLUETOOTH_DEVICE_SEARCH_PARAMS p{sizeof(p)};
    p.fReturnAuthenticated = TRUE;
    p.fReturnRemembered = TRUE;
    p.fReturnConnected = TRUE;
    p.fIssueInquiry = FALSE; // только сопряжённые — без долгого поиска в эфире
    BLUETOOTH_DEVICE_INFO info{sizeof(info)};
    HBLUETOOTH_DEVICE_FIND f = BluetoothFindFirstDevice(&p, &info);
    if (f) {
        do {
            BluetoothDevice d;
            d.name = info.szName;
            d.connected = info.fConnected != FALSE;
            d.symbol = symbolForClass(info.ulClassofDevice);
            d.kind = kindForClass(info.ulClassofDevice);
            wchar_t addr[24];
            const BYTE* b = info.Address.rgBytes;
            swprintf_s(addr, L"%02X:%02X:%02X:%02X:%02X:%02X", b[5], b[4], b[3], b[2], b[1], b[0]);
            d.address = addr;
            d.lastUsed = formatTime(info.stLastUsed);
            if (!d.name.empty() && std::none_of(out.begin(), out.end(), [&](const BluetoothDevice& x) { return x.address == d.address; }))
                out.push_back(d);
            info = BLUETOOTH_DEVICE_INFO{sizeof(info)};
        } while (BluetoothFindNextDevice(f, &info));
        BluetoothFindDeviceClose(f);
    } else if(GetLastError()!=ERROR_NO_MORE_ITEMS && GetLastError()!=ERROR_NO_MORE_FILES) return false;
    std::stable_sort(out.begin(), out.end(), [](const BluetoothDevice& a, const BluetoothDevice& b) { return a.connected && !b.connected; });
    std::lock_guard lock(mutex_);
    bt_ = std::move(out);
    return true;
}

void DeviceLists::readOutputs() {
    std::vector<AudioOutput> out;
    ComPtr<IMMDeviceEnumerator> en;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) return;
    std::wstring defId;
    ComPtr<IMMDevice> def;
    if (SUCCEEDED(en->GetDefaultAudioEndpoint(eRender, eMultimedia, &def))) {
        LPWSTR id = nullptr;
        if (SUCCEEDED(def->GetId(&id))) {
            defId = id;
            CoTaskMemFree(id);
        }
    }
    ComPtr<IMMDeviceCollection> col;
    if (SUCCEEDED(en->EnumAudioEndpoints(eRender, DEVICE_STATE_ACTIVE, &col))) {
        UINT n = 0;
        col->GetCount(&n);
        for (UINT i = 0; i < n; ++i) {
            ComPtr<IMMDevice> d;
            if (FAILED(col->Item(i, &d))) continue;
            AudioOutput o;
            LPWSTR id = nullptr;
            if (SUCCEEDED(d->GetId(&id))) {
                o.id = id;
                CoTaskMemFree(id);
            }
            ComPtr<IPropertyStore> props;
            if (SUCCEEDED(d->OpenPropertyStore(STGM_READ, &props))) {
                PROPVARIANT v;
                PropVariantInit(&v);
                if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &v)) && v.vt == VT_LPWSTR) o.name = v.pwszVal;
                PropVariantClear(&v);
            }
            o.isDefault = o.id == defId;
            out.push_back(o);
        }
    }
    std::lock_guard lock(mutex_);
    outputs_ = std::move(out);
}

} // namespace tahoe
