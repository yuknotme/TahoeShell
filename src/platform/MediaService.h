#pragma once
#include "common.h"
#include "platform/CallbackTarget.h"

#include <chrono>
#include <condition_variable>
#include <thread>

namespace tahoe {

struct MediaState {
    bool has = false;
    std::wstring title, artist, appId;
    bool playing = false;
    bool canPrevious = false, canNext = false, canSeek = false;
    double position = 0, duration = 0; // положение и длина трека, с; duration 0 — программа их не сообщает
    ULONGLONG positionAt = 0;          // когда положение было таким (GetTickCount64)
    uint64_t artworkSerial = 0;
    // Обложка, уже разобранная в потоке службы: квадрат из её середины (PBGRA), artSide × artSide; пусто — нет обложки.
    // На потоке окон разбор большой обложки стоил бы кадров посреди анимации
    std::vector<uint8_t> artPixels;
    UINT artSide = 0;
    float artTint[3] = {1, 1, 1};      // самый живой цвет обложки (sRGB 0..1), белый — обложка бесцветная

    // Положение сейчас: программа сообщает его редко, между сообщениями оно идёт по часам
    double positionNow() const {
        if (!playing || !positionAt) return position;
        const double p = position + (double)(GetTickCount64() - positionAt) / 1000.0;
        return duration > 0 && p > duration ? duration : p;
    }
};

// Самый живой цвет обложки (PBGRA) — цвет волны «Острова», как у Now Playing; бесцветная обложка — out не меняется
void mediaArtTint(const std::vector<uint8_t>& pbgra, float out[3]);

// «Что сейчас играет» — системное управление медиа Windows (SMTC): Spotify, браузеры, плееры.
// Свой MTA-поток; изменения → WM_APP_MEDIA окну notify (wParam = 1 — сменилось только положение в треке).
class MediaService {
public:
    ~MediaService() { stop(); }
    void start(HWND notify);
    void stop();
    MediaState state() const; // без пикселей, в том числе во время анимации
    MediaState stateWithArt(uint64_t currentSerial) const;
    void playPause();
    void next();
    void previous();
    void seek(double seconds);

private:
    friend struct MediaTestPeer;
    CallbackTarget<MediaService> signals_;
    void worker();
    void post(bool timeline);
    void acceptArt(MediaState& row,std::vector<uint8_t>& bytes,bool unavailable);
    std::vector<uint8_t> pixels_;
    uint64_t serial_ = 0;
    size_t signature_ = 0, artLength_ = 0;
    bool posted_ = false, fullUpdate_ = false;
    void holdPending(MediaState& s); // под замком: пока программа не подтвердила нажатие — показываем нажатое
    enum Cmd { None, Play, Pause, Next, Prev, Seek };

    HWND notify_ = nullptr;
    std::thread thread_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    MediaState state_;
    Cmd cmd_ = None;
    double seekTo_ = 0;
    bool refresh_ = true, timeline_ = false;
    std::atomic<bool> quit_ = false;
public:
    bool consumeTimelineOnly();
    // [M запись пользователя 04.11.2026] После «пауза/играть» программа (браузер, Spotify) ещё до 1 с сообщает прежнее
    // состояние — значок менялся трижды: нажатое → прежнее → нажатое. Нажатое держится, пока программа его не подтвердит
    // (или не пройдёт kPendingMs — тогда верим программе)
private:
    bool pending_ = false, pendingPlaying_ = false;
    std::chrono::steady_clock::time_point pendingUntil_{};
};

} // namespace tahoe
