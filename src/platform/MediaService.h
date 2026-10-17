#pragma once
#include "common.h"

#include <condition_variable>
#include <thread>

namespace tahoe {

struct MediaState {
    bool has = false;
    std::wstring title, artist, appId;
    bool playing = false;
    std::vector<uint8_t> artwork;  // закодированная картинка обложки (PNG/JPEG) — декодирует UI
    uint64_t artworkSerial = 0;
};

// «Что сейчас играет» — системное управление медиа Windows (SMTC): Spotify, браузеры, плееры.
// Свой MTA-поток; изменения → WM_APP_MEDIA окну notify.
class MediaService {
public:
    void start(HWND notify);
    void stop();
    MediaState state() const;
    void playPause();
    void next();
    void previous();

private:
    void worker();
    enum Cmd { None, PlayPause, Next, Prev };

    HWND notify_ = nullptr;
    std::thread thread_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    MediaState state_;
    Cmd cmd_ = None;
    bool refresh_ = true, quit_ = false;
};

} // namespace tahoe
