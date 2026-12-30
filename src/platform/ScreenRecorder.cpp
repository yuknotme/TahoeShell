#include "platform/ScreenRecorder.h"
#include "platform/RecordLimits.h"
#include "platform/OnExit.h"
#include "core/Log.h"

#include <audioclient.h>
#include <codecapi.h>
#include <d3d11.h>
#include <mfapi.h>
#include <mferror.h>
#include <mfidl.h>
#include <mfreadwrite.h>
#include <mmdeviceapi.h>
#include <condition_variable>
#include <deque>
#include <thread>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#pragma comment(lib, "mfplat.lib")
#pragma comment(lib, "mfreadwrite.lib")
#pragma comment(lib, "mfuuid.lib")
#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "d3d11.lib")
#pragma comment(lib, "ole32.lib")
#pragma comment(lib, "windowsapp.lib")

// Запись экрана (⌘⇧5 → «Записать» у Mac). Три потока на запись:
//  • захват (он же главный): WGC монитора → своя текстура с последним видом области → staging → память, не чаще fps;
//  • звук (только MP4): WASAPI loopback колонок и микрофон → 48 кГц стерео 16 бит по часам QPC (тишина дополняется);
//  • кодировщик: Media Foundation SinkWriter (H.264 + AAC) или WIC GIF — по мере поступления, очередь кадров ограничена.
// Все времена — в единицах 100 нс от начала записи, по той же шкале QPC, что SystemRelativeTime кадров WGC и
// u64QPCPosition пакетов звука.

namespace tahoe {

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wdx = winrt::Windows::Graphics::DirectX;

namespace {

constexpr LONGLONG kSecond = 10'000'000;         // 100 нс в секунде
constexpr UINT kRate = 48000;                    // частота звука в файле
constexpr LONGLONG kAudioLag = kRate * 150 / 1000; // звук смешивается с отставанием 150 мс: пакеты устройств успевают прийти
constexpr LONGLONG kKeepAlive = kSecond;           // кадр без изменений повторяется в MP4 не реже раза в секунду
static_assert(kRate==recording::rate);

LONGLONG qpcFreq() {
    static const LONGLONG f = [] {
        LARGE_INTEGER v;
        QueryPerformanceFrequency(&v);
        return v.QuadPart;
    }();
    return f;
}

// Сейчас — в 100 нс по шкале QPC (как SystemRelativeTime у WGC)
LONGLONG now100ns() {
    LARGE_INTEGER v;
    QueryPerformanceCounter(&v);
    const LONGLONG f = qpcFreq();
    return v.QuadPart / f * kSecond + v.QuadPart % f * kSecond / f;
}

std::wstring hrText(const wchar_t* what, HRESULT hr) {
    wchar_t buf[160];
    swprintf_s(buf, L"%s (0x%08X)", what, (unsigned)hr);
    return buf;
}

struct VideoFrame {
    LONGLONG t = 0;                 // от начала записи
    ComPtr<IMFMediaBuffer> buffer;  // MP4: RGB32 сверху вниз
    std::vector<uint8_t> bgra;      // GIF: кадр области как есть
};

struct AudioChunk {
    LONGLONG pos = 0;               // номер первого отсчёта (48 кГц) от начала записи
    std::vector<int16_t> pcm;       // стерео, чередование L R
};

// Одна запись — от start до готового файла. Живёт, пока не дописан файл, даже если ScreenRecorder уже начал новую
struct Session {
    RecordRequest req;
    std::atomic<HWND> notify{nullptr};
    std::wstring destination;
    std::unique_ptr<RecordResult> result;
    std::atomic<bool> limited{false};
    LONGLONG t0 = 0;                // начало записи, 100 нс QPC
    UINT cropW = 0, cropH = 0;      // сколько точек берём с экрана
    UINT outW = 0, outH = 0;        // кадр в файле
    HANDLE stopEvent = nullptr;     // ручной сброс: stop / cancel / ошибка / монитор пропал

    std::atomic<bool> running{true};
    std::atomic<bool> cancelled{false};
    std::atomic<bool> failed{false};
    std::atomic<bool> finished{false};
    std::atomic<LONGLONG> stopAt{0}; // момент остановки (абсолютный, 100 нс); 0 — ещё идёт

    // очередь кодировщика
    std::mutex m;
    std::condition_variable cv;
    std::deque<VideoFrame> video;
    std::deque<AudioChunk> audio;
    bool videoDone = false, audioDone = true;
    std::wstring error;             // первая ошибка (под m)
    size_t droppedFrames = 0;

    Session() { stopEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr); }
    ~Session() {
        if (stopEvent) CloseHandle(stopEvent);
    }

    LONGLONG rel(LONGLONG abs) const { return abs - t0; }
    // Время остановки от начала записи (пока не остановлена — «сейчас»)
    LONGLONG stopRel() const {
        const LONGLONG s = stopAt.load();
        return rel(s ? s : now100ns());
    }
    void requestStop(LONGLONG at=0) {
        LONGLONG expected = 0;
        const auto stop=at?at:now100ns();
        while ((!expected || stop<expected) && !stopAt.compare_exchange_weak(expected,stop)) {}
        running = false;
        SetEvent(stopEvent);
    }
    void fault() noexcept {
        failed=true;
        requestStop();
        cv.notify_all();
    }
    void fail(const std::wstring& what) {
        {
            std::lock_guard lock(m);
            if (error.empty()) error = what;
        }
        fault();
    }
};

// ---------------------------------------------------------------- звук

// Один источник звука: колонки (loopback) или микрофон. Приводится к 48 кГц стерео float и кладётся на общую шкалу
struct AudioSource {
    const char* name = "";
    ComPtr<IAudioClient> client;
    ComPtr<IAudioCaptureClient> capture;
    HANDLE event = nullptr;         // есть, если устройство согласилось будить событием
    UINT rate = 0, channels = 0, bits = 0, blockAlign = 0;
    bool isFloat = false;
    // линейный пересэмплер: phase — положение следующего выходного отсчёта, 0 — последний отсчёт прошлого пакета
    double step = 1.0, phase = 0.0;
    float prevL = 0, prevR = 0;
    // накопленное, ещё не смешанное: fifo[head…] — стерео, первый отсчёт стоит на шкале в pos
    std::vector<float> fifo;
    size_t head = 0;
    LONGLONG pos = 0;
    std::vector<float> tmpIn, tmpOut;

    ~AudioSource() {
        if (event) CloseHandle(event);
    }
    size_t avail() const { return fifo.size() / 2 - head; }
    LONGLONG endPos() const { return pos + (LONGLONG)avail(); }

    void compact() {
        if (head > 4096 && head * 2 > fifo.size() / 2) {
            fifo.erase(fifo.begin(), fifo.begin() + (ptrdiff_t)head * 2);
            head = 0;
        }
    }

