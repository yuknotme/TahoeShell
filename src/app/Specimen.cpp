// Образец дизайн-системы для сравнения с эталоном Apple:
//   TahoeShell.exe --specimen job.json
// Рисует текст, символы SF и фигуры по описанию из JSON в заданном масштабе (px на pt) —
// на сплошном фоне или поверх кусочка эталонного скриншота — и сохраняет PNG.
// Окна не создаются, панель задач не трогается.
//
// job.json:
// { "out": "a.png", "scale": 1.85, "width": 300, "height": 80,          // размеры в pt
//   "image": "ref.png", "crop": [x, y, w, h],                           // необязательно, px эталона
//   "background": [r, g, b, a], "dark": false,
//   "items": [
//     {"text": "Wi-Fi", "size": 13, "weight": "bold", "x": 10, "baseline": 20, "color": [1,1,1,1]},
//     {"style": "body", "text": "…", "x": 10, "baseline": 40},
//     {"symbol": "wifi", "size": 17, "weight": "semibold", "cx": 30, "cy": 30},
//     {"rect": [x, y, w, h], "radius": 8, "color": [..]} ] }

#include "core/Config.h"
#include "core/Json.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "design/Design.h"
#include "render/Device.h"

namespace tahoe {

namespace {

D2D1_COLOR_F colorOf(const Json& j, D2D1_COLOR_F def) {
    if (!j.isArray() || j.size() < 3) return def;
    return D2D1::ColorF((float)j[0].num(), (float)j[1].num(), (float)j[2].num(), j.size() > 3 ? (float)j[3].num() : 1.0f);
}

DWRITE_FONT_WEIGHT weightOf(const Json& j, DWRITE_FONT_WEIGHT def) {
    if (j.isNumber()) return (DWRITE_FONT_WEIGHT)(int)j.num();
    static const std::pair<const char*, int> names[] = {{"ultralight", 100}, {"thin", 200}, {"light", 300}, {"regular", 400},
                                                       {"medium", 500},     {"semibold", 600}, {"bold", 700}, {"heavy", 800},
                                                       {"black", 900}};
    for (auto& [n, w] : names)
        if (j.str() == n) return (DWRITE_FONT_WEIGHT)w;
    return def;
}

bool styleOf(const std::string& s, TextStyle& out) {
    static const char* names[11] = {"largeTitle", "title1",      "title2",   "title3",   "headline", "body",
                                    "callout",    "subheadline", "footnote", "caption1", "caption2"};
    for (int i = 0; i < 11; ++i)
        if (s == names[i]) {
            out = (TextStyle)i;
            return true;
        }
    return false;
}

ComPtr<ID2D1Bitmap1> loadImage(Device& dev, const std::wstring& path) {
    ComPtr<ID2D1Bitmap1> bmp;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    if (!dev.wic || FAILED(dev.wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec)) ||
        FAILED(dec->GetFrame(0, &frame)) || FAILED(dev.wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                WICBitmapPaletteTypeMedianCut)))
        return bmp;
    dev.d2d->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &bmp);
    return bmp;
}

bool savePng(Device& dev, ID2D1Bitmap1* target, UINT w, UINT h, const std::wstring& path) {
    D2D1_BITMAP_PROPERTIES1 cpu = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                                          D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ComPtr<ID2D1Bitmap1> read;
    if (FAILED(dev.d2d->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, &cpu, &read))) return false;
    read->CopyFromBitmap(nullptr, target, nullptr);
    D2D1_MAPPED_RECT m{};
    if (FAILED(read->Map(D2D1_MAP_OPTIONS_READ, &m))) return false;
    ComPtr<IWICStream> stream;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> frame;
    bool ok = SUCCEEDED(dev.wic->CreateStream(&stream)) && SUCCEEDED(stream->InitializeFromFilename(path.c_str(), GENERIC_WRITE)) &&
              SUCCEEDED(dev.wic->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) &&
              SUCCEEDED(enc->Initialize(stream.Get(), WICBitmapEncoderNoCache)) &&
              SUCCEEDED(enc->CreateNewFrame(&frame, nullptr)) && SUCCEEDED(frame->Initialize(nullptr));
    if (ok) {
        WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppPBGRA;
        frame->SetSize(w, h);
        frame->SetPixelFormat(&fmt);
        ok = SUCCEEDED(frame->WritePixels(h, m.pitch, m.pitch * h, m.bits)) && SUCCEEDED(frame->Commit()) &&
             SUCCEEDED(enc->Commit());
    }
    read->Unmap();
    return ok;
}

} // namespace

