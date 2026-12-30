#include "platform/MediaService.h"
#include "core/Log.h"
#include "platform/AsyncRead.h"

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
void decodeArt(MediaState& s, std::vector<uint8_t>& bytes) {
    if (bytes.empty()) return;
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(wic->CreateStream(&stream)) || FAILED(stream->InitializeFromMemory(bytes.data(), (DWORD)bytes.size()))) return;
    if (FAILED(wic->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &dec))) return;
    if (FAILED(dec->GetFrame(0, &frame))) return;
    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || !w || !h || std::max(w,h)>16384 || uint64_t(w)*h>48'000'000) return;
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
    if (thread_.joinable()) return;
    notify_ = notify;
    signals_ = CallbackTarget(this);
    quit_ = timeline_ = posted_ = fullUpdate_ = pending_ = false;
    refresh_ = true;
    cmd_ = None;
    try {
        thread_ = std::thread([this] {
            bool init = false;
            try { winrt::init_apartment(winrt::apartment_type::multi_threaded); init=true; worker(); }
            catch (...) { TLOG("media: worker unavailable"); }
            if (init) winrt::uninit_apartment();
        });
    } catch (...) { TLOG("media: worker creation failed"); }
}

void MediaService::stop() {
    signals_.disconnect();
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
    std::lock_guard lock(mutex_);
    state_ = {};
    pixels_ = {};
    pixels_.shrink_to_fit();
    artLength_ = signature_ = 0;
}

MediaState MediaService::state() const {
    std::lock_guard lock(mutex_);
    return state_;
}

MediaState MediaService::stateWithArt(uint64_t currentSerial) const {
    std::lock_guard lock(mutex_);
    auto copy = state_;
    if (currentSerial != copy.artworkSerial) copy.artPixels = pixels_;
    return copy;
}

void MediaService::post(bool timeline) {
    std::lock_guard lock(mutex_);
    if (quit_) return;
    if (!timeline) fullUpdate_ = true;
    if (!posted_) posted_ = !!PostMessageW(notify_,WM_APP_MEDIA,0,0);
}

bool MediaService::consumeTimelineOnly() {
    std::lock_guard lock(mutex_);
    posted_ = false;
    return !std::exchange(fullUpdate_,false);
}

void MediaService::acceptArt(MediaState& row,std::vector<uint8_t>& bytes,bool unavailable) {
    const size_t code = bytes.empty() ? 0 : std::hash<std::string_view>{}({reinterpret_cast<const char*>(bytes.data()),bytes.size()});
    {
        std::lock_guard lock(mutex_);
        if (row.has && state_.has && row.title == state_.title && row.artist == state_.artist && row.appId == state_.appId &&
            (unavailable || (bytes.size()==artLength_ && signature_==code))) {
            row.artworkSerial=state_.artworkSerial;
            row.artSide=state_.artSide;
            std::copy_n(state_.artTint,3,row.artTint);
            holdPending(row);
            state_=std::move(row);
            return;
        }
    }
    if (row.has && !unavailable && !bytes.empty()) decodeArt(row,bytes);
    std::lock_guard lock(mutex_);
    artLength_=bytes.size();
    signature_=code;
    pixels_=std::move(row.artPixels);
    row.artPixels.clear();
    row.artworkSerial=row.has ? ++serial_ : 0;
    holdPending(row);
    state_=std::move(row);
}