    // Пакет устройства → float стерео исходной частоты (tmpIn)
    void toStereo(const BYTE* data, UINT frames, bool silent) {
        tmpIn.assign((size_t)frames * 2, 0.0f);
        if (silent || !data) return;
        for (UINT i = 0; i < frames; ++i) {
            const BYTE* f = data + (size_t)i * blockAlign;
            auto sample = [&](UINT c) -> float {
                const BYTE* p = f + (size_t)c * (bits / 8);
                if (isFloat) return bits == 64 ? (float)*(const double*)p : *(const float*)p;
                switch (bits) {
                case 8: return ((int)*p - 128) / 128.0f;
                case 16: return *(const int16_t*)p / 32768.0f;
                case 24: return (int32_t)((uint32_t)p[0] << 8 | (uint32_t)p[1] << 16 | (uint32_t)p[2] << 24) / 2147483648.0f;
                case 32: return *(const int32_t*)p / 2147483648.0f;
                }
                return 0.0f;
            };
            const float l = sample(0);
            const float r = channels > 1 ? sample(1) : l;
            tmpIn[(size_t)i * 2] = l;
            tmpIn[(size_t)i * 2 + 1] = r;
        }
    }

    // tmpIn → tmpOut на 48 кГц (линейная интерполяция, состояние переходит между пакетами)
    void resample() {
        const size_t n = tmpIn.size() / 2;
        if (rate == kRate) {
            tmpOut = tmpIn;
            return;
        }
        tmpOut.clear();
        if (!n) return;
        // s[0] = прошлый отсчёт, s[k] = tmpIn[k-1]
        while (phase < (double)n) {
            const size_t i = (size_t)phase;
            const float fr = (float)(phase - (double)i);
            const float l0 = i == 0 ? prevL : tmpIn[(i - 1) * 2], r0 = i == 0 ? prevR : tmpIn[(i - 1) * 2 + 1];
            const float l1 = tmpIn[i * 2], r1 = tmpIn[i * 2 + 1];
            tmpOut.push_back(l0 + (l1 - l0) * fr);
            tmpOut.push_back(r0 + (r1 - r0) * fr);
            phase += step;
        }
        phase -= (double)n;
        prevL = tmpIn[(n - 1) * 2];
        prevR = tmpIn[(n - 1) * 2 + 1];
    }

    // Положить tmpOut на шкалу: пакет должен начинаться в packetPos. Разрыв — тишина, забег вперёд — отбросить перекрытие
    void place(LONGLONG packetPos) {
        const size_t n = tmpOut.size() / 2;
        if (!n) return;
        const auto where=recording::place(endPos(),packetPos,avail(),n);
        if (where.reset) {
            // A clock discontinuity (e.g. suspend) is a new timestamp, not
            // a request to materialize hours of zeros in a single vector.
            fifo.clear();
            head=0;
            pos=packetPos;
        }
        if (where.silence) fifo.insert(fifo.end(),where.silence*2,0.0f);
        const auto skip=where.skip;
        fifo.insert(fifo.end(), tmpOut.begin() + (ptrdiff_t)skip * 2, tmpOut.end());
    }

    // Всё, что устройство накопило, — на шкалу. false — устройство пропало
    bool read(LONGLONG t0) {
        for (;;) {
            UINT32 packet = 0;
            HRESULT hr = capture->GetNextPacketSize(&packet);
            if (FAILED(hr)) return false;
            if (!packet) return true;
            BYTE* data = nullptr;
            UINT32 frames = 0;
            DWORD flags = 0;
            UINT64 devPos = 0, qpcPos = 0;
            hr = capture->GetBuffer(&data, &frames, &flags, &devPos, &qpcPos);
            if (FAILED(hr)) return false;
            if (hr == AUDCLNT_S_BUFFER_EMPTY) return true;
            if (frames>rate) {capture->ReleaseBuffer(frames);return false;}
            toStereo(data, frames, (flags & AUDCLNT_BUFFERFLAGS_SILENT) != 0);
            capture->ReleaseBuffer(frames);
            resample();
            LONGLONG at = endPos();
            if (!(flags & AUDCLNT_BUFFERFLAGS_TIMESTAMP_ERROR) && qpcPos)
                at = ((LONGLONG)qpcPos - t0) * kRate / kSecond;
            place(at);
        }
    }

    // Добавить в mix отсчёты шкалы [from, from+n). Чего нет — тишина; молчащий источник сдвигает свою шкалу
    void take(LONGLONG from, size_t n, float* mix) {
        size_t a = avail();
        if (pos < from) {
            const size_t d = (size_t)std::min<LONGLONG>(from - pos, (LONGLONG)a);
            head += d;
            pos += (LONGLONG)d;
            a -= d;
            if (pos < from) pos = from;
        }
        const LONGLONG lead = pos - from;
        if (lead < (LONGLONG)n) {
            const size_t cnt = std::min(a, n - (size_t)lead);
            const float* src = fifo.data() + head * 2;
            float* dst = mix + (size_t)lead * 2;
            for (size_t i = 0; i < cnt * 2; ++i) dst[i] += src[i];
            head += cnt;
            pos += (LONGLONG)cnt;
            a -= cnt;
        }
        if (a == 0) {
            fifo.clear();
            head = 0;
            if (pos < from + (LONGLONG)n) pos = from + (LONGLONG)n;
        }
        compact();
    }
};

// Открыть устройство по умолчанию. nullptr — не вышло (в журнал)
std::unique_ptr<AudioSource> openAudio(IMMDeviceEnumerator* en, EDataFlow flow, const char* name) {
    auto src = std::make_unique<AudioSource>();
    src->name = name;
    const bool loopback = flow == eRender;
    ComPtr<IMMDevice> dev;
    HRESULT hr = en->GetDefaultAudioEndpoint(flow, eConsole, &dev);
    if (FAILED(hr)) {
        TLOG("record: no default %s device (0x%08x)", name, (unsigned)hr);
        return nullptr;
    }
    hr = dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)src->client.GetAddressOf());
    if (FAILED(hr)) {
        TLOG("record: %s activate failed 0x%08x", name, (unsigned)hr);
        return nullptr;
    }
    WAVEFORMATEX* wf = nullptr;
    hr = src->client->GetMixFormat(&wf);
    if (FAILED(hr) || !wf) {
        TLOG("record: %s mix format failed 0x%08x", name, (unsigned)hr);
        return nullptr;
    }
    WORD tag = wf->wFormatTag;
    if (tag == WAVE_FORMAT_EXTENSIBLE && wf->cbSize >= 22) tag = (WORD)((const WAVEFORMATEXTENSIBLE*)wf)->SubFormat.Data1;
    src->rate = wf->nSamplesPerSec;
    src->channels = wf->nChannels;
    src->bits = wf->wBitsPerSample;
    src->blockAlign = wf->nBlockAlign;
    src->isFloat = tag == WAVE_FORMAT_IEEE_FLOAT;
    const bool supported = src->rate>=8000 && src->rate<=384000 && src->channels && src->channels<=128 && src->blockAlign >= src->channels * (src->bits / 8) &&
                           ((src->isFloat && (src->bits == 32 || src->bits == 64)) ||
                            (tag == WAVE_FORMAT_PCM && (src->bits == 8 || src->bits == 16 || src->bits == 24 || src->bits == 32)));
    if (!supported) {
        TLOG("record: %s format not supported (tag %u, %u bits)", name, tag, src->bits);
        CoTaskMemFree(wf);
        return nullptr;
    }
    const REFERENCE_TIME buffer = 2'000'000; // 200 мс
    DWORD flags = (loopback ? AUDCLNT_STREAMFLAGS_LOOPBACK : 0) | AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
    hr = src->client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, buffer, 0, wf, nullptr);
    if (FAILED(hr)) {
        // старые сборки не будят loopback событием — тогда по таймеру потока звука
        src->client.Reset();
        dev->Activate(__uuidof(IAudioClient), CLSCTX_ALL, nullptr, (void**)src->client.GetAddressOf());
        flags &= ~AUDCLNT_STREAMFLAGS_EVENTCALLBACK;
        hr = src->client ? src->client->Initialize(AUDCLNT_SHAREMODE_SHARED, flags, buffer, 0, wf, nullptr) : E_FAIL;
    }
    CoTaskMemFree(wf);
    if (FAILED(hr)) {
        TLOG("record: %s initialize failed 0x%08x", name, (unsigned)hr);
        return nullptr;
    }
    if (flags & AUDCLNT_STREAMFLAGS_EVENTCALLBACK) {
        src->event = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        if (FAILED(src->client->SetEventHandle(src->event))) {
            CloseHandle(src->event);
            src->event = nullptr;
        }
    }
    hr = src->client->GetService(IID_PPV_ARGS(&src->capture));
    if (FAILED(hr)) {
        TLOG("record: %s capture service failed 0x%08x", name, (unsigned)hr);
        return nullptr;
    }
    src->step = (double)src->rate / kRate;
    TLOG("record: %s %u Hz %u ch %u bit%s%s", name, src->rate, src->channels, src->bits, src->isFloat ? " float" : "",
         src->event ? "" : " (timer)");
    return src;
}

