#include "platform/ConnectivityService.h"
#include "core/Log.h"

#include "settings/WinSettings.h"

#include <winsock2.h>
#include <ws2ipdef.h>
#include <iphlpapi.h>
#include <netlistmgr.h>
#include <wlanapi.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Enumeration.h>
#include <winrt/Windows.Devices.Radios.h>

namespace tahoe {

namespace radios = winrt::Windows::Devices::Radios;
namespace devenum = winrt::Windows::Devices::Enumeration;

namespace {

std::wstring currentSsid() {
    std::wstring ssid;
    HANDLE h = nullptr;
    DWORD ver = 0;
    if (WlanOpenHandle(2, nullptr, &ver, &h) != ERROR_SUCCESS) return ssid;
    PWLAN_INTERFACE_INFO_LIST list = nullptr;
    if (WlanEnumInterfaces(h, nullptr, &list) == ERROR_SUCCESS && list) {
        for (DWORD i = 0; i < list->dwNumberOfItems && ssid.empty(); ++i) {
            auto& info = list->InterfaceInfo[i];
            if (info.isState != wlan_interface_state_connected) continue;
            PWLAN_CONNECTION_ATTRIBUTES attr = nullptr;
            DWORD size = 0;
            if (WlanQueryInterface(h, &info.InterfaceGuid, wlan_intf_opcode_current_connection, nullptr, &size,
                                   reinterpret_cast<void**>(&attr), nullptr) == ERROR_SUCCESS && attr) {
                auto& s = attr->wlanAssociationAttributes.dot11Ssid;
                ssid = widen(std::string_view(reinterpret_cast<const char*>(s.ucSSID), s.uSSIDLength));
                WlanFreeMemory(attr);
            }
        }
        WlanFreeMemory(list);
    }
    WlanCloseHandle(h, nullptr);
    return ssid;
}

// Физические проводные адаптеры (без виртуальных — Hyper-V, VPN, фильтров): состояние, скорость, адрес IPv4
std::vector<EthernetAdapter> ethernetAdapters() {
    std::vector<EthernetAdapter> out;
    PMIB_IF_TABLE2 table = nullptr;
    if (GetIfTable2(&table) != NO_ERROR || !table) return out;
    PMIB_UNICASTIPADDRESS_TABLE addrs = nullptr;
    GetUnicastIpAddressTable(AF_INET, &addrs);
    for (ULONG i = 0; i < table->NumEntries; ++i) {
        const MIB_IF_ROW2& r = table->Table[i];
        if (r.Type != IF_TYPE_ETHERNET_CSMACD || !r.InterfaceAndOperStatusFlags.HardwareInterface ||
            r.InterfaceAndOperStatusFlags.FilterInterface || r.InterfaceAndOperStatusFlags.EndPointInterface)
            continue;
        EthernetAdapter a;
        a.alias = r.Alias;
        a.description = r.Description;
        a.enabled = r.OperStatus != IfOperStatusNotPresent && r.AdminStatus == NET_IF_ADMIN_STATUS_UP;
        a.up = r.OperStatus == IfOperStatusUp;
        a.speed = std::max(r.ReceiveLinkSpeed, r.TransmitLinkSpeed);
        for (ULONG k = 0; addrs && k < addrs->NumEntries && a.up; ++k) {
            const MIB_UNICASTIPADDRESS_ROW& ar = addrs->Table[k];
            if (ar.InterfaceLuid.Value != r.InterfaceLuid.Value || ar.Address.si_family != AF_INET) continue;
            wchar_t buf[32] = {};
            const BYTE* b = reinterpret_cast<const BYTE*>(&ar.Address.Ipv4.sin_addr);
            swprintf_s(buf, L"%u.%u.%u.%u", b[0], b[1], b[2], b[3]);
            a.ipv4 = buf;
            break;
        }
        // Один адаптер Windows иногда показывает дважды (до и после установки драйвера) — по имени подключения один раз
        if (std::none_of(out.begin(), out.end(), [&](const EthernetAdapter& o) { return o.alias == a.alias; })) out.push_back(std::move(a));
    }
    if (addrs) FreeMibTable(addrs);
    FreeMibTable(table);
    return out;
}

bool isOnline() {
    ComPtr<INetworkListManager> nlm;
    if (FAILED(CoCreateInstance(CLSID_NetworkListManager, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&nlm)))) return true;
    NLM_CONNECTIVITY c = NLM_CONNECTIVITY_DISCONNECTED;
    nlm->GetConnectivity(&c);
    return (c & (NLM_CONNECTIVITY_IPV4_INTERNET | NLM_CONNECTIVITY_IPV6_INTERNET)) != 0;
}

} // namespace

