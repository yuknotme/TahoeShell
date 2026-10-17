#include "platform/AudioService.h"
#include "core/Log.h"

#include <functiondiscoverykeys_devpkey.h>

namespace tahoe {

namespace {
// Метка наших собственных изменений громкости (чтобы не показывать индикатор на свой же слайдер)
// {5B0C9E22-7F3A-4E61-9C55-0A1F3D2B6E41}
constexpr GUID kOurContext = {0x5b0c9e22, 0x7f3a, 0x4e61, {0x9c, 0x55, 0x0a, 0x1f, 0x3d, 0x2b, 0x6e, 0x41}};
}

// Один объект слушает и громкость, и смену устройства по умолчанию.
class AudioService::Callback : public IAudioEndpointVolumeCallback, public IMMNotificationClient {
public:
    explicit Callback(HWND notify) : notify_(notify) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (riid == IID_IUnknown || riid == __uuidof(IAudioEndpointVolumeCallback)) *out = static_cast<IAudioEndpointVolumeCallback*>(this);
        else if (riid == __uuidof(IMMNotificationClient)) *out = static_cast<IMMNotificationClient*>(this);
        else {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --refs_;
        if (!r) delete this;
        return r;
    }
    // Громкость (поток Core Audio → сообщение в UI)
    HRESULT STDMETHODCALLTYPE OnNotify(PAUDIO_VOLUME_NOTIFICATION_DATA data) override {
        bool ours = data && data->guidEventContext == kOurContext;
        PostMessageW(notify_, WM_APP_AUDIO, ours ? 1 : 0, 0);
        return S_OK;
    }
    // Смена устройства по умолчанию
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow flow, ERole role, LPCWSTR) override {
        if (flow == eRender && role == eMultimedia) PostMessageW(notify_, WM_APP_AUDIO, 2, 0);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }

private:
    HWND notify_;
    std::atomic<ULONG> refs_{1};
};

bool AudioService::start(HWND notify) {
    notify_ = notify;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator_)))) return false;
    callback_ = new Callback(notify);
    enumerator_->RegisterEndpointNotificationCallback(callback_);
    attachDefault();
    return volume_ != nullptr;
}

void AudioService::attachDefault() {
    detach();
    ComPtr<IMMDevice> dev;
    if (FAILED(enumerator_->GetDefaultAudioEndpoint(eRender, eMultimedia, &dev))) return;
    dev->Activate(__uuidof(IAudioEndpointVolume), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(volume_.GetAddressOf()));
    if (volume_) volume_->RegisterControlChangeNotify(callback_);
    ComPtr<IPropertyStore> props;
    name_.clear();
    if (SUCCEEDED(dev->OpenPropertyStore(STGM_READ, &props))) {
        PROPVARIANT pv;
        PropVariantInit(&pv);
        if (SUCCEEDED(props->GetValue(PKEY_Device_FriendlyName, &pv)) && pv.vt == VT_LPWSTR) name_ = pv.pwszVal;
        PropVariantClear(&pv);
    }
    TLOG("audio: output '%s'", narrow(name_).c_str());
}

void AudioService::detach() {
    if (volume_ && callback_) volume_->UnregisterControlChangeNotify(callback_);
    volume_.Reset();
}

void AudioService::stop() {
    detach();
    if (enumerator_ && callback_) enumerator_->UnregisterEndpointNotificationCallback(callback_);
    if (callback_) callback_->Release();
    callback_ = nullptr;
    enumerator_.Reset();
}

float AudioService::volume() const {
    float v = 0;
    if (volume_) volume_->GetMasterVolumeLevelScalar(&v);
    return v;
}

bool AudioService::muted() const {
    BOOL m = FALSE;
    if (volume_) volume_->GetMute(&m);
    return m != FALSE;
}

std::wstring AudioService::deviceName() const { return name_; }

void AudioService::setVolume(float v) {
    if (!volume_) return;
    volume_->SetMasterVolumeLevelScalar(std::clamp(v, 0.0f, 1.0f), &kOurContext);
    if (v > 0.001f && muted()) volume_->SetMute(FALSE, &kOurContext);
}

void AudioService::setMuted(bool m) {
    if (volume_) volume_->SetMute(m ? TRUE : FALSE, &kOurContext);
}

} // namespace tahoe