// Поток звука: читает источники, смешивает по шкале (с отставанием kAudioLag), отдаёт кодировщику кусками
void audioThread(Session* s, std::vector<std::unique_ptr<AudioSource>>* sources) {
    SetThreadDescription(GetCurrentThread(), L"TahoeShell Screen Recorder Audio");
    winrt::check_hresult(CoInitializeEx(nullptr,COINIT_MULTITHREADED));
    OnExit leave([] { CoUninitialize(); });
    for (auto& src : *sources) {
        src->pos = 0;
        if (FAILED(src->client->Start())) TLOG("record: %s start failed", src->name);
    }
    std::vector<HANDLE> waits{s->stopEvent};
    bool timer = false;
    for (auto& src : *sources) {
        if (src->event) waits.push_back(src->event);
        else timer = true;
    }
    LONGLONG written = 0;
    std::vector<float> mix;
    for (;;) {
        // без событий (тишина в колонках событий не даёт) смешивать всё равно надо — раз в 50 мс, с таймером — 10 мс
        WaitForMultipleObjects((DWORD)waits.size(), waits.data(), FALSE, timer ? 10 : 50);
        const bool stopping = WaitForSingleObject(s->stopEvent, 0) == WAIT_OBJECT_0;
        for (auto& src : *sources) {
            if (src->capture && !src->read(s->t0)) {
                TLOG("record: %s device lost, silence from now", src->name);
                src->client->Stop();
                src->capture.Reset();
            }
        }
        const LONGLONG target = stopping ? s->stopRel() * kRate / kSecond : s->rel(now100ns()) * kRate / kSecond - kAudioLag;
        if (target-written>recording::maxAudio) {
            s->limited=true;
            s->requestStop(s->t0+written*kSecond/kRate);
            break;
        }
        while (written < target) {
            const size_t n = (size_t)std::min<LONGLONG>(target - written, kRate / 10);
            mix.assign(n * 2, 0.0f);
            for (auto& src : *sources) src->take(written, n, mix.data());
            AudioChunk chunk;
            chunk.pos = written;
            chunk.pcm.resize(n * 2);
            for (size_t i = 0; i < n * 2; ++i) chunk.pcm[i] = (int16_t)std::lround(std::clamp(mix[i], -1.0f, 1.0f) * 32767.0f);
            written += (LONGLONG)n;
            {
                std::lock_guard lock(s->m);
                const auto queued=s->audio.empty()?0:written-s->audio.front().pos;
                if (!recording::acceptsAudio(queued,s->audio.size())) {
                    s->limited=true;
                    s->requestStop();
                    break;
                }
                s->audio.push_back(std::move(chunk));
            }
            s->cv.notify_all();
        }
        if (stopping || s->limited) break;
    }
    for (auto& src : *sources)
        if (src->capture) src->client->Stop();
    {
        std::lock_guard lock(s->m);
        s->audioDone = true;
    }
    s->cv.notify_all();
}

// ---------------------------------------------------------------- кодировщики

struct Mp4Writer {
    ComPtr<IMFSinkWriter> writer;
    DWORD videoStream = 0, audioStream = 0;
    bool hasAudio = false;
};

ComPtr<IMFMediaType> videoType(const GUID& subtype, UINT w, UINT h, UINT fps) {
    ComPtr<IMFMediaType> t;
    winrt::check_hresult(MFCreateMediaType(&t));
    t->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    t->SetGUID(MF_MT_SUBTYPE, subtype);
    t->SetUINT32(MF_MT_INTERLACE_MODE, MFVideoInterlace_Progressive);
    MFSetAttributeSize(t.Get(), MF_MT_FRAME_SIZE, w, h);
    MFSetAttributeRatio(t.Get(), MF_MT_FRAME_RATE, fps, 1);
    MFSetAttributeRatio(t.Get(), MF_MT_PIXEL_ASPECT_RATIO, 1, 1);
    return t;
}

// Создать файл MP4: видео H.264 и (если есть звук) AAC. Сначала с аппаратным кодировщиком и профилем High, потом проще
HRESULT createMp4(Session* s, bool withAudio, Mp4Writer& out, std::wstring& err) {
    const UINT fps = std::clamp<UINT>(s->req.fps, 1, 120);
    const double bits = (double)s->outW * s->outH * fps * 0.15;
    const UINT32 bitrate = (UINT32)std::clamp(bits, 2.0e6, 50.0e6);
    HRESULT hr = E_FAIL;
    for (int attempt = 0; attempt < 4; ++attempt) {
        const bool hardware = attempt < 2, high = attempt % 2 == 0;
        out = {};
        ComPtr<IMFAttributes> attrs;
        winrt::check_hresult(MFCreateAttributes(&attrs,3));
        attrs->SetUINT32(MF_READWRITE_ENABLE_HARDWARE_TRANSFORMS, hardware ? TRUE : FALSE);
        attrs->SetGUID(MF_TRANSCODE_CONTAINERTYPE, MFTranscodeContainerType_MPEG4);
        hr = MFCreateSinkWriterFromURL(s->req.path.c_str(), nullptr, attrs.Get(), &out.writer);
        if (FAILED(hr)) {
            err = hrText(L"не создать файл MP4", hr);
            return hr;
        }
        auto vout = videoType(MFVideoFormat_H264, s->outW, s->outH, fps);
        vout->SetUINT32(MF_MT_AVG_BITRATE, bitrate);
        if (high) vout->SetUINT32(MF_MT_MPEG2_PROFILE, eAVEncH264VProfile_High);
        hr = out.writer->AddStream(vout.Get(), &out.videoStream);
        if (SUCCEEDED(hr)) {
            auto vin = videoType(MFVideoFormat_RGB32, s->outW, s->outH, fps);
            vin->SetUINT32(MF_MT_DEFAULT_STRIDE, (UINT32)(s->outW * 4)); // положительный шаг — строки сверху вниз
            hr = out.writer->SetInputMediaType(out.videoStream, vin.Get(), nullptr);
        }
        if (SUCCEEDED(hr)) break;
        TLOG("record: H.264 setup failed 0x%08x (hardware %d, high %d)", (unsigned)hr, hardware, high);
    }
    if (FAILED(hr)) {
        out = {};
        err = hrText(L"кодировщик H.264 не принял кадр", hr);
        return hr;
    }
    if (withAudio) {
        ComPtr<IMFMediaType> aout, ain;
        winrt::check_hresult(MFCreateMediaType(&aout));
        aout->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        aout->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_AAC);
        aout->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        aout->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kRate);
        aout->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
        aout->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, 20000); // 160 кбит/с
        winrt::check_hresult(MFCreateMediaType(&ain));
        ain->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Audio);
        ain->SetGUID(MF_MT_SUBTYPE, MFAudioFormat_PCM);
        ain->SetUINT32(MF_MT_AUDIO_BITS_PER_SAMPLE, 16);
        ain->SetUINT32(MF_MT_AUDIO_SAMPLES_PER_SECOND, kRate);
        ain->SetUINT32(MF_MT_AUDIO_NUM_CHANNELS, 2);
        ain->SetUINT32(MF_MT_AUDIO_BLOCK_ALIGNMENT, 4);
        ain->SetUINT32(MF_MT_AUDIO_AVG_BYTES_PER_SECOND, kRate * 4);
        HRESULT ahr = out.writer->AddStream(aout.Get(), &out.audioStream);
        if (SUCCEEDED(ahr)) ahr = out.writer->SetInputMediaType(out.audioStream, ain.Get(), nullptr);
        if (SUCCEEDED(ahr)) out.hasAudio = true;
        else {
            TLOG("record: AAC setup failed 0x%08x, video only",(unsigned)ahr);
            out={}; // discard a partially added audio stream before BeginWriting
            return createMp4(s,false,out,err);
        }
    }
    hr = out.writer->BeginWriting();
    if (FAILED(hr)) {
        out = {};
        err = hrText(L"файл MP4 не начал запись", hr);
        return hr;
    }
    TLOG("record: mp4 %ux%u %u fps %u kbit/s%s", s->outW, s->outH, fps, bitrate / 1000, out.hasAudio ? " + aac" : "");
    return hr;
}

