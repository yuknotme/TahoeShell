#pragma once
#include "common.h"

#include <audiopolicy.h>
#include <map>
#include <mmdeviceapi.h>
#include <endpointvolume.h>

namespace tahoe {

// Громкость устройства вывода по умолчанию (Core Audio). Изменения приходят окну notify
// сообщением WM_APP_AUDIO (wParam = 1 — изменение сделали мы сами, индикатор не нужен).
// Громкость программ — сессии звука этого устройства (как микшер громкости Windows): программа начала или перестала
// звучать, её громкость сменили не мы — WM_APP_AUDIO с wParam = 3.
class AudioService {
public:
    // Программа со звуком на устройстве вывода: все её сессии (у Discord, браузеров их несколько) — одной строкой
    struct App {
        std::wstring key;      // путь к exe в нижнем регистре
        std::wstring exePath;
        std::wstring name;     // имя программы
        float volume = 1;      // 0..1 (доля общей громкости; у нескольких сессий — громче всех)
        bool muted = false;
        bool active = false;   // звучит сейчас
    };
    // Программы со звуком: сначала те, что звучат, потом по имени. Системные звуки Windows — не программа, их нет
    std::vector<App> apps();
    void setAppVolume(const std::wstring& key, float v);
    void setAppMuted(const std::wstring& key, bool m);

    bool start(HWND notify);
    void stop();

    bool supported() const {return volume_.Get()!=nullptr;}
    float volume() const;            // 0..1
    bool muted() const;
    std::wstring deviceName() const;
    void setVolume(float v);
    void setMuted(bool m);
    void attachDefault(); // после смены устройства вывода (WM_APP_AUDIO, wParam = 2)

private:
    class Callback;
    class SessionEvents;
    void detach();
    // Сессии устройства по умолчанию: для каждой — процесс и громкость. watch — заодно подписаться на их события
    struct Session {
        DWORD pid = 0;
        ComPtr<IAudioSessionControl> control;
        ComPtr<ISimpleAudioVolume> volume;
        bool active = false;
    };
    std::vector<Session> sessions(bool watch);
    void unwatchSessions();

    HWND notify_ = nullptr;
    ComPtr<IMMDeviceEnumerator> enumerator_;
    ComPtr<IAudioEndpointVolume> volume_;
    ComPtr<IAudioSessionManager2> sessionManager_;
    SessionEvents* sessionEvents_ = nullptr;
    std::vector<ComPtr<IAudioSessionControl>> watched_; // на чьи события подписаны (отписаться при смене устройства)
    // Громкости сессий каждой программы — с последнего apps(): ползунок программы при перетаскивании только ставит
    // громкость, не перебирая сессии и не спрашивая процессы (иначе каждое движение мыши ждало систему — ход рвался)
    std::map<std::wstring, std::vector<ComPtr<ISimpleAudioVolume>>> appVolumes_;
    std::map<std::wstring, bool> appMuted_;
    std::wstring name_;
    Callback* callback_ = nullptr;
};

} // namespace tahoe
