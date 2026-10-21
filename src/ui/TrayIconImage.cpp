#include "ui/TrayIconImage.h"

namespace tahoe {

ComPtr<ID2D1Bitmap> makeTrayIconBitmap(Device& dev, HICON icon, TrayIconStyle style, float detail) {
    ComPtr<ID2D1Bitmap> bmp;
    auto* wic = dev.wic.Get();
    ComPtr<IWICBitmap> wb;
    ComPtr<IWICFormatConverter> conv;
    if (!icon || !wic || FAILED(wic->CreateBitmapFromHICON(icon, &wb)) || FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(wb.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return bmp;
    if (style == TrayIconStyle::Color) {
        dev.d2d->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &bmp);
        return bmp;
    }
    // Цветной значок Windows превращаем в маску: непрозрачность × яркость (для белого текста светлые детали ярче,
    // для чёрного — наоборот), чтобы рисунок внутри значка не пропадал
    UINT w = 0, h = 0;
    conv->GetSize(&w, &h);
    std::vector<uint8_t> px((size_t)w * h * 4);
    conv->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data());
    for (size_t i = 0; i < px.size(); i += 4) {
        float a = px[i + 3] / 255.0f;
        float lum = a > 0 ? (0.0722f * px[i] + 0.7152f * px[i + 1] + 0.2126f * px[i + 2]) / (255.0f * a) : 0;
        lum = std::clamp(lum, 0.0f, 1.0f);
        float k = style == TrayIconStyle::MonoLight ? (1 - detail) + detail * lum : (1 - detail) + detail * (1 - lum);
        uint8_t m = (uint8_t)std::lround(255.0f * a * k);
        px[i] = px[i + 1] = px[i + 2] = px[i + 3] = m; // белый, премультиплицированный
    }
    dev.d2d->CreateBitmap(D2D1::SizeU(w, h), px.data(), w * 4,
                          D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &bmp);
    return bmp;
}

bool trayIconIsMonochrome(Device& dev, HICON icon) {
    auto* wic = dev.wic.Get();
    ComPtr<IWICBitmap> wb;
    ComPtr<IWICFormatConverter> conv;
    if (!icon || !wic || FAILED(wic->CreateBitmapFromHICON(icon, &wb)) || FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(wb.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return false;
    UINT w = 0, h = 0;
    conv->GetSize(&w, &h);
    std::vector<uint8_t> px((size_t)w * h * 4);
    conv->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data());
    size_t opaque = 0, coloured = 0;
    for (size_t i = 0; i < px.size(); i += 4) {
        if (px[i + 3] < 128) continue;
        ++opaque;
        const float a = px[i + 3] / 255.0f;
        const float r = px[i + 2] / a, g = px[i + 1] / a, b = px[i] / a;
        const float mx = std::max(r, std::max(g, b)), mn = std::min(r, std::min(g, b));
        if (mx > 40 && (mx - mn) / mx > 0.25f) ++coloured; // заметная насыщенность — цветной пиксель
    }
    return opaque > 0 && coloured * 20 < opaque; // цветных меньше 5 % (кромки сглаживания)
}

} // namespace tahoe