struct GifWriter {
    ComPtr<IWICImagingFactory> factory;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> encoder;
    UINT frames = 0;
};

HRESULT setBytes(IWICMetadataQueryWriter* qw, const wchar_t* name, const UCHAR* data, ULONG n) {
    PROPVARIANT v;
    PropVariantInit(&v);
    v.vt = VT_UI1 | VT_VECTOR;
    v.caub.cElems = n;
    v.caub.pElems = const_cast<UCHAR*>(data);
    return qw->SetMetadataByName(name, &v); // память не наша — PropVariantClear не нужен
}

HRESULT setU16(IWICMetadataQueryWriter* qw, const wchar_t* name, USHORT value) {
    PROPVARIANT v;
    PropVariantInit(&v);
    v.vt = VT_UI2;
    v.uiVal = value;
    return qw->SetMetadataByName(name, &v);
}

HRESULT createGif(Session* s, GifWriter& g, std::wstring& err) {
    HRESULT hr = CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&g.factory));
    if (SUCCEEDED(hr)) hr = g.factory->CreateStream(&g.stream);
    if (SUCCEEDED(hr)) hr = g.stream->InitializeFromFilename(s->req.path.c_str(), GENERIC_WRITE);
    if (FAILED(hr)) {
        err = hrText(L"не создать файл GIF", hr);
        return hr;
    }
    hr = g.factory->CreateEncoder(GUID_ContainerFormatGif, nullptr, &g.encoder);
    if (SUCCEEDED(hr)) hr = g.encoder->Initialize(g.stream.Get(), WICBitmapEncoderNoCache);
    if (FAILED(hr)) {
        err = hrText(L"нет кодировщика GIF", hr);
        return hr;
    }
    ComPtr<IWICMetadataQueryWriter> qw;
    if (SUCCEEDED(g.encoder->GetMetadataQueryWriter(&qw))) {
        static const UCHAR app[] = {'N', 'E', 'T', 'S', 'C', 'A', 'P', 'E', '2', '.', '0'};
        static const UCHAR loop[] = {3, 1, 0, 0, 0}; // подблок 3 байта: 1, повторов 0 (бесконечно)
        if (FAILED(setBytes(qw.Get(), L"/appext/Application", app, sizeof(app))) || FAILED(setBytes(qw.Get(), L"/appext/Data", loop, sizeof(loop))))
            TLOG("record: gif loop metadata failed");
        setU16(qw.Get(), L"/logscrdesc/Width", (USHORT)s->outW);
        setU16(qw.Get(), L"/logscrdesc/Height", (USHORT)s->outH);
    }
    TLOG("record: gif %ux%u (from %ux%u) %u fps", s->outW, s->outH, s->cropW, s->cropH, s->req.gifFps);
    return S_OK;
}

// Кадр GIF: уменьшить, своя палитра 256 цветов, дизеринг, задержка в сотых секунды
HRESULT writeGifFrame(Session* s, GifWriter& g, const std::vector<uint8_t>& bgra, USHORT delayCs) {
    IWICImagingFactory* f = g.factory.Get();
    ComPtr<IWICBitmap> src, scaled;
    HRESULT hr = f->CreateBitmapFromMemory(s->cropW, s->cropH, GUID_WICPixelFormat32bppBGR, s->cropW * 4, (UINT)bgra.size(),
                                           const_cast<BYTE*>(bgra.data()), &src);
    if (FAILED(hr)) return hr;
    if (s->outW != s->cropW || s->outH != s->cropH) {
        ComPtr<IWICBitmapScaler> scaler;
        hr = f->CreateBitmapScaler(&scaler);
        if (SUCCEEDED(hr)) hr = scaler->Initialize(src.Get(), s->outW, s->outH, WICBitmapInterpolationModeHighQualityCubic);
        if (FAILED(hr) && scaler) hr = scaler->Initialize(src.Get(), s->outW, s->outH, WICBitmapInterpolationModeFant);
        if (SUCCEEDED(hr)) hr = f->CreateBitmapFromSource(scaler.Get(), WICBitmapCacheOnLoad, &scaled);
        if (FAILED(hr)) return hr;
    } else {
        scaled = src;
    }
    ComPtr<IWICPalette> palette;
    ComPtr<IWICFormatConverter> conv;
    hr = f->CreatePalette(&palette);
    if (SUCCEEDED(hr)) hr = palette->InitializeFromBitmap(scaled.Get(), 256, FALSE);
    if (SUCCEEDED(hr)) hr = f->CreateFormatConverter(&conv);
    if (SUCCEEDED(hr))
        hr = conv->Initialize(scaled.Get(), GUID_WICPixelFormat8bppIndexed, WICBitmapDitherTypeErrorDiffusion, palette.Get(), 0.0,
                              WICBitmapPaletteTypeCustom);
    if (FAILED(hr)) return hr;
    ComPtr<IWICBitmapFrameEncode> frame;
    ComPtr<IPropertyBag2> props;
    hr = g.encoder->CreateNewFrame(&frame, &props);
    if (SUCCEEDED(hr)) hr = frame->Initialize(props.Get());
    if (SUCCEEDED(hr)) hr = frame->SetSize(s->outW, s->outH);
    WICPixelFormatGUID pf = GUID_WICPixelFormat8bppIndexed;
    if (SUCCEEDED(hr)) hr = frame->SetPixelFormat(&pf);
    if (SUCCEEDED(hr)) hr = frame->SetPalette(palette.Get());
    if (FAILED(hr)) return hr;
    ComPtr<IWICMetadataQueryWriter> qw;
    if (SUCCEEDED(frame->GetMetadataQueryWriter(&qw))) {
        setU16(qw.Get(), L"/grctlext/Delay", delayCs);
        PROPVARIANT v;
        PropVariantInit(&v);
        v.vt = VT_UI1;
        v.bVal = 1; // кадр остаётся под следующим (кадры всё равно целые)
        qw->SetMetadataByName(L"/grctlext/Disposal", &v);
    }
    hr = frame->WriteSource(conv.Get(), nullptr);
    if (SUCCEEDED(hr)) hr = frame->Commit();
    if (SUCCEEDED(hr)) ++g.frames;
    return hr;
}