void ConnectivityService::start(HWND notify) {
    notify_ = notify;
    thread_ = std::thread([this] { worker(); });
}

void ConnectivityService::stop() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

ConnectivityState ConnectivityService::state() const {
    std::lock_guard lock(mutex_);
    return state_;
}

void ConnectivityService::setWifi(bool on) {
    std::lock_guard lock(mutex_);
    wantWifi_ = on ? 1 : 0;
    state_.wifiOn = on; // сразу показываем новое состояние, подтверждение придёт событием
    cv_.notify_one();
}

void ConnectivityService::setBluetooth(bool on) {
    std::lock_guard lock(mutex_);
    wantBluetooth_ = on ? 1 : 0;
    state_.bluetoothOn = on;
    cv_.notify_one();
}

void ConnectivityService::setEthernet(const std::wstring& alias, bool on) {
    // Запуск с правами ждёт окно подтверждения Windows — не в потоке окон
    std::thread([this, alias, on] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        // Имя подключения — шестнадцатеричной строкой UTF-16 (пробелы и кавычки в имени не ломают командную строку)
        std::wstring hex;
        for (wchar_t ch : alias) {
            wchar_t b[8];
            swprintf_s(b, L"%04X", (unsigned)ch);
            hex += b;
        }
        if (!win::runElevated(std::wstring(L"ethernet ") + hex + (on ? L" on" : L" off"))) TLOG("connectivity: ethernet switch failed");
        CoUninitialize();
        refresh();
    }).detach();
}

void ConnectivityService::refresh() {
    std::lock_guard lock(mutex_);
    refresh_ = true;
    cv_.notify_one();
}

