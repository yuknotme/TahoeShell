#include "render/AppleIconDraw.h"

#include <algorithm>
#include <cmath>

namespace tahoe {

ID2D1Bitmap* PngCache::get(ID2D1DeviceContext* dc, IWICImagingFactory* wic, const std::wstring& path) {
    auto it = map_.find(path);
    if (it != map_.end()) return it->second.Get();
    // Маленькие PNG (16…256 px) читаются сразу, без фонового потока; цвета — sRGB, как у всего окна
    ComPtr<ID2D1Bitmap> bmp;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    if (wic && SUCCEEDED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec)) &&
        SUCCEEDED(dec->GetFrame(0, &frame)) && SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        dc->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &bmp);
    map_[path] = bmp;
    return bmp.Get();
}

bool drawAppleIcon(ID2D1DeviceContext* dc, PngCache& cache, IWICImagingFactory* wic, const std::wstring& spec, appleicons::Style style, RectF r,
                   float alpha) {
    if (spec.empty()) return false;
    float canvas = 0;
    const std::wstring path = appleicons::icon(spec, style, (int)std::lround(std::max(r.w, r.h)), &canvas);
    ID2D1Bitmap* bmp = path.empty() ? nullptr : cache.get(dc, wic, path);
    if (!bmp) return false;
    float x = r.cx() - canvas * 0.5f, y = r.cy() - canvas * 0.5f;
    if (std::fabs(canvas - (float)bmp->GetPixelSize().width) < 0.01f) x = std::round(x), y = std::round(y);
    dc->DrawBitmap(bmp, D2D1::RectF(x, y, x + canvas, y + canvas), alpha, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);
    return true;
}

} // namespace tahoe