HRESULT writeVideoSample(Mp4Writer& w, IMFMediaBuffer* buf, LONGLONG t, LONGLONG d) {
    ComPtr<IMFSample> sample;
    HRESULT hr = MFCreateSample(&sample);
    if (SUCCEEDED(hr)) hr = sample->AddBuffer(buf);
    if (SUCCEEDED(hr)) hr = sample->SetSampleTime(t);
    if (SUCCEEDED(hr)) hr = sample->SetSampleDuration(std::max<LONGLONG>(d, 10'000));
    if (SUCCEEDED(hr)) hr = w.writer->WriteSample(w.videoStream, sample.Get());
    return hr;
}

HRESULT writeAudioSample(Mp4Writer& w, const AudioChunk& c) {
    const DWORD bytes = (DWORD)(c.pcm.size() * sizeof(int16_t));
    ComPtr<IMFMediaBuffer> buf;
    HRESULT hr = MFCreateMemoryBuffer(bytes, &buf);
    BYTE* p = nullptr;
    if (SUCCEEDED(hr)) hr = buf->Lock(&p, nullptr, nullptr);
    if (FAILED(hr)) return hr;
    memcpy(p, c.pcm.data(), bytes);
    hr=buf->Unlock();
    if (SUCCEEDED(hr)) hr=buf->SetCurrentLength(bytes);
    if (FAILED(hr)) return hr;
    ComPtr<IMFSample> sample;
    hr = MFCreateSample(&sample);
    const LONGLONG frames = (LONGLONG)c.pcm.size() / 2;
    if (SUCCEEDED(hr)) hr = sample->AddBuffer(buf.Get());
    if (SUCCEEDED(hr)) hr = sample->SetSampleTime(c.pos * kSecond / kRate);
    if (SUCCEEDED(hr)) hr = sample->SetSampleDuration((c.pos + frames) * kSecond / kRate - c.pos * kSecond / kRate);
    if (SUCCEEDED(hr)) hr = w.writer->WriteSample(w.audioStream, sample.Get());
    return hr;
}

// Поток кодировщика. Сам создаёт файл (SinkWriter с аппаратным кодировщиком — до 0.7 с): захват и звук тем временем
// уже идут, первый кадр ждёт в очереди. Держит один кадр «в ожидании»: его длительность (задержка GIF) известна только
// со следующим
void encoderThread(Session* s, bool withAudio, bool* finalized) {
    SetThreadDescription(GetCurrentThread(), L"TahoeShell Screen Recorder Encoder");
    winrt::check_hresult(CoInitializeEx(nullptr,COINIT_MULTITHREADED));
    OnExit leave([] { CoUninitialize(); });
    std::optional<VideoFrame> pending;
    bool broken = false;
    Mp4Writer mp4w;
    GifWriter gifw;
    Mp4Writer* mp4 = nullptr;
    GifWriter* gif = nullptr;
    {
        std::wstring err;
        if (s->req.gif) {
            if (SUCCEEDED(createGif(s, gifw, err))) gif = &gifw;
        } else if (SUCCEEDED(createMp4(s, withAudio, mp4w, err))) {
            mp4 = &mp4w;
        }
        if (!mp4 && !gif) { // дальше только разбирает очередь, пока захват не остановится
            broken = true;
            s->fail(err.empty() ? std::wstring(L"файл записи не создан") : err);
        }
    }
    auto check = [&](HRESULT hr, const wchar_t* what) {
        if (SUCCEEDED(hr) || broken) return;
        broken = true;
        TLOG("record: encoder failed 0x%08x", (unsigned)hr);
        s->fail(hrText(what, hr));
    };
    auto emit = [&](const VideoFrame& f, LONGLONG until) {
        if (broken) return;
        if (gif) {
            const LONGLONG a = (f.t + 50'000) / 100'000, b = (until + 50'000) / 100'000; // сотые секунды по абсолютной шкале
            const USHORT delay = (USHORT)std::clamp<LONGLONG>(b - a, 2, 65535);
            check(writeGifFrame(s, *gif, f.bgra, delay), L"кадр GIF не записан");
        } else {
            check(writeVideoSample(*mp4, f.buffer.Get(), f.t, until - f.t), L"кадр видео не записан");
        }
    };
    for (;;) {
        std::deque<AudioChunk> audio;
        std::optional<VideoFrame> next;
        bool done = false;
        {
            std::unique_lock lock(s->m);
            s->cv.wait_for(lock, std::chrono::milliseconds(250),
                           [&] { return !s->video.empty() || !s->audio.empty() || (s->videoDone && s->audioDone); });
            audio.swap(s->audio);
            if (!s->video.empty()) {
                next = std::move(s->video.front());
                s->video.pop_front();
            }
            done = s->videoDone && s->audioDone && s->video.empty() && s->audio.empty() && !next && audio.empty();
        }
        if (!broken && mp4 && mp4->hasAudio)
            for (const auto& c : audio) check(writeAudioSample(*mp4, c), L"звук не записан");
        if (next) {
            if (pending) {
                if (next->t <= pending->t) next->t = pending->t + 10'000;
                emit(*pending, next->t);
            }
            pending = std::move(next);
        }
        // MP4: экран не меняется — повторить кадр, чтобы в файле не было многосекундной дыры (перемотка, проигрыватели)
        if (mp4 && pending && !s->stopAt.load()) {
            const LONGLONG now = s->rel(now100ns()) - kSecond / 10;
            if (now-pending->t>6*kSecond) {
                s->limited=true;
                s->requestStop(s->t0+pending->t+kKeepAlive);
            } else if (now - pending->t >= kKeepAlive) {
                emit(*pending, now);
                pending->t = now;
            }
        }
        if (done) break;
    }
    const LONGLONG end = s->stopRel();
    if (pending && !s->cancelled) emit(*pending, std::max(end, pending->t + 10'000));
    if (!s->cancelled && !broken) {
        if (!pending) {
            s->fail(L"нет кадров записи");
        } else if (mp4) {
            const HRESULT hr = mp4->writer->Finalize();
            if (FAILED(hr)) s->fail(hrText(L"файл MP4 не дописан", hr));
            else *finalized = true;
        } else if (gif->frames) {
            const HRESULT hr = gif->encoder->Commit();
            if (FAILED(hr)) s->fail(hrText(L"файл GIF не дописан", hr));
            else *finalized = true;
        } else {
            s->fail(L"в GIF нет ни одного кадра");
        }
    }
    // отпустить файл здесь же, в своём потоке
    mp4w = {};
    gifw = {};
}

// ---------------------------------------------------------------- захват

void pushFrame(Session* s, VideoFrame&& f) {
    {
        std::lock_guard lock(s->m);
        const size_t cap=recording::videoQueue(s->req.gif,s->cropW,s->cropH);
        if (s->video.size() >= cap) { // кодировщик не успевает: самый новый из ждущих заменить свежим
            s->video.pop_back();
            ++s->droppedFrames;
        }
        s->video.push_back(std::move(f));
    }
    s->cv.notify_all();
}

// Главный поток записи: всё готовит, захватывает, дожидается кодировщика, сообщает результат
void publishRecording(Session* s, bool finalized, const std::wstring& startError, size_t framesCaptured) {
    auto& r=s->result;
    r->path=s->req.path;
    r->limited=s->limited;
    r->cancelled = s->cancelled;
    {
        std::lock_guard lock(s->m);
        r->error = startError.empty() ? s->error : startError;
    }
    if (s->failed && r->error.empty()) r->error=L"запись прервана";
    r->limited=r->limited || s->failed;
    r->ok=!r->cancelled && finalized;
    if (r->ok) {
        // Publish without overwriting a file another application created
        // during the recording. The completed work file is a safe fallback.
        if (MoveFileExW(s->req.path.c_str(),s->destination.c_str(),MOVEFILE_WRITE_THROUGH)) r->path=s->destination;
        r->seconds = (double)s->stopRel() / kSecond;
        r->width = s->outW;
        r->height = s->outH;
    } else if (finalized && r->cancelled) {
        // Отмена пришла, когда файл уже дописан (Finalize/Commit прошли): он целый — не удалять запись пользователя
        TLOG("record: cancelled after the file was finished, file kept");
    } else {
        // недописанный файл не оставлять (сам он отпускается чуть позже закрытия кодировщика)
        for (int i = 0; i < 20 && !DeleteFileW(s->req.path.c_str()) && GetLastError() != ERROR_FILE_NOT_FOUND; ++i) Sleep(25);
        if (!r->cancelled && r->error.empty()) r->error = L"файл не дописан";
    }
    s->running = false;
    TLOG("record: %s, %.2f s, %zu frames captured, %zu dropped", r->ok ? "done" : r->cancelled ? "cancelled" : "failed",
         (double)s->stopRel() / kSecond, framesCaptured, s->droppedFrames);
    if (!r->error.empty()) TLOG("record: error: %s", narrow(r->error).c_str());
}

void recordSession(std::shared_ptr<Session> sp) {
    Session* s = sp.get();
    SetThreadDescription(GetCurrentThread(), L"TahoeShell Screen Recorder");
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    OnExit leave([] { winrt::uninit_apartment(); });
    bool mfStarted = !s->req.gif && SUCCEEDED(MFStartup(MF_VERSION, MFSTARTUP_FULL));
    OnExit cleanupMF([&] { if (mfStarted) MFShutdown(); });
    std::wstring startError;
    bool finalized = false;
    std::vector<std::unique_ptr<AudioSource>> sources;
    std::thread encoder, audio;
    size_t framesCaptured = 0;
    // событие кадра и флаг «монитор пропал» живут дольше захвата: на них ссылаются обработчики WGC
    struct Signal {
        winrt::handle event{CreateEventW(nullptr,FALSE,FALSE,nullptr)};
        std::atomic<bool> closed=false;
    };
    const auto signal=std::make_shared<Signal>();
    if (!signal->event) startError=L"нет события кадра";
    try {
        // звук — до файла: от него зависит, будет ли в MP4 вторая дорожка (файл создаёт поток кодировщика)
        if (!s->req.gif && (s->req.systemAudio || s->req.microphone)) {
            ComPtr<IMMDeviceEnumerator> en;
            if (SUCCEEDED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&en)))) {
                if (s->req.systemAudio)
                    if (auto a = openAudio(en.Get(), eRender, "system audio")) sources.push_back(std::move(a));
                if (s->req.microphone)
                    if (auto a = openAudio(en.Get(), eCapture, "microphone")) sources.push_back(std::move(a));
            }
            if (sources.empty()) TLOG("record: no audio, video only");
        }
        if (!s->req.gif && !mfStarted) startError = L"Media Foundation не запустилась";

        ComPtr<ID3D11Device> d3d;
        ComPtr<ID3D11DeviceContext> ctx;
        ComPtr<IDXGIDevice> dxgi;
        wdx::Direct3D11::IDirect3DDevice device{nullptr};
        if (startError.empty()) {
            HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0,
                                           D3D11_SDK_VERSION, &d3d, nullptr, &ctx);
            if (SUCCEEDED(hr)) hr = d3d.As(&dxgi);
            if (FAILED(hr)) startError = hrText(L"нет устройства D3D для записи", hr);
        }
        if (startError.empty()) {
            winrt::com_ptr<::IInspectable> insp;
            winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), insp.put()));
            if (!insp) throw winrt::hresult_error(E_POINTER);
            device = insp.as<wdx::Direct3D11::IDirect3DDevice>();
            if (!device) throw winrt::hresult_error(E_POINTER);
        }

        // текстура с последним видом области и staging для чтения
        ComPtr<ID3D11Texture2D> latest, staging;
        if (startError.empty()) {
            D3D11_TEXTURE2D_DESC d{};
            d.Width = s->cropW;
            d.Height = s->cropH;
            d.MipLevels = d.ArraySize = 1;
            d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            d.SampleDesc.Count = 1;
            d.Usage = D3D11_USAGE_DEFAULT;
            HRESULT hr = d3d->CreateTexture2D(&d, nullptr, &latest);
            d.Usage = D3D11_USAGE_STAGING;
            d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            if (SUCCEEDED(hr)) hr = d3d->CreateTexture2D(&d, nullptr, &staging);
            if (FAILED(hr)) startError = hrText(L"нет памяти видеокарты для записи", hr);
        }

        wgc::GraphicsCaptureItem item{nullptr};
        wgc::Direct3D11CaptureFramePool pool{nullptr};
        wgc::GraphicsCaptureSession session{nullptr};
        winrt::event_token frameToken{}, closedToken{};
        const auto fmt = wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized;
        if (startError.empty()) {
            try {
                auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
                winrt::check_hresult(interop->CreateForMonitor(s->req.monitor, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item)));
                if (!item) throw winrt::hresult_error(E_POINTER);
                auto size=item.Size();
                if (!recording::validFrame(size.Width,size.Height)) throw winrt::hresult_error(E_INVALIDARG);
                pool=wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(device,fmt,2,size);
                if (!pool) throw winrt::hresult_error(E_POINTER);
                session=pool.CreateCaptureSession(item);
                if (!session) throw winrt::hresult_error(E_POINTER);
            } catch (const winrt::hresult_error& e) {
                startError = hrText(L"захват монитора не запустился", e.code());
            }
        }
        const UINT fpsCap = s->req.gif ? std::clamp<UINT>(s->req.gifFps, 1, 50) : std::clamp<UINT>(s->req.fps, 1, 120);
        const LONGLONG interval = kSecond / fpsCap;
        if (startError.empty()) {
            try { session.IsCursorCaptureEnabled(s->req.cursor); } catch (...) {}
            try { session.IsBorderRequired(false); } catch (...) {}
            // не будить чаще, чем вдвое против нужного (монитор 240 Гц) — Windows 11 24H2 и новее
            try { session.MinUpdateInterval(winrt::Windows::Foundation::TimeSpan{interval / 2}); } catch (...) {}
            frameToken=pool.FrameArrived([signal](auto&&,auto&&) { SetEvent(signal->event.get()); });
            closedToken=item.Closed([signal](auto&&,auto&&) {
                signal->closed=true;
                SetEvent(signal->event.get());
            });
        }

        if (startError.empty()) {
            s->videoDone = false;
            s->audioDone = sources.empty();
            encoder=std::thread([s,withAudio=!sources.empty(),&finalized] {
                try { encoderThread(s,withAudio,&finalized); }
                catch (...) { s->fault(); }
            });
            if (!sources.empty()) audio=std::thread([s,&sources] {
                try { audioThread(s,&sources); }
                catch (...) {
                    s->fault();
                    { std::lock_guard lock(s->m); s->audioDone=true; }
                    s->cv.notify_all();
                }
            });
            try {
                session.StartCapture();
            } catch (const winrt::hresult_error& e) {
                s->fail(hrText(L"захват монитора не запустился", e.code()));
            }
            TLOG("record: started in %lld ms", (now100ns() - s->t0) / 10'000);

            auto poolSize = item.Size();
            const LONG offX = s->req.rect.left - s->req.monitorRect.left, offY = s->req.rect.top - s->req.monitorRect.top;
            bool dirty = false, emittedAny = false;
            auto heartbeat=now100ns();
            LONGLONG latestT = 0, lastEmitT = 0;
            const LONGLONG minGap = interval * 9 / 10;

            auto emitLatest = [&](LONGLONG t) {
                ctx->CopyResource(staging.Get(), latest.Get());
                D3D11_MAPPED_SUBRESOURCE m{};
                HRESULT hr = ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m);
                if (FAILED(hr)) {
                    s->fail(hrText(L"кадр не прочитан с видеокарты", hr));
                    return;
                }
                VideoFrame f;
                f.t = t;
                const UINT rowW = s->req.gif ? s->cropW : s->outW, rows = s->req.gif ? s->cropH : s->outH;
                const size_t rowBytes = (size_t)rowW * 4;
                if (s->req.gif) {
                    f.bgra.resize(rowBytes * rows);
                    for (UINT y = 0; y < rows; ++y) memcpy(f.bgra.data() + y * rowBytes, (const uint8_t*)m.pData + (size_t)y * m.RowPitch, rowBytes);
                } else {
                    BYTE* p = nullptr;
                    hr = MFCreateMemoryBuffer((DWORD)(rowBytes * rows), &f.buffer);
                    if (SUCCEEDED(hr)) hr = f.buffer->Lock(&p, nullptr, nullptr);
                    if (SUCCEEDED(hr)) {
                        for (UINT y = 0; y < rows; ++y) memcpy(p + y * rowBytes, (const uint8_t*)m.pData + (size_t)y * m.RowPitch, rowBytes);
                        hr=f.buffer->Unlock();
                        if (SUCCEEDED(hr)) hr=f.buffer->SetCurrentLength((DWORD)(rowBytes*rows));
                    }
                }
                ctx->Unmap(staging.Get(), 0);
                if (FAILED(hr)) {
                    s->fail(hrText(L"нет памяти для кадра", hr));
                    return;
                }
                pushFrame(s, std::move(f));
                lastEmitT = t;
                emittedAny = true;
                dirty = false;
                ++framesCaptured;
            };

            const HANDLE waits[2] = {s->stopEvent,signal->event.get()};
            for (;;) {
                DWORD timeout = INFINITE;
                if (dirty) {
                    const LONGLONG due = lastEmitT + minGap - s->rel(now100ns());
                    timeout = due <= 0 ? 0 : (DWORD)((due + 9'999) / 10'000);
                }
                const DWORD w=WaitForMultipleObjects(2,waits,FALSE,std::min<DWORD>(timeout,1500));
                const auto tick=now100ns();
                if (tick-heartbeat>6*kSecond || (!emittedAny && tick-s->t0>10*kSecond)) {
                    s->limited=true;
                    s->requestStop(heartbeat);
                    break;
                }
                heartbeat=tick;
                if (w == WAIT_OBJECT_0) break;
                if (w==WAIT_FAILED) {s->fail(L"ошибка ожидания кадра");break;}
                if (signal->closed) {
                    TLOG("record: monitor capture closed, stopping");
                    s->requestStop();
                    break;
                }
                winrt::Windows::Graphics::SizeInt32 contentSize{};
                try {
                    for (int step=0;step<2 && s->running;++step) {
                        auto frame=pool.TryGetNextFrame();
                        if (!frame) break;
                        contentSize = frame.ContentSize();
                        if (contentSize.Width!=poolSize.Width || contentSize.Height!=poolSize.Height) {
                            // After a mode change a fixed crop may show a different window.
                            // Finish the valid part and let the user select again.
                            s->limited=true;
                            s->requestStop();
                            break;
                        }
                        if (!recording::validFrame(contentSize.Width,contentSize.Height)) throw winrt::hresult_error(E_INVALIDARG);
                        auto surface=frame.Surface();
                        if (!surface) throw winrt::hresult_error(E_POINTER);
                        auto access = surface.as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
                        ComPtr<ID3D11Texture2D> tex;
                        if (access && SUCCEEDED(access->GetInterface(IID_PPV_ARGS(&tex))) && tex) {
                            // область в координатах монитора, обрезанная по тому, что в кадре есть
                            D3D11_TEXTURE2D_DESC desc{};
                            tex->GetDesc(&desc);
                            if (desc.Width<UINT(contentSize.Width) || desc.Height<UINT(contentSize.Height) ||
                                offX<0 || offY<0 || UINT(offX)+s->cropW>UINT(contentSize.Width) ||
                                UINT(offY)+s->cropH>UINT(contentSize.Height)) continue;
                            const LONG cw=contentSize.Width, ch=contentSize.Height;
                            D3D11_BOX box{};
                            box.left = (UINT)std::clamp<LONG>(offX, 0, cw);
                            box.top = (UINT)std::clamp<LONG>(offY, 0, ch);
                            box.right = (UINT)std::clamp<LONG>(offX + (LONG)s->cropW, 0, cw);
                            box.bottom = (UINT)std::clamp<LONG>(offY + (LONG)s->cropH, 0, ch);
                            box.back = 1;
                            if (box.right > box.left && box.bottom > box.top)
                                ctx->CopySubresourceRegion(latest.Get(), 0, box.left - (UINT)offX, box.top - (UINT)offY, 0, tex.Get(), 0, &box);
                        }
                        if (!tex) throw winrt::hresult_error(E_POINTER);
                        latestT = s->rel(frame.SystemRelativeTime().count());
                        dirty = true;
                        frame.Close();
                    }
                } catch (const winrt::hresult_error& e) {
                    s->fail(hrText(L"захват монитора прервался", e.code()));
                    break;
                }
                if (dirty && (!emittedAny || s->rel(now100ns()) >= lastEmitT + minGap))
                    emitLatest(emittedAny ? std::max(latestT, lastEmitT + 10'000) : 0);
                if (s->failed) break;
            }
            // последний вид области — тоже в файл (изменение могло прийти между кадрами по fps)
            if (dirty && !s->failed && !s->cancelled) {
                const LONGLONG end = s->stopRel();
                if (!emittedAny) emitLatest(0);
                else if (end > lastEmitT + 10'000) emitLatest(std::clamp(latestT, lastEmitT + 10'000, end - 1));
            }
            try {
                pool.FrameArrived(frameToken);
                item.Closed(closedToken);
                session.Close();
                pool.Close();
            } catch (...) {
            }
            {
                std::lock_guard lock(s->m);
                s->videoDone = true;
            }
            s->cv.notify_all();
            s->requestStop(); // поток звука ждёт того же события
            if (audio.joinable()) audio.join();
            if (encoder.joinable()) encoder.join();
        }
        session = nullptr;
        pool = nullptr;
        item = nullptr;
        if (device) device.Close();
    } catch (...) {
        HRESULT hr=E_FAIL;
        try { throw; } catch (const winrt::hresult_error& e) { hr=e.code(); } catch (...) {}
        s->fault();
        if (audio.joinable()) audio.join();
        {
            std::lock_guard lock(s->m);
            s->videoDone = s->audioDone = true;
        }
        s->cv.notify_all();
        if (encoder.joinable()) encoder.join();
        if (startError.empty()) startError=hrText(L"запись прервана",hr);
    }
    sources.clear();
    if (mfStarted) { MFShutdown(); mfStarted=false; }
    publishRecording(s,finalized,startError,framesCaptured);
}

