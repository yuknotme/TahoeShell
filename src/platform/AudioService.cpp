#include "platform/AudioService.h"
#include "core/Log.h"
#include "platform/AppIdentity.h"

#include <functiondiscoverykeys_devpkey.h>
#include <map>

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

// Сессии звука программ: новая сессия, громкость сменили не мы, сессия начала / перестала звучать, закрылась →
// WM_APP_AUDIO с wParam = 3 (Пункт управления перечитывает список программ)
class AudioService::SessionEvents : public IAudioSessionNotification, public IAudioSessionEvents {
public:
    explicit SessionEvents(HWND notify) : notify_(notify) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (riid == IID_IUnknown || riid == __uuidof(IAudioSessionNotification)) *out = static_cast<IAudioSessionNotification*>(this);
        else if (riid == __uuidof(IAudioSessionEvents)) *out = static_cast<IAudioSessionEvents*>(this);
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
    HRESULT STDMETHODCALLTYPE OnSessionCreated(IAudioSessionControl*) override { return changed(); }
    HRESULT STDMETHODCALLTYPE OnSimpleVolumeChanged(float, BOOL, LPCGUID context) override {
        return context && *context == kOurContext ? S_OK : changed();
    }
    HRESULT STDMETHODCALLTYPE OnStateChanged(AudioSessionState) override { return changed(); }
    HRESULT STDMETHODCALLTYPE OnSessionDisconnected(AudioSessionDisconnectReason) override { return changed(); }
    HRESULT STDMETHODCALLTYPE OnDisplayNameChanged(LPCWSTR, LPCGUID) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnIconPathChanged(LPCWSTR, LPCGUID) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnChannelVolumeChanged(DWORD, float[], DWORD, LPCGUID) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnGroupingParamChanged(LPCGUID, LPCGUID) override { return S_OK; }

private:
    HRESULT changed() {
        PostMessageW(notify_, WM_APP_AUDIO, 3, 0);
        return S_OK;
    }
    HWND notify_;
    std::atomic<ULONG> refs_{1};
};

bool AudioService::start(HWND notify) {
    notify_ = notify;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator_)))) return false;
    callback_ = new Callback(notify);
    sessionEvents_ = new SessionEvents(notify);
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
    // Сессии программ: уведомления о новых приходят, только если список сессий уже запрашивали (так устроен Core Audio)
    if (SUCCEEDED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr,
                                reinterpret_cast<void**>(sessionManager_.GetAddressOf()))) &&
        sessionManager_) {
        ComPtr<IAudioSessionEnumerator> list;
        sessionManager_->GetSessionEnumerator(&list);
        sessionManager_->RegisterSessionNotification(sessionEvents_);
    }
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
    unwatchSessions();
    appVolumes_.clear();
    appMuted_.clear();
    if (sessionManager_ && sessionEvents_) sessionManager_->UnregisterSessionNotification(sessionEvents_);
    sessionManager_.Reset();
}

void AudioService::unwatchSessions() {
    for (auto& c : watched_)
        if (sessionEvents_) c->UnregisterAudioSessionNotification(sessionEvents_);
    watched_.clear();
}

std::vector<AudioService::Session> AudioService::sessions(bool watch) {
    std::vector<Session> out;
    ComPtr<IAudioSessionEnumerator> list;
    if (!sessionManager_ || FAILED(sessionManager_->GetSessionEnumerator(&list)) || !list) return out;
    if (watch) unwatchSessions();
    int n = 0;
    list->GetCount(&n);
    for (int i = 0; i < n; ++i) {
        Session s;
        ComPtr<IAudioSessionControl2> c2;
        if (FAILED(list->GetSession(i, &s.control)) || !s.control || FAILED(s.control.As(&c2))) continue;
        if (c2->IsSystemSoundsSession() == S_OK) continue;
        AudioSessionState state = AudioSessionStateInactive;
        s.control->GetState(&state);
        if (state == AudioSessionStateExpired) continue;
        s.active = state == AudioSessionStateActive;
        c2->GetProcessId(&s.pid);
        if (!s.pid || FAILED(s.control.As(&s.volume))) continue;
        if (watch && sessionEvents_ && SUCCEEDED(s.control->RegisterAudioSessionNotification(sessionEvents_))) watched_.push_back(s.control);
        out.push_back(std::move(s));
    }
    return out;
}

std::vector<AudioService::App> AudioService::apps() {
    std::map<std::wstring, App> byKey;
    appVolumes_.clear();
    appMuted_.clear();
    for (const Session& s : sessions(true)) {
        const std::wstring exe = exePathForPid(s.pid);
        if (exe.empty()) continue; // процесс, к которому нет доступа (служба, администратор)
        const std::wstring key = toLower(exe);
        float v = 1;
        BOOL m = FALSE;
        s.volume->GetMasterVolume(&v);
        s.volume->GetMute(&m);
        appVolumes_[key].push_back(s.volume);
        auto it = byKey.find(key);
        if (it == byKey.end()) {
            App a;
            a.key = key;
            a.exePath = exe;
            a.name = displayNameForExe(exe);
            a.volume = v;
            a.muted = m != FALSE;
            a.active = s.active;
            byKey.emplace(key, std::move(a));
        } else {
            it->second.volume = std::max(it->second.volume, v);
            it->second.muted = it->second.muted && m != FALSE; // без звука — только если все сессии без звука
            it->second.active |= s.active;
        }
    }
    std::vector<App> out;
    for (auto& [k, a] : byKey) {
        appMuted_[k] = a.muted;
        out.push_back(std::move(a));
    }
    std::sort(out.begin(), out.end(), [](const App& a, const App& b) {
        if (a.active != b.active) return a.active;
        return CompareStringEx(LOCALE_NAME_USER_DEFAULT, NORM_IGNORECASE, a.name.c_str(), -1, b.name.c_str(), -1, nullptr, nullptr, 0) ==
               CSTR_LESS_THAN;
    });
    return out;
}

void AudioService::setAppVolume(const std::wstring& key, float v) {
    v = std::clamp(v, 0.0f, 1.0f);
    auto it = appVolumes_.find(key);
    if (it == appVolumes_.end()) return;
    LARGE_INTEGER f, t0, t1;
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&t0);
    const bool unmute = v > 0.001f && appMuted_[key];
    for (auto& vol : it->second) {
        vol->SetMasterVolume(v, &kOurContext);
        if (unmute) vol->SetMute(FALSE, &kOurContext);
    }
    if (unmute) appMuted_[key] = false;
    QueryPerformanceCounter(&t1);
    const double ms = (t1.QuadPart - t0.QuadPart) * 1000.0 / f.QuadPart;
    if (ms > 4) TLOG("audio: app volume took %.1f ms (%zu sessions)", ms, it->second.size());
}

void AudioService::setAppMuted(const std::wstring& key, bool m) {
    auto it = appVolumes_.find(key);
    if (it == appVolumes_.end()) return;
    for (auto& vol : it->second) vol->SetMute(m ? TRUE : FALSE, &kOurContext);
    appMuted_[key] = m;
}

void AudioService::stop() {
    detach();
    if (enumerator_ && callback_) enumerator_->UnregisterEndpointNotificationCallback(callback_);
    if (callback_) callback_->Release();
    callback_ = nullptr;
    if (sessionEvents_) sessionEvents_->Release();
    sessionEvents_ = nullptr;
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