void MediaService::playPause() {
    std::lock_guard lock(mutex_);
    if (!state_.has || quit_) return;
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
    smtc::GlobalSystemMediaTransportControlsSessionManager manager{nullptr};
    smtc::GlobalSystemMediaTransportControlsSession session{nullptr};
    winrt::event_token propsToken{}, playToken{}, timelineToken{};
    winrt::event_token currentToken{}, sessionsToken{};
    const auto poke = [target=signals_] {
        target.signal([](MediaService& self){
            std::lock_guard lock(self.mutex_);
            self.refresh_=true;
            self.cv_.notify_one();
        });
    };
    const auto pokeTimeline = [target=signals_] {
        target.signal([](MediaService& self){
            std::lock_guard lock(self.mutex_);
            self.timeline_=true;
            self.cv_.notify_one();
        });
    };
    auto forgetSession = [&] {
        if (session) {
            try { if (propsToken.value) session.MediaPropertiesChanged(propsToken); } catch (...) {}
            try { if (playToken.value) session.PlaybackInfoChanged(playToken); } catch (...) {}
            try { if (timelineToken.value) session.TimelinePropertiesChanged(timelineToken); } catch (...) {}
        }
        session=nullptr;
        propsToken=playToken=timelineToken={};
    };
    auto disconnect = [&] {
        forgetSession();
        if (manager) {
            try { if (currentToken.value) manager.CurrentSessionChanged(currentToken); } catch (...) {}
            try { if (sessionsToken.value) manager.SessionsChanged(sessionsToken); } catch (...) {}
        }
        manager=nullptr;
        currentToken=sessionsToken={};
    };
    unsigned failures = 0;
    for (;;) {
        Cmd cmd;
        double seekTo;
        bool timelineOnly;
        {
            std::unique_lock lock(mutex_);
            auto ready = [&] { return quit_ || refresh_ || timeline_ || cmd_ != None; };
            // Нажатое ждёт подтверждения: программа так и не ответила — перечитать её состояние, когда срок выйдет
            if (!manager || failures) {
                if (!cv_.wait_for(lock,std::chrono::seconds(failures<3 ? 2 : 15),ready)) refresh_=true;
            } else if (pending_) {
                if (!cv_.wait_until(lock, pendingUntil_, ready)) {
                    pending_ = false;
                    refresh_ = true;
                }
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
        try {
            if (!manager) {
                manager = readAsync(smtc::GlobalSystemMediaTransportControlsSessionManager::RequestAsync(),quit_);
                if (!manager) throw winrt::hresult_error(E_POINTER);
                currentToken=manager.CurrentSessionChanged([poke](auto&&,auto&&){poke();});
                sessionsToken=manager.SessionsChanged([poke](auto&&,auto&&){poke();});
                timelineOnly=false;
            }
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
                post(true);
                continue;
            }
            auto current = manager.GetCurrentSession();
            if (current != session) {
                forgetSession();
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
                    const bool ok = cmd == Play ? readAsync(session.TryPlayAsync(),quit_) : readAsync(session.TryPauseAsync(),quit_);
                    if (!ok) {
                        auto info = session.GetPlaybackInfo();
                        const bool now = info && info.PlaybackStatus() == smtc::GlobalSystemMediaTransportControlsSessionPlaybackStatus::Playing;
                        if (now != (cmd == Play)) readAsync(session.TryTogglePlayPauseAsync(),quit_);
                    }
                }
                else if (cmd == Next) readAsync(session.TrySkipNextAsync(),quit_);
                else if (cmd == Prev) readAsync(session.TrySkipPreviousAsync(),quit_);
                else if (cmd == Seek) {
                    auto t = session.GetTimelineProperties();
                    const int64_t ticks = (t ? t.StartTime().count() : 0) + (int64_t)(seekTo * 10000000.0);
                    readAsync(session.TryChangePlaybackPositionAsync(ticks),quit_);
                }
            }
            MediaState s;
            auto props = session ? readAsync(session.TryGetMediaPropertiesAsync(),quit_) : nullptr;
            auto info = session ? session.GetPlaybackInfo() : nullptr;
            // [M] Сеанс в этот миг закрывается (программа перестала играть, вкладку закрыли): свойства и состояние бывают
            // пустыми. Вызов у пустого объекта C++/WinRT — не исключение, а обращение по нулевому адресу: так 24.10.2026 в
            // 12:48 упала оболочка (info.PlaybackStatus(), поток «Исполняется»). Пусто — как «ничего не играет»; сеанс,
            // если он жив, пришлёт событие снова
            std::vector<uint8_t> bytes;
            bool unavailable = false;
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
                try {
                    if (auto thumb = props.Thumbnail()) {
                        auto stream = readAsync(thumb.OpenReadAsync(),quit_,400);
                        uint64_t n = stream ? stream.Size() : 0;
                        if (n && n <= (8u<<20)) {
                            streams::Buffer buf((uint32_t)n);
                            auto read = readAsync(stream.ReadAsync(buf,(uint32_t)n,streams::InputStreamOptions::None),quit_,500);
                            if (read && read.Length()==n) bytes.assign(read.data(),read.data()+read.Length());
                            else unavailable=true;
                        }
                    }
                } catch (...) { unavailable=true; }
            }
            if (quit_) break;
            acceptArt(s,bytes,unavailable);
            post(false);
            failures=0;
        } catch (...) {
            if (quit_) break;
            if (++failures==1) TLOG("media: refresh failed, will retry");
            disconnect();
            {
                std::lock_guard lock(mutex_);
                pending_=false;
                if (failures>=3) { state_={}; pixels_.clear(); }
            }
            if (failures==3) post(false);
        }
    }
    disconnect();
}

} // namespace tahoe
