#include "platform/DeviceLists.h"
#include <setupapi.h>
#include <initguid.h>
#include <usbiodef.h>
#include <Xinput.h>

namespace tahoe {
namespace {
std::optional<DeviceNames> attachedUsb() {
    const auto list=SetupDiGetClassDevsW(&GUID_DEVINTERFACE_USB_DEVICE,nullptr,nullptr,DIGCF_PRESENT|DIGCF_DEVICEINTERFACE);
    if(list==INVALID_HANDLE_VALUE) return {};
    struct Guard {HDEVINFO list;~Guard(){SetupDiDestroyDeviceInfoList(list);}} guard{list};
    DeviceNames devices;
    SP_DEVINFO_DATA data{sizeof(data)};
    auto property=[&](DWORD propertyId) {
        wchar_t text[512]{};
        DWORD type=0;
        if(SetupDiGetDeviceRegistryPropertyW(list,&data,propertyId,&type,reinterpret_cast<BYTE*>(text),sizeof(text)-sizeof(wchar_t),nullptr)
           && type==REG_SZ) return std::wstring(text);
        return std::wstring{};
    };
    for(DWORD i=0;i<=256;++i) {
        if(!SetupDiEnumDeviceInfo(list,i,&data)) {
            if(GetLastError()==ERROR_NO_MORE_ITEMS) return devices;
            return {};
        }
        wchar_t id[512]{};
        if(!SetupDiGetDeviceInstanceIdW(list,&data,id,DWORD(std::size(id)),nullptr)) continue;
        if(!_wcsnicmp(id,L"USB\\ROOT_HUB",12) || toLower(property(SPDRP_SERVICE)).starts_with(L"usbhub")) continue;
        auto name=property(SPDRP_FRIENDLYNAME);
        if(name.empty()) name=property(SPDRP_DEVICEDESC);
        devices.emplace(id,std::move(name));
    }
    return {};
}
std::optional<DeviceNames> pads() {
    DeviceNames devices;
    for(DWORD i=0;i<XUSER_MAX_COUNT;++i) {
        XINPUT_CAPABILITIES caps{};
        DWORD rc=XInputGetCapabilities(i,XINPUT_FLAG_GAMEPAD,&caps);
        if(rc==ERROR_SUCCESS) devices.emplace(std::to_wstring(i),L"XInput "+std::to_wstring(i+1));
        else if(rc!=ERROR_DEVICE_NOT_CONNECTED) return {};
    }
    return devices;
}
}
void DeviceLists::readAccessories(int want) {
    const bool usb=want&(1<<UsbDevices);
    const bool gamepad=want&(1<<Gamepads);
    const auto peripherals=usb?attachedUsb():std::optional<DeviceNames>{};
    const auto controllers=gamepad?pads():std::optional<DeviceNames>{};
    if(!peripherals && !controllers) return;
    {
        std::lock_guard lock(mutex_);
        if(peripherals) usb_=*peripherals;
        if(controllers) gamepads_=*controllers;
    }
    PostMessageW(notify_,WM_APP_DEVICES,UsbDevices,(peripherals?1:0)|(controllers?2:0));
}
DeviceNames DeviceLists::accessories(Kind kind) const {
    std::lock_guard lock(mutex_);
    return kind==Gamepads?gamepads_:usb_;
}
} // namespace tahoe