int runSpecimen(const std::wstring& configDir, const std::wstring& jobPath) {
    logInit(appDataDir() + L"\\specimen-log.txt");
    Config cfg;
    cfg.load(configDir);
    Device dev;
    if (!dev.create()) return 2;
    design().init(&dev, &cfg);

    bool ok = false;
    std::string text = readFileUtf8(jobPath, &ok);
    std::string err;
    Json job = ok ? Json::parse(text, &err) : Json();
    if (!job.isObject()) {
        fwprintf(stderr, L"specimen: cannot read %s\n", jobPath.c_str());
        return 3;
    }
    if (job["gamma"].isNumber() || job["enhancedContrast"].isNumber())
        design().setRendering((float)job["gamma"].num(cfg.theme().typography.gamma),
                              (float)job["enhancedContrast"].num(cfg.theme().typography.enhancedContrast));
    const float s = (float)job["scale"].num(1.0);
    UINT W = (UINT)std::ceil(job["width"].num(300) * s), H = (UINT)std::ceil(job["height"].num(100) * s);
    if (job["crop"].size() == 4) { // размер — ровно кусок эталона, чтобы сравнение шло пиксель в пиксель
        W = (UINT)job["crop"][2].num();
        H = (UINT)job["crop"][3].num();
    }
    auto* d2d = dev.d2d.Get();

    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
                                                            D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ComPtr<ID2D1Bitmap1> target;
    if (FAILED(d2d->CreateBitmap(D2D1::SizeU(W, H), nullptr, 0, &props, &target))) return 4;
    ComPtr<ID2D1SolidColorBrush> brush;
    d2d->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), &brush);

    d2d->SetTarget(target.Get());
    d2d->BeginDraw();
    d2d->Clear(colorOf(job["background"], D2D1::ColorF(1, 1, 1, 1)));
    if (job["image"].isString()) {
        std::wstring img = widen(job["image"].str());
        if (img.size() > 1 && img[1] != L':') img = jobPath.substr(0, jobPath.find_last_of(L"\\/") + 1) + img;
        if (auto bmp = loadImage(dev, img)) {
            D2D1_SIZE_F sz = bmp->GetSize();
            D2D1_RECT_F src{0, 0, sz.width, sz.height};
            const Json& c = job["crop"];
            if (c.size() == 4)
                src = D2D1::RectF((float)c[0].num(), (float)c[1].num(), (float)(c[0].num() + c[2].num()), (float)(c[1].num() + c[3].num()));
            d2d->DrawBitmap(bmp.Get(), D2D1::RectF(0, 0, src.right - src.left, src.bottom - src.top), 1.0f,
                            D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, &src);
        }
    }
    const bool dark = job["dark"].boolean(false);
    const D2D1_COLOR_F defColor = dark ? D2D1::ColorF(1, 1, 1, 0.85f) : D2D1::ColorF(0, 0, 0, 0.85f);
    for (auto& it : job["items"].items()) {
        brush->SetColor(colorOf(it["color"], defColor));
        if (it["rect"].size() == 4) {
            const Json& r = it["rect"];
            D2D1_RECT_F rc = D2D1::RectF((float)r[0].num() * s, (float)r[1].num() * s, (float)(r[0].num() + r[2].num()) * s,
                                         (float)(r[1].num() + r[3].num()) * s);
            float rad = (float)it["radius"].num(0) * s;
            d2d->FillRoundedRectangle(D2D1::RoundedRect(rc, rad, rad), brush.Get());
        } else if (it["symbol"].isString()) {
            design().drawSymbol(d2d, it["symbol"].str(), D2D1::Point2F((float)it["cx"].num() * s, (float)it["cy"].num() * s),
                                (float)it["size"].num(13) * s, brush.Get(), weightOf(it["weight"], DWRITE_FONT_WEIGHT_REGULAR));
        } else if (it["text"].isString()) {
            TextStyle st;
            Font f = styleOf(it["style"].str(""), st)
                         ? (it["weight"].isNull() ? design().font(st, s) : design().font(st, s, weightOf(it["weight"], DWRITE_FONT_WEIGHT_REGULAR)))
                         : design().font((float)it["size"].num(13), s, weightOf(it["weight"], DWRITE_FONT_WEIGHT_REGULAR));
            if (it["family"].isString()) { // проверка другого семейства шрифта
                ComPtr<IDWriteTextFormat> fmt;
                dev.dwrite->CreateTextFormat(widen(it["family"].str()).c_str(), nullptr, weightOf(it["weight"], DWRITE_FONT_WEIGHT_REGULAR),
                                             DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, f.size, L"ru-ru", &fmt);
                if (fmt) f.format = fmt;
            }
            if (it["tracking"].isNumber()) f.tracking = (float)it["tracking"].num() * s;
            std::wstring str = widen(it["text"].str());
            float box = f.size * 3;
            auto lay = design().layout(f, str, 100000, box);
            if (!lay) continue;
            DWRITE_LINE_METRICS lm{};
            UINT32 lines = 0;
            lay->GetLineMetrics(&lm, 1, &lines);
            DWRITE_TEXT_METRICS tm{};
            lay->GetMetrics(&tm);
            // Позиция по базовой линии: верх строки внутри рамки + baseline строки
            float baseline = tm.top + lm.baseline;
            d2d->DrawTextLayout(D2D1::Point2F((float)it["x"].num() * s, (float)it["baseline"].num() * s - baseline), lay.Get(),
                                brush.Get());
        }
    }
    HRESULT hr = d2d->EndDraw();
    d2d->SetTarget(nullptr);
    std::wstring out = widen(job["out"].str("specimen.png"));
    if (out.size() > 1 && out[1] != L':') out = jobPath.substr(0, jobPath.find_last_of(L"\\/") + 1) + out;
    bool saved = SUCCEEDED(hr) && savePng(dev, target.Get(), W, H, out);
    return saved ? 0 : 5;
}

} // namespace tahoe
