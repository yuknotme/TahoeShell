#include "platform/ConnectivityService.h"
#include "core/Log.h"

#include <netlistmgr.h>
#include <wlanapi.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Devices.Radios.h>

namespace tahoe {

namespace radios = winrt::Windows::Devices::Radios;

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

void ConnectivityService::refresh() {
    std::lock_guard lock(mutex_);
    refresh_ = true;
    cv_.notify_one();
}

void ConnectivityService::worker() {
    SetThreadDescription(GetCurrentThread(), L"TahoeShell Connectivity");
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    radios::Radio wifi{nullptr}, bt{nullptr};
    std::vector<winrt::event_token> tokens;
    try {
        radios::Radio::RequestAccessAsync().get();
        for (auto&& r : radios::Radio::GetRadiosAsync().get()) {
            if (r.Kind() == radios::RadioKind::WiFi && !wifi) wifi = r;
            if (r.Kind() == radios::RadioKind::Bluetooth && !bt) bt = r;
        }
        for (auto r : {wifi, bt}) {
            if (!r) continue;
            r.StateChanged([this](auto&&, auto&&) { refresh(); });
        }
    } catch (const winrt::hresult_error& e) {
        TLOG("connectivity: radios unavailable 0x%08x", (unsigned)e.code());
    }
    TLOG("connectivity: wifi=%d bluetooth=%d", (bool)wifi, (bool)bt);

    for (;;) {
        int wantWifi, wantBt;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [&] { return quit_ || refresh_ || wantWifi_ >= 0 || wantBluetooth_ >= 0; });
            if (quit_) break;
            wantWifi = wantWifi_;
            wantBt = wantBluetooth_;
            wantWifi_ = wantBluetooth_ = -1;
            refresh_ = false;
        }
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
        {
            std::lock_guard lock(mutex_);
            state_ = s;
        }
        PostMessageW(notify_, WM_APP_RADIO, 0, 0);
    }
    winrt::uninit_apartment();
}

} // namespace tahoe
