#include "platform/AudioSpectrum.h"
#include "core/Log.h"

#include <audioclient.h>
#include <complex>
#include <mmdeviceapi.h>
#include <mmreg.h>

namespace tahoe {

namespace {

constexpr int kFftBits = 11;
constexpr size_t kFftSize = size_t(1) << kFftBits; // ~43 мс при 48 кГц: хватает и басам, и быстрой реакции
constexpr int kAnalysesPerSecond = 60;
constexpr float kLowHz = 50, kHighHz = 12000;
constexpr float kSilenceDb = -100; // тише этого — тишина
constexpr DWORD kWaitMs = 50;      // событие захвата не пришло: звука нет, проверить, не пора ли выходить
constexpr REFERENCE_TIME kBuffer = 2000000; // буфер захвата, 200 мс

void fft(std::complex<float>* a) {
    static const std::vector<std::complex<float>> twiddle = [] {
        std::vector<std::complex<float>> t(kFftSize / 2);
        for (size_t i = 0; i < t.size(); ++i) {
            const double phase = -2.0 * 3.14159265358979 * (double)i / (double)kFftSize;
            t[i] = std::complex<float>((float)std::cos(phase), (float)std::sin(phase));
        }
        return t;
    }();
    for (size_t i = 1, j = 0; i < kFftSize; ++i) {
        size_t bit = kFftSize >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= kFftSize; len <<= 1) {
        const size_t half = len / 2, step = kFftSize / len;
        for (size_t i = 0; i < kFftSize; i += len)
            for (size_t k = 0; k < half; ++k) {
                const std::complex<float> u = a[i + k], v = a[i + k + half] * twiddle[k * step];
                a[i + k] = u + v;
                a[i + k + half] = u - v;
            }
    }
}

} // namespace

void AudioSpectrum::start(HWND notify) {
    notify_ = notify;
    ring_.assign(kFftSize, 0.0f);
    window_.resize(kFftSize);
    for (size_t i = 0; i < kFftSize; ++i) window_[i] = 0.5f - 0.5f * std::cos(2.0f * 3.14159265f * (float)i / (float)(kFftSize - 1));
    thread_ = std::thread([this] { worker(); });
}

void AudioSpectrum::stop() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

void AudioSpectrum::setActive(bool on) {
    {
        std::lock_guard lock(mutex_);
        if (active_ == on) return;
        active_ = on;
        // Новый захват — с чистого листа: сообщение прошлого захвата могли не прочитать (окна уже не было)
        if (on) posted_ = false;
    }
    cv_.notify_all();
}

void AudioSpectrum::deviceChanged() { restart_ = true; }

bool AudioSpectrum::read(float db[kBands]) {
    std::lock_guard lock(mutex_);
    posted_ = false;
    std::copy(bands_, bands_ + kBands, db);
    return true;
}

void AudioSpectrum::worker() {
    SetThreadDescription(GetCurrentThread(), L"TahoeShell Spectrum");
    if (FAILED(CoInitializeEx(nullptr, COINIT_MULTITHREADED))) return;
    for (;;) {
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [&] { return quit_ || active_; });
            if (quit_) break;
        }
        captureSession();
        // Не вышло (нет устройства, занято): не крутиться вхолостую, пока волну всё ещё просят
        std::unique_lock lock(mutex_);
        if (active_ && !quit_ && !restart_) cv_.wait_for(lock, std::chrono::seconds(2), [&] { return quit_ || !active_ || restart_.load(); });
    }
    CoUninitialize();
}

