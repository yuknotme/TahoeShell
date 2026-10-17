#pragma once
#include "common.h"

#include <mmdeviceapi.h>
#include <endpointvolume.h>

namespace tahoe {

// Громкость устройства вывода по умолчанию (Core Audio). Изменения приходят окну notify
// сообщением WM_APP_AUDIO (wParam = 1 — изменение сделали мы сами, индикатор не нужен).
class AudioService {
public:
    bool start(HWND notify);
    void stop();

    float volume() const;            // 0..1
    bool muted() const;
    std::wstring deviceName() const;
    void setVolume(float v);
    void setMuted(bool m);
    void attachDefault(); // после смены устройства вывода (WM_APP_AUDIO, wParam = 2)

private:
    class Callback;
    void detach();

    HWND notify_ = nullptr;
    ComPtr<IMMDeviceEnumerator> enumerator_;
    ComPtr<IAudioEndpointVolume> volume_;
    std::wstring name_;
    Callback* callback_ = nullptr;
};

} // namespace tahoe
