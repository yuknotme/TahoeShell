// Кадры из видео для покадрового разбора анимаций macOS (эталоны — записи экрана Apple):
//   TahoeShell.exe --video-frames <видео.mp4> <папка> <начало, с> <конец, с> [шаг, кадров] [x y w h]
// Декодирует встроенным Media Foundation (без сторонних программ) и сохраняет PNG:
// <папка>\f_<номер кадра>_<время мс>.png. Необязательный прямоугольник — вырезать кусок кадра.

#include "core/Log.h"
#include "core/Paths.h"

#include <mfapi.h>
#include <mfidl.h>
#include <mfreadwrite.h>

namespace tahoe {

namespace {

bool savePngBgra(IWICImagingFactory* wic, const uint8_t* px, UINT w, UINT h, UINT stride, const std::wstring& path) {
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    if (FAILED(wic->CreateStream(&stream)) || FAILED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) ||
        FAILED(wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) || FAILED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) ||
        FAILED(enc->CreateNewFrame(&frame, nullptr)) || FAILED(frame->Initialize(nullptr)))
        return false;
    // PNG умеет 24 бита BGR: кодировщик подменяет 32bppBGR на него — передаём ровно 3 байта на пиксель
    WICPixelFormatGUID fmt = GUID_WICPixelFormat24bppBGR;
    frame->SetSize(w, h);
    frame->SetPixelFormat(&fmt);
    if (fmt != GUID_WICPixelFormat24bppBGR) return false;
    std::vector<uint8_t> rgb((size_t)w * h * 3);
    for (UINT y = 0; y < h; ++y) {
        const uint8_t* src = px + (size_t)y * stride;
        uint8_t* dst = rgb.data() + (size_t)y * w * 3;
        for (UINT x = 0; x < w; ++x) {
            dst[x * 3] = src[x * 4];
            dst[x * 3 + 1] = src[x * 4 + 1];
            dst[x * 3 + 2] = src[x * 4 + 2];
        }
    }
    bool ok = SUCCEEDED(frame->WritePixels(h, w * 3, (UINT)rgb.size(), rgb.data())) && SUCCEEDED(frame->Commit()) &&
              SUCCEEDED(enc->Commit());
    return ok;
}

} // namespace

int runVideoFrames(const std::vector<std::wstring>& args) {
    if (args.size() < 4) {
        fwprintf(stderr, L"usage: --video-frames <video> <outdir> <start s> <end s> [step] [x y w h]\n");
        return 2;
    }
    const std::wstring video = args[0], outDir = args[1];
    const double start = _wtof(args[2].c_str()), end = _wtof(args[3].c_str());
    const int step = args.size() > 4 ? std::max(1, _wtoi(args[4].c_str())) : 1;
    RECT crop{};
    if (args.size() > 8) crop = RECT{_wtoi(args[5].c_str()), _wtoi(args[6].c_str()), _wtoi(args[5].c_str()) + _wtoi(args[7].c_str()),
                                     _wtoi(args[6].c_str()) + _wtoi(args[8].c_str())};
    CreateDirectoryW(outDir.c_str(), nullptr);
    if (FAILED(MFStartup(MF_VERSION))) return 3;
    ComPtr<IWICImagingFactory> wic;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));

    ComPtr<IMFAttributes> attrs;
    MFCreateAttributes(&attrs, 2);
    // Декодер + перевод в RGB32 «расширенным» обработчиком: простой (ENABLE_VIDEO_PROCESSING) теряет цвет
    attrs->SetUINT32(MF_SOURCE_READER_ENABLE_ADVANCED_VIDEO_PROCESSING, TRUE);
    ComPtr<IMFSourceReader> reader;
    if (FAILED(MFCreateSourceReaderFromURL(video.c_str(), attrs.Get(), &reader))) {
        fwprintf(stderr, L"cannot open %s\n", video.c_str());
        MFShutdown();
        return 4;
    }
    reader->SetStreamSelection((DWORD)MF_SOURCE_READER_ALL_STREAMS, FALSE);
    reader->SetStreamSelection((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, TRUE);
    ComPtr<IMFMediaType> want;
    MFCreateMediaType(&want);
    want->SetGUID(MF_MT_MAJOR_TYPE, MFMediaType_Video);
    want->SetGUID(MF_MT_SUBTYPE, MFVideoFormat_RGB32);
    if (FAILED(reader->SetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, nullptr, want.Get()))) {
        MFShutdown();
        return 5;
    }
    ComPtr<IMFMediaType> got;
    reader->GetCurrentMediaType((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, &got);
    UINT32 W = 0, H = 0;
    MFGetAttributeSize(got.Get(), MF_MT_FRAME_SIZE, &W, &H);
    LONG stride = (LONG)MFGetAttributeUINT32(got.Get(), MF_MT_DEFAULT_STRIDE, W * 4);

    PROPVARIANT pos;
    PropVariantInit(&pos);
    pos.vt = VT_I8;
    pos.hVal.QuadPart = (LONGLONG)(start * 1e7);
    reader->SetCurrentPosition(GUID_NULL, pos);

    int index = 0, saved = 0;
    for (;;) {
        DWORD flags = 0;
        LONGLONG ts = 0;
        ComPtr<IMFSample> sample;
        if (FAILED(reader->ReadSample((DWORD)MF_SOURCE_READER_FIRST_VIDEO_STREAM, 0, nullptr, &flags, &ts, &sample))) break;
        if (flags & MF_SOURCE_READERF_ENDOFSTREAM) break;
        if (!sample) continue;
        const double t = ts / 1e7;
        if (t < start - 0.001) continue; // после перехода декодер начинает с ключевого кадра раньше нужного
        if (t > end) break;
        if (index++ % step) continue;
        ComPtr<IMFMediaBuffer> buf;
        if (FAILED(sample->ConvertToContiguousBuffer(&buf))) continue;
        BYTE* data = nullptr;
        DWORD len = 0;
        if (FAILED(buf->Lock(&data, nullptr, &len))) continue;
        const uint8_t* px = data;
        UINT w = W, h = H;
        LONG s = std::abs(stride);
        if (stride < 0) px = data + (H - 1) * s; // снизу вверх — у RGB32 из MF так бывает редко
        if (crop.right > crop.left) {
            px += crop.top * s + crop.left * 4;
            w = (UINT)(crop.right - crop.left);
            h = (UINT)(crop.bottom - crop.top);
        }
        wchar_t name[64];
        swprintf_s(name, L"\\f_%05d_%07lld.png", index - 1, (long long)std::llround(t * 1000));
        if (savePngBgra(wic.Get(), px, w, h, (UINT)s, outDir + name)) ++saved;
        buf->Unlock();
    }
    MFShutdown();
    wprintf(L"frames: %d saved (%ux%u)\n", saved, W, H);
    return saved > 0 ? 0 : 6;
}

} // namespace tahoe