void recordThread(std::shared_ptr<Session> s) noexcept {
    try { recordSession(s); }
    catch (...) { s->fault(); }
    s->running=false;
    s->finished=true;
    if (auto wnd=s->notify.load()) PostMessageW(wnd,WM_APP_RECORD_DONE,0,0);
}

} // namespace

struct ScreenRecorder::Impl {
    mutable std::mutex m;
    std::shared_ptr<Session> current;
    std::vector<std::pair<std::shared_ptr<Session>, std::thread>> threads;

    void reap(bool all) { // each recording owns all of its resources
        for (auto it = threads.begin(); it != threads.end();) {
            if (all || it->first->finished) {
                if (it->second.joinable()) {
                    it->first->notify=nullptr;
                    if (it->first->finished) it->second.join();
                    else it->second.detach(); // hung driver at process exit, no UI references
                }
                it = threads.erase(it);
            } else {
                ++it;
            }
        }
    }
};

ScreenRecorder::ScreenRecorder() : impl_(std::make_unique<Impl>()) {}

ScreenRecorder::~ScreenRecorder() {
    // App already gave the writer up to four seconds. A stuck driver must
    // not keep the shell alive indefinitely. No cancellation of valid output.
    finish(250);
    std::lock_guard lock(impl_->m);
    impl_->reap(true);
}

