#include "platform/MediaService.h"
#include "core/Log.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>

namespace tahoe {

namespace smtc = winrt::Windows::Media::Control;
namespace streams = winrt::Windows::Storage::Streams;

void MediaService::start(HWND notify) {
    notify_ = notify;
    thread_ = std::thread([this] { worker(); });
}

void MediaService::stop() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

MediaState MediaService::state() const {
    std::lock_guard lock(mutex_);
    return state_;
}

void MediaService::playPause() {
    std::lock_guard lock(mutex_);
    cmd_ = PlayPause;
    state_.playing = !state_.playing; // сразу меняем значок, подтверждение придёт событием
    cv_.notify_one();
}

void MediaService::next() {
    std::lock_guard lock(mutex_);
    cmd_ = Next;
    cv_.notify_one();
}

void MediaService::previous() {
    std::lock_guard lock(mutex_);
    cmd_ = Prev;
    cv_.notify_one();
}

void MediaService::worker() {
    SetThreadDescription(GetCurrentThread(), L"TahoeShell Media");
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    smtc::GlobalSystemMediaTransportControlsSessionManager manager{nullptr};
    smtc::GlobalSystemMediaTransportControlsSession session{nullptr};
    winrt::event_token propsToken{}, playToken{};
    auto poke = [this] {
        std::lock_guard lock(mutex_);
        refresh_ = true;
        cv_.notify_one();
    };
    try {
        manager = smtc::GlobalSystemMediaTransportControlsSessionManager::RequestAsync().get();
        manager.CurrentSessionChanged([poke](auto&&, auto&&) { poke(); });
        manager.SessionsChanged([poke](auto&&, auto&&) { poke(); });
    } catch (const winrt::hresult_error& e) {
        TLOG("media: SMTC unavailable 0x%08x", (unsigned)e.code());
    }
    uint64_t serial = 0;
    for (;;) {
        Cmd cmd;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [&] { return quit_ || refresh_ || cmd_ != None; });
            if (quit_) break;
            cmd = cmd_;
            cmd_ = None;
            refresh_ = false;
        }
        if (!manager) continue;
        try {
            auto current = manager.GetCurrentSession();
            if (current != session) {
                if (session) {
                    session.MediaPropertiesChanged(propsToken);
                    session.PlaybackInfoChanged(playToken);
                }
                session = current;
                if (session) {
                    propsToken = session.MediaPropertiesChanged([poke](auto&&, auto&&) { poke(); });
                    playToken = session.PlaybackInfoChanged([poke](auto&&, auto&&) { poke(); });
                }
            }
            if (session) {
                if (cmd == PlayPause) session.TryTogglePlayPauseAsync().get();
                else if (cmd == Next) session.TrySkipNextAsync().get();
                else if (cmd == Prev) session.TrySkipPreviousAsync().get();
            }
            MediaState s;
            auto props = session ? session.TryGetMediaPropertiesAsync().get() : nullptr;
            auto info = session ? session.GetPlaybackInfo() : nullptr;
            // [M] Сеанс в этот миг закрывается (программа перестала играть, вкладку закрыли): свойства и состояние бывают
            // пустыми. Вызов у пустого объекта C++/WinRT — не исключение, а обращение по нулевому адресу: так 24.10.2026 в
            // 12:48 упала оболочка (info.PlaybackStatus(), поток «Исполняется»). Пусто — как «ничего не играет»; сеанс,
            // если он жив, пришлёт событие снова
            if (props && info) {
                s.has = true;
                s.title = props.Title().c_str();
                s.artist = props.Artist().c_str();
                s.appId = session.SourceAppUserModelId().c_str();
                s.playing = info.PlaybackStatus() == smtc::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;
                // Обложка: читаем байты потока целиком (декодирует UI-поток через WIC)
                if (auto thumb = props.Thumbnail()) {
                    if (auto stream = thumb.OpenReadAsync().get()) {
                        uint32_t size = (uint32_t)std::min<uint64_t>(stream.Size(), 8u << 20);
                        streams::Buffer buf(size);
                        if (auto read = stream.ReadAsync(buf, size, streams::InputStreamOptions::None).get())
                            s.artwork.assign(read.data(), read.data() + read.Length());
                    }
                }
                std::lock_guard lock(mutex_);
                bool sameArt = s.title == state_.title && s.artist == state_.artist && s.artwork.size() == state_.artwork.size();
                s.artworkSerial = sameArt ? state_.artworkSerial : ++serial;
            }
            {
                std::lock_guard lock(mutex_);
                state_ = std::move(s);
            }
            PostMessageW(notify_, WM_APP_MEDIA, 0, 0);
        } catch (const winrt::hresult_error& e) {
            TLOG("media: refresh failed 0x%08x", (unsigned)e.code());
        }
    }
    winrt::uninit_apartment();
}

} // namespace tahoe
