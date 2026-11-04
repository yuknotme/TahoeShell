#include "platform/MediaService.h"
#include "core/Log.h"

#include <chrono>
#include <wincodec.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Media.Control.h>
#include <winrt/Windows.Storage.Streams.h>

namespace tahoe {

namespace smtc = winrt::Windows::Media::Control;
namespace streams = winrt::Windows::Storage::Streams;

namespace {

constexpr UINT kArtSide = 224; // сторона разобранной обложки, px: самая крупная в «Острове» — 56 pt, с запасом на масштаб 400 %
// Сколько нажатое «пауза/играть» держится без подтверждения программы [M 04.11: браузер подтверждал через ≈ 1 с]
constexpr auto kPending = std::chrono::milliseconds(2500);

} // namespace

// Среднее по обложке с весом по насыщенности, поднятое до яркого; серая обложка — белый
void mediaArtTint(const std::vector<uint8_t>& px, float out[3]) {
    double sum[3] = {0, 0, 0}, weight = 0;
    for (size_t i = 0; i + 3 < px.size(); i += 4) {
        const double b = px[i] / 255.0, g = px[i + 1] / 255.0, r = px[i + 2] / 255.0;
        const double mx = std::max({r, g, b}), mn = std::min({r, g, b});
        const double sat = mx > 0 ? (mx - mn) / mx : 0;
        const double w = sat * sat * mx; // тёмное и бесцветное почти не в счёт
        sum[0] += r * w;
        sum[1] += g * w;
        sum[2] += b * w;
        weight += w;
    }
    const double pixels = std::max<double>(1, (double)px.size() / 4);
    if (weight / pixels < 0.02) return; // обложка почти без цвета — остаётся белый
    double c[3] = {sum[0] / weight, sum[1] / weight, sum[2] / weight};
    const double mx = std::max({c[0], c[1], c[2]}), mn = std::min({c[0], c[1], c[2]});
    if (mx <= 0) return;
    // Волна — на чёрном: цвет приводится к одной яркости и не слишком едкой насыщенности
    constexpr double kValue = 0.95, kMaxSat = 0.72;
    const double sat = std::min(kMaxSat, (mx - mn) / mx);
    for (int i = 0; i < 3; ++i) {
        const double part = mx > mn ? (c[i] - mn) / (mx - mn) : 0;
        out[i] = (float)(kValue * (1 - sat * (1 - part)));
    }
}

namespace {

// Обложка → квадрат из середины, kArtSide px (обложки видео — 16:9). Поток службы: большая обложка разбирается десятки мс
void decodeArt(MediaState& s) {
    if (s.artwork.empty()) return;
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(wic->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(s.artwork.data(), (DWORD)s.artwork.size()))) return;
    if (FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &dec))) return;
    if (FAILED(dec->GetFrame(0, &frame))) return;
    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || !w || !h) return;
    const UINT side = std::min(w, h);
    const WICRect middle{(INT)((w - side) / 2), (INT)((h - side) / 2), (INT)side, (INT)side};
    ComPtr<IWICBitmapClipper> clip;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateBitmapClipper(&clip)) || FAILED(clip->Initialize(frame.Get(), &middle))) return;
    if (FAILED(wic->CreateBitmapScaler(&scaler)) ||
        FAILED(scaler->Initialize(clip.Get(), kArtSide, kArtSide, WICBitmapInterpolationModeHighQualityCubic)))
        return;
    if (FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return;
    std::vector<uint8_t> px(kArtSide * kArtSide * 4);
    if (FAILED(conv->CopyPixels(nullptr, kArtSide * 4, (UINT)px.size(), px.data()))) return;
    mediaArtTint(px, s.artTint);
    s.artPixels = std::move(px);
    s.artSide = kArtSide;
}

// Положение и длина трека. Программа сообщает положение на свой момент (LastUpdatedTime): играет — прибавить, сколько прошло
void readTimeline(const smtc::GlobalSystemMediaTransportControlsSession& session, MediaState& s) {
    auto t = session.GetTimelineProperties();
    if (!t) return;
    using seconds = std::chrono::duration<double>;
    s.duration = std::max(0.0, seconds(t.EndTime() - t.StartTime()).count());
    double pos = seconds(t.Position() - t.StartTime()).count();
    const double age = seconds(winrt::clock::now() - t.LastUpdatedTime()).count();
    if (s.playing && age >= 0 && age < 86400) pos += age;
    s.position = s.duration > 0 ? std::clamp(pos, 0.0, s.duration) : 0;
    s.positionAt = GetTickCount64();
}

} // namespace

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
    state_.position = state_.positionNow(); // с этого места положение идёт (или стоит) по новому состоянию
    state_.positionAt = GetTickCount64();
    state_.playing = !state_.playing; // сразу меняем значок, подтверждение придёт событием
    // Команда — нужное состояние, а не «переключить»: два быстрых нажатия, пока первое ещё не ушло, — одно правильное
    cmd_ = state_.playing ? Play : Pause;
    pending_ = true;
    pendingPlaying_ = state_.playing;
    pendingUntil_ = std::chrono::steady_clock::now() + kPending;
    cv_.notify_one();
}