bool ScreenRecorder::start(const RecordRequest& req, HWND notify, std::wstring* error) {
    auto fail = [&](const wchar_t* what) {
        if (error) *error = what;
        TLOG("record: not started: %s", narrow(what).c_str());
        return false;
    };
    std::lock_guard lock(impl_->m);
    impl_->reap(false);
    if (impl_->current) return fail(L"предыдущая запись ещё сохраняется");
    if (req.path.empty()) return fail(L"не задан файл записи");
    if (GetFileAttributesW(req.path.c_str())!=INVALID_FILE_ATTRIBUTES) return fail(L"файл уже существует");
    if (!req.monitor) return fail(L"не задан монитор");
    RECT r{};
    if (!IntersectRect(&r, &req.rect, &req.monitorRect)) return fail(L"область записи вне монитора");

    auto s = std::make_shared<Session>();
    s->result=std::make_unique<RecordResult>();
    s->req = req;
    s->req.rect = r;
    s->notify = notify;
    s->cropW = (UINT)(r.right - r.left);
    s->cropH = (UINT)(r.bottom - r.top);
    if (!recording::validFrame(LONG(s->cropW),LONG(s->cropH))) return fail(L"область записи слишком большая");
    if (req.gif) {
        const UINT maxW = std::max<UINT>(req.gifMaxWidth, 16);
        s->outW = std::min(s->cropW, maxW);
        s->outH = s->outW == s->cropW ? s->cropH : std::max<UINT>(1, (UINT)std::lround((double)s->cropH * s->outW / s->cropW));
        if (s->cropW > 65535 || s->cropH > 65535) return fail(L"область слишком большая для GIF");
    } else {
        // H.264 — только чётные размеры: лишний столбец или строка справа и снизу не попадают
        s->outW = s->cropW & ~1u;
        s->outH = s->cropH & ~1u;
        if (s->outW < 16 || s->outH < 16) return fail(L"область записи слишком мала");
    }
    if (!s->stopEvent) return fail(L"нет события для записи");
    s->destination=req.path;
    s->req.path=req.path+L"."+std::to_wstring(GetCurrentProcessId())+L"."+std::to_wstring(GetTickCount64())+
                (req.gif?L".part.gif":L".part.mp4");
    HANDLE file=CreateFileW(s->req.path.c_str(),GENERIC_WRITE,0,nullptr,CREATE_NEW,FILE_ATTRIBUTE_NORMAL,nullptr);
    if (file==INVALID_HANDLE_VALUE) return fail(L"невозможно создать файл записи");
    CloseHandle(file);
    s->t0=now100ns();
    try {
        impl_->threads.reserve(impl_->threads.size()+1);
        std::thread t(recordThread,s);
        impl_->threads.emplace_back(s, std::move(t));
    } catch (...) {
        DeleteFileW(s->req.path.c_str());
        return fail(L"не запустить поток записи");
    }
    impl_->current = s;
    TLOG("record: start %s %ldx%ld at %ld,%ld", req.gif ? "gif" : "mp4", r.right - r.left, r.bottom - r.top, r.left, r.top);
    return true;
}