void AudioSpectrum::captureSession() {
    restart_ = false;
    ComPtr<IMMDeviceEnumerator> enumerator;
    ComPtr<IMMDevice> device;
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
    if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator))) ||
        FAILED(enumerator->GetDefaultAudioEndpoint(eRender, eMultimedia, &device)) ||
        FAILED(device->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(client.GetAddressOf()))))
        return;
    WAVEFORMATEX* format = nullptr;
    if (FAILED(client->GetMixFormat(&format)) || !format) return;
    channels_ = std::max<UINT>(1, format->nChannels);
    bytesPerSample_ = format->wBitsPerSample / 8;
    sampleRate_ = std::max<UINT>(8000, format->nSamplesPerSec);
    isFloat_ = format->wFormatTag == WAVE_FORMAT_IEEE_FLOAT;
    if (format->wFormatTag == WAVE_FORMAT_EXTENSIBLE)
        isFloat_ = reinterpret_cast<WAVEFORMATEXTENSIBLE*>(format)->SubFormat == KSDATAFORMAT_SUBTYPE_IEEE_FLOAT;
    HRESULT hr = client->Initialize(AUDCLNT_SHAREMODE_SHARED, AUDCLNT_STREAMFLAGS_LOOPBACK | AUDCLNT_STREAMFLAGS_EVENTCALLBACK, kBuffer, 0, format, nullptr);
    CoTaskMemFree(format);
    if (FAILED(hr)) {
        TLOG("spectrum: loopback unavailable 0x%08x", (unsigned)hr);
        return;
    }
    HANDLE ready = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    if (!ready) return;
    if (SUCCEEDED(client->SetEventHandle(ready)) && SUCCEEDED(client->GetService(IID_PPV_ARGS(&capture))) && SUCCEEDED(client->Start())) {
        // Полосы — по частоте этого устройства
        hop_ = std::max<size_t>(1, sampleRate_ / kAnalysesPerSecond);
        filled_ = sinceHop_ = cursor_ = 0;
        wasSilent_ = true;
        const float ratio = std::pow(kHighHz / kLowHz, 1.0f / kBands);
        float low = kLowHz;
        for (int b = 0; b < kBands; ++b) {
            const float high = low * ratio;
            firstBin_[b] = std::clamp((int)std::floor(low * kFftSize / sampleRate_), 1, (int)kFftSize / 2 - 1);
            lastBin_[b] = std::clamp((int)std::ceil(high * kFftSize / sampleRate_), firstBin_[b] + 1, (int)kFftSize / 2);
            low = high;
        }
        for (;;) {
            WaitForSingleObject(ready, kWaitMs);
            {
                std::lock_guard lock(mutex_);
                if (quit_ || !active_) break;
            }
            if (restart_) break;
            UINT32 packet = 0;
            bool failed = false;
            HRESULT next = S_OK;
            while (SUCCEEDED(next = capture->GetNextPacketSize(&packet)) && packet > 0) {
                BYTE* data = nullptr;
                UINT32 frames = 0;
                DWORD flags = 0;
                if (FAILED(capture->GetBuffer(&data, &frames, &flags, nullptr, nullptr))) {
                    failed = true;
                    break;
                }
                addSamples(data, frames, (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0);
                capture->ReleaseBuffer(frames);
            }
            // Клиент умер (AUDCLNT_E_DEVICE_INVALIDATED: сменили формат устройства, монопольный режим) — захват заново, после
            // паузы в worker(). Прежде ошибка GetNextPacketSize только кончала внутренний цикл: мёртвый клиент опрашивался
            // раз в 50 мс, и волна стояла, пока её не выключат и не включат [аудит 09.11]
            if (FAILED(next)) {
                TLOG("spectrum: capture lost 0x%08x", (unsigned)next);
                failed = true;
            }
            if (failed) break;
        }
        client->Stop();
    }
    CloseHandle(ready);
}

void AudioSpectrum::addSamples(const BYTE* data, UINT32 frames, bool silent) {
    const UINT frameBytes = channels_ * bytesPerSample_;
    for (UINT32 f = 0; f < frames; ++f) {
        float mono = 0;
        if (!silent) {
            const BYTE* p = data + (size_t)f * frameBytes;
            for (UINT c = 0; c < channels_; ++c, p += bytesPerSample_) {
                float v = 0;
                if (isFloat_ && bytesPerSample_ == 4) memcpy(&v, p, 4);
                else if (bytesPerSample_ == 2) {
                    int16_t s;
                    memcpy(&s, p, 2);
                    v = s / 32768.0f;
                } else if (bytesPerSample_ == 3) {
                    v = (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) / 2147483648.0f;
                } else if (bytesPerSample_ == 4) {
                    int32_t s;
                    memcpy(&s, p, 4);
                    v = s / 2147483648.0f;
                }
                mono += v;
            }
            mono /= (float)channels_;
        }
        ring_[cursor_] = std::isfinite(mono) ? mono : 0.0f;
        cursor_ = (cursor_ + 1) % kFftSize;
        filled_ = std::min(kFftSize, filled_ + 1);
        if (++sinceHop_ >= hop_ && filled_ == kFftSize) {
            sinceHop_ = 0;
            analyse();
        }
    }
}

void AudioSpectrum::analyse() {
    static thread_local std::vector<std::complex<float>> buf(kFftSize);
    for (size_t i = 0; i < kFftSize; ++i) buf[i] = std::complex<float>(ring_[(cursor_ + i) % kFftSize] * window_[i], 0.0f);
    fft(buf.data());
    float next[kBands];
    bool silent = true;
    // Синус полной шкалы с окном Ханна даёт |X| = N/4: от него — децибелы
    const float reference = (float)kFftSize / 4.0f;
    for (int b = 0; b < kBands; ++b) {
        float energy = 0;
        for (int i = firstBin_[b]; i < lastBin_[b]; ++i) energy += std::norm(buf[(size_t)i]);
        next[b] = 20.0f * std::log10(std::max(1e-7f, std::sqrt(energy) / reference));
        silent &= next[b] < kSilenceDb;
    }
    {
        std::lock_guard lock(mutex_);
        std::copy(next, next + kBands, bands_);
    }
    // Тишина подряд — ни сообщений, ни кадров
    const bool post = !(silent && wasSilent_);
    wasSilent_ = silent;
    if (post && !posted_.exchange(true)) PostMessageW(notify_, WM_APP_SPECTRUM, 0, 0);
}

} // namespace tahoe