void MediaService::holdPending(MediaState& s) {
    if (!pending_) return;
    if (!s.has || s.title != state_.title || s.playing == pendingPlaying_ || std::chrono::steady_clock::now() >= pendingUntil_) {
        pending_ = false; // подтвердила (или так и не ответила — верим ей)
        return;
    }
    // Ещё прежнее: показываем нажатое, положение — как шло у нас с нажатия
    s.position = state_.positionNow();
    s.positionAt = GetTickCount64();
    s.playing = pendingPlaying_;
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

void MediaService::seek(double seconds) {
    std::lock_guard lock(mutex_);
    cmd_ = Seek;
    seekTo_ = seconds;
    state_.position = seconds; // ползунок не прыгает назад, пока программа не ответила
    state_.positionAt = GetTickCount64();
    cv_.notify_one();
}

void MediaService::worker() {
    SetThreadDescription(GetCurrentThread(), L"TahoeShell Media");
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    smtc::GlobalSystemMediaTransportControlsSessionManager manager{nullptr};
    smtc::GlobalSystemMediaTransportControlsSession session{nullptr};
    winrt::event_token propsToken{}, playToken{}, timelineToken{};
    auto poke = [this] {
        std::lock_guard lock(mutex_);
        refresh_ = true;
        cv_.notify_one();
    };
    // Положение программы сообщают часто — обложку и свойства из-за него не перечитываем
    auto pokeTimeline = [this] {
        std::lock_guard lock(mutex_);
        timeline_ = true;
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
        double seekTo;
        bool timelineOnly;
        {
            std::unique_lock lock(mutex_);
            auto ready = [&] { return quit_ || refresh_ || timeline_ || cmd_ != None; };
            // Нажатое ждёт подтверждения: программа так и не ответила — перечитать её состояние, когда срок выйдет
            if (pending_) {
                if (!cv_.wait_until(lock, pendingUntil_, ready)) refresh_ = true;
            } else {
                cv_.wait(lock, ready);
            }
            if (quit_) break;
            cmd = cmd_;
            cmd_ = None;
            seekTo = seekTo_;
            timelineOnly = !refresh_ && cmd == None;
            refresh_ = timeline_ = false;
        }
        if (!manager) continue;
        try {
            if (timelineOnly) {
                if (!session) continue;
                auto info = session.GetPlaybackInfo();
                if (!info) continue;
                MediaState t;
                t.playing = info.PlaybackStatus() == smtc::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;
                readTimeline(session, t);
                {
                    std::lock_guard lock(mutex_);
                    if (pending_ && t.playing != pendingPlaying_) continue; // положение — ещё прежнего состояния
                    state_.position = t.position;
                    state_.duration = t.duration;
                    state_.positionAt = t.positionAt;
                }
                PostMessageW(notify_, WM_APP_MEDIA, 1, 0);
                continue;
            }
            auto current = manager.GetCurrentSession();
            if (current != session) {
                if (session) {
                    session.MediaPropertiesChanged(propsToken);
                    session.PlaybackInfoChanged(playToken);
                    session.TimelinePropertiesChanged(timelineToken);
                }
                session = current;
                if (session) {
                    propsToken = session.MediaPropertiesChanged([poke](auto&&, auto&&) { poke(); });
                    playToken = session.PlaybackInfoChanged([poke](auto&&, auto&&) { poke(); });
                    timelineToken = session.TimelinePropertiesChanged([pokeTimeline](auto&&, auto&&) { pokeTimeline(); });
                }
            }
            if (session) {
                if (cmd == Play || cmd == Pause) {
                    // Нужное состояние; программа не умеет отдельно «играть»/«пауза» (отказала) — переключить, если ещё не то
                    const bool ok = cmd == Play ? session.TryPlayAsync().get() : session.TryPauseAsync().get();
                    if (!ok) {
                        auto info = session.GetPlaybackInfo();
                        const bool now = info && info.PlaybackStatus() == smtc::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;
                        if (now != (cmd == Play)) session.TryTogglePlayPauseAsync().get();
                    }
                }
                else if (cmd == Next) session.TrySkipNextAsync().get();
                else if (cmd == Prev) session.TrySkipPreviousAsync().get();
                else if (cmd == Seek) {
                    auto t = session.GetTimelineProperties();
                    const int64_t ticks = (t ? t.StartTime().count() : 0) + (int64_t)(seekTo * 10000000.0);
                    session.TryChangePlaybackPositionAsync(ticks).get();
                }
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
                if (auto controls = info.Controls()) {
                    s.canPrevious = controls.IsPreviousEnabled();
                    s.canNext = controls.IsNextEnabled();
                    s.canSeek = controls.IsPlaybackPositionEnabled();
                }
                readTimeline(session, s);
                // Обложка: читаем байты потока целиком (декодирует UI-поток через WIC)
                if (auto thumb = props.Thumbnail()) {
                    if (auto stream = thumb.OpenReadAsync().get()) {
                        uint32_t size = (uint32_t)std::min<uint64_t>(stream.Size(), 8u << 20);
                        streams::Buffer buf(size);
                        if (auto read = stream.ReadAsync(buf, size, streams::InputStreamOptions::None).get())
                            s.artwork.assign(read.data(), read.data() + read.Length());
                    }
                }
                bool sameArt;
                {
                    std::lock_guard lock(mutex_);
                    sameArt = s.title == state_.title && s.artist == state_.artist && s.artwork.size() == state_.artwork.size();
                    if (sameArt) {
                        s.artworkSerial = state_.artworkSerial;
                        s.artPixels = state_.artPixels;
                        s.artSide = state_.artSide;
                        std::copy(std::begin(state_.artTint), std::end(state_.artTint), std::begin(s.artTint));
                    }
                }
                if (!sameArt) {
                    decodeArt(s); // вне замка: большая обложка разбирается десятки мс
                    s.artworkSerial = ++serial;
                }
            }
            {
                std::lock_guard lock(mutex_);
                holdPending(s);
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