void ConnectivityService::worker() {
    SetThreadDescription(GetCurrentThread(), L"TahoeShell Connectivity");
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    radios::Radio wifi{nullptr}, bt{nullptr};
    winrt::event_token wifiToken{}, btToken{};
    bool accessGranted = false;
    // Модули искались один раз при старте: USB-адаптер Bluetooth, вставленный позже, модуль, который драйвер пересоздал
    // после сна, или служба модулей, не готовая при входе в Windows, — до перезапуска оболочки hasWifi / hasBluetooth
    // оставались прежними (а у старого объекта Radio не менялось состояние). Теперь — заново при каждом появлении или
    // пропаже модуля (наблюдатель ниже); подписка на StateChanged снимается со старых объектов и ставится на новые.
    const auto findRadios = [&] {
        try {
            if (wifi) wifi.StateChanged(wifiToken);
            if (bt) bt.StateChanged(btToken);
        } catch (...) {
        } // модуль уже удалён — снимать нечего
        wifi = nullptr;
        bt = nullptr;
        wifiToken = btToken = {};
        try {
            if (!accessGranted) {
                radios::Radio::RequestAccessAsync().get();
                accessGranted = true;
            }
            for (auto&& r : radios::Radio::GetRadiosAsync().get()) {
                if (r.Kind() == radios::RadioKind::WiFi && !wifi) wifi = r;
                if (r.Kind() == radios::RadioKind::Bluetooth && !bt) bt = r;
            }
            if (wifi) wifiToken = wifi.StateChanged([this](auto&&, auto&&) { refresh(); });
            if (bt) btToken = bt.StateChanged([this](auto&&, auto&&) { refresh(); });
        } catch (const winrt::hresult_error& e) {
            TLOG("connectivity: radios unavailable 0x%08x", (unsigned)e.code());
        }
        TLOG("connectivity: wifi=%d bluetooth=%d", (bool)wifi, (bool)bt);
    };
    findRadios();
    // Наблюдатель модулей: события — в потоке пула, там только отметка под замком и пробуждение этого потока.
    // Added приходит и на каждый уже имеющийся модуль при первом перечислении — до EnumerationCompleted не считаем;
    // а по EnumerationCompleted — один поиск заново: модуль мог появиться между findRadios() и запуском наблюдателя.
    // Updated не нужен, но без подписки на него наблюдатель не сообщает о модулях, появившихся после перечисления.
    devenum::DeviceWatcher watcher{nullptr};
    winrt::event_token addedToken{}, removedToken{}, updatedToken{}, enumeratedToken{};
    radiosEnumerated_ = false;
    try {
        const auto rescan = [this] {
            if (!radiosEnumerated_) return;
            {
                std::lock_guard lock(mutex_);
                rescanRadios_ = true;
            }
            cv_.notify_one();
        };
        watcher = devenum::DeviceInformation::CreateWatcher(radios::Radio::GetDeviceSelector());
        addedToken = watcher.Added([rescan](auto&&, auto&&) { rescan(); });
        removedToken = watcher.Removed([rescan](auto&&, auto&&) { rescan(); });
        updatedToken = watcher.Updated([](auto&&, auto&&) {});
        enumeratedToken = watcher.EnumerationCompleted([this, rescan](auto&&, auto&&) {
            radiosEnumerated_ = true;
            rescan();
        });
        watcher.Start();
    } catch (const winrt::hresult_error& e) {
        TLOG("connectivity: radio watcher unavailable 0x%08x", (unsigned)e.code());
    }
    // Проводная сеть: событие Windows на каждое изменение адаптера (кабель, адрес, вкл./выкл.) — без опроса
    NotifyIpInterfaceChange(
        AF_UNSPEC, [](PVOID ctx, PMIB_IPINTERFACE_ROW, MIB_NOTIFICATION_TYPE) { static_cast<ConnectivityService*>(ctx)->refresh(); }, this,
        FALSE, &ipNotify_);

    for (;;) {
        int wantWifi, wantBt;
        bool rescan = false;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [&] { return quit_ || refresh_ || rescanRadios_ || wantWifi_ >= 0 || wantBluetooth_ >= 0; });
            if (quit_) break;
            wantWifi = wantWifi_;
            wantBt = wantBluetooth_;
            wantWifi_ = wantBluetooth_ = -1;
            refresh_ = false;
            rescan = std::exchange(rescanRadios_, false);
        }
        if (rescan) findRadios();
        try {
            if (wantWifi >= 0 && wifi) wifi.SetStateAsync(wantWifi ? radios::RadioState::On : radios::RadioState::Off).get();
            if (wantBt >= 0 && bt) bt.SetStateAsync(wantBt ? radios::RadioState::On : radios::RadioState::Off).get();
        } catch (...) {
            TLOG("connectivity: cannot switch radio");
        }
        ConnectivityState s;
        s.hasWifi = (bool)wifi;
        s.wifiOn = wifi && wifi.State() == radios::RadioState::On;
        s.hasBluetooth = (bool)bt;
        s.bluetoothOn = bt && bt.State() == radios::RadioState::On;
        s.ssid = s.wifiOn ? currentSsid() : L"";
        s.online = isOnline();
        s.ethernet = ethernetAdapters();
        {
            std::lock_guard lock(mutex_);
            state_ = s;
        }
        PostMessageW(notify_, WM_APP_RADIO, 0, 0);
    }
    if (ipNotify_) CancelMibChangeNotify2(ipNotify_);
    ipNotify_ = nullptr;
    try {
        if (watcher) {
            watcher.Added(addedToken);
            watcher.Removed(removedToken);
            watcher.Updated(updatedToken);
            watcher.EnumerationCompleted(enumeratedToken);
            const auto st = watcher.Status();
            if (st == devenum::DeviceWatcherStatus::Started || st == devenum::DeviceWatcherStatus::EnumerationCompleted) watcher.Stop();
        }
        if (wifi) wifi.StateChanged(wifiToken);
        if (bt) bt.StateChanged(btToken);
    } catch (...) {
    }
    watcher = nullptr;
    wifi = nullptr;
    bt = nullptr;
    winrt::uninit_apartment();
}

} // namespace tahoe
