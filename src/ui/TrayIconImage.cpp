#include "ui/TrayIconImage.h"

namespace tahoe {

namespace {

bool readPixels(Device& dev, HICON icon, UINT& w, UINT& h, std::vector<uint8_t>& px, ComPtr<IWICFormatConverter>* keep = nullptr) {
    auto* wic = dev.wic.Get();
    ComPtr<IWICBitmap> wb;
    ComPtr<IWICFormatConverter> conv;
    if (!icon || !wic || FAILED(wic->CreateBitmapFromHICON(icon, &wb)) || FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(wb.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return false;
    if (keep) *keep = conv;
    conv->GetSize(&w, &h);
    px.resize((size_t)w * h * 4);
    return SUCCEEDED(conv->CopyPixels(nullptr, w * 4, (UINT)px.size(), px.data()));
}

// Насыщенность пикселя (премультиплицированный BGRA) 0..1; тёмные (ярче 40 нет) — бесцветные
float saturation(const uint8_t* p) {
    const float a = p[3] / 255.0f;
    if (a <= 0) return 0;
    const float r = p[2] / a, g = p[1] / a, b = p[0] / a;
    const float mx = std::max(r, std::max(g, b)), mn = std::min(r, std::min(g, b));
    return mx > 40 ? (mx - mn) / mx : 0;
}

// Доля «цветного» у пикселя — плавно, чтобы край цветной метки не рвался между слоями
float colourWeight(const uint8_t* p) {
    const float s = saturation(p);
    const float t = std::clamp((s - 0.15f) / 0.2f, 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}

} // namespace

ComPtr<ID2D1Bitmap> makeTrayIconBitmap(Device& dev, HICON icon, TrayIconStyle style, float detail) {
    ComPtr<ID2D1Bitmap> bmp;
    UINT w = 0, h = 0;
    std::vector<uint8_t> px;
    ComPtr<IWICFormatConverter> conv;
    if (!readPixels(dev, icon, w, h, px, &conv)) return bmp;
    if (style == TrayIconStyle::Color) {
        dev.d2d->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &bmp);
        return bmp;
    }
    const bool light = style == TrayIconStyle::MonoLight || style == TrayIconStyle::TemplateLight;
    const bool partial = style == TrayIconStyle::TemplateLight || style == TrayIconStyle::TemplateDark;
    for (size_t i = 0; i < px.size(); i += 4) {
        if (style == TrayIconStyle::ColorPart) {
            // Только цветное — как есть (премультиплицированное: все каналы на долю цветного)
            const float k = colourWeight(&px[i]);
            for (int c = 0; c < 4; ++c) px[i + c] = (uint8_t)std::lround(px[i + c] * k);
            continue;
        }
        // Цветной значок Windows превращаем в маску: непрозрачность × яркость (для белого текста светлые детали ярче,
        // для чёрного — наоборот), чтобы рисунок внутри значка не пропадал
        float a = px[i + 3] / 255.0f;
        if (partial) a *= 1 - colourWeight(&px[i]);
        float lum = px[i + 3] > 0 ? (0.0722f * px[i] + 0.7152f * px[i + 1] + 0.2126f * px[i + 2]) / (px[i + 3]) : 0;
        lum = std::clamp(lum, 0.0f, 1.0f);
        float k = light ? (1 - detail) + detail * lum : (1 - detail) + detail * (1 - lum);
        uint8_t m = (uint8_t)std::lround(255.0f * a * k);
        px[i] = px[i + 1] = px[i + 2] = px[i + 3] = m; // белый, премультиплицированный
    }
    dev.d2d->CreateBitmap(D2D1::SizeU(w, h), px.data(), w * 4,
                          D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &bmp);
    return bmp;
}

TrayIconKind trayIconKind(Device& dev, HICON icon) {
    UINT w = 0, h = 0;
    std::vector<uint8_t> px;
    if (!readPixels(dev, icon, w, h, px)) return TrayIconKind::Color;
    size_t opaque = 0, coloured = 0;
    for (size_t i = 0; i < px.size(); i += 4) {
        if (px[i + 3] < 128) continue;
        ++opaque;
        if (saturation(&px[i]) > 0.25f) ++coloured; // заметная насыщенность — цветной пиксель
    }
    if (!opaque) return TrayIconKind::Color;
    if (coloured * 20 < opaque) return TrayIconKind::Mono; // цветных меньше 5 % (кромки сглаживания)
    // Бесцветного — не меньше 60 %: рисунок-«шаблон» с цветной меткой
    if ((opaque - coloured) * 10 >= opaque * 6) return TrayIconKind::Mixed;
    return TrayIconKind::Color;
}

} // namespace tahoe