void ScreenRecorder::stop() {
    std::lock_guard lock(impl_->m);
    if (impl_->current) impl_->current->requestStop();
}

void ScreenRecorder::cancel() {
    std::lock_guard lock(impl_->m);
    if (auto& s = impl_->current; s && !s->finished) {
        s->cancelled = true;
        s->requestStop();
        s->cv.notify_all();
    }
}

void ScreenRecorder::finish(DWORD timeoutMs) {
    stop();
    const ULONGLONG until = GetTickCount64() + timeoutMs;
    while (GetTickCount64() < until) {
        {
            std::lock_guard lock(impl_->m);
            if (!impl_->current || impl_->current->finished) return;
        }
        Sleep(20);
    }
}

std::unique_ptr<RecordResult> ScreenRecorder::takeResult() {
    std::lock_guard lock(impl_->m);
    if (!impl_->current || !impl_->current->finished) return {};
    auto result=std::move(impl_->current->result);
    impl_->reap(false);
    impl_->current.reset();
    return result;
}

bool ScreenRecorder::busy() const {
    std::lock_guard lock(impl_->m);
    return impl_->current && !impl_->current->finished;
}

bool ScreenRecorder::running() const {
    std::lock_guard lock(impl_->m);
    return impl_->current && impl_->current->running;
}

double ScreenRecorder::elapsed() const {
    std::lock_guard lock(impl_->m);
    const auto& s = impl_->current;
    if (!s || !s->running) return 0;
    return (double)s->rel(now100ns()) / kSecond;
}

} // namespace tahoe
