#include "render/IconTile.h"
#include "render/Draw2D.h"
#include "platform/AppleIcons.h"

namespace tahoe {

bool isFullBleed(const IconImage& img) {
    int minX = img.width, minY = img.height, maxX = -1, maxY = -1;
    for (int y = 0; y < img.height; ++y)
        for (int x = 0; x < img.width; ++x)
            if (img.pixels[((size_t)y * img.width + x) * 4 + 3] > 200) {
                minX = std::min(minX, x); maxX = std::max(maxX, x);
                minY = std::min(minY, y); maxY = std::max(maxY, y);
            }
    if (maxX < 0) return false;
    int bw = maxX - minX + 1, bh = maxY - minY + 1;
    if (bw < img.width * 0.8 || bh < img.height * 0.8) return false;
    size_t filled = 0;
    for (int y = minY; y <= maxY; ++y)
        for (int x = minX; x <= maxX; ++x)
            if (img.pixels[((size_t)y * img.width + x) * 4 + 3] > 200) ++filled;
    return (double)filled / ((double)bw * bh) >= 0.86;
}

D2D1_RECT_F opaqueBounds(const IconImage& img) {
    int minX = img.width, minY = img.height, maxX = -1, maxY = -1;
    for (int y = 0; y < img.height; ++y)
        for (int x = 0; x < img.width; ++x)
            if (img.pixels[((size_t)y * img.width + x) * 4 + 3] > 24) {
                minX = std::min(minX, x); maxX = std::max(maxX, x);
                minY = std::min(minY, y); maxY = std::max(maxY, y);
            }
    if (maxX < 0) return D2D1::RectF(0, 0, (float)img.width, (float)img.height);
    return D2D1::RectF((float)minX, (float)minY, (float)maxX + 1, (float)maxY + 1);
}

bool darkIconPlate(const Config& cfg) {
    const appleicons::Style style = appleicons::styleFrom(cfg.theme().iconAppearance, cfg.isDark());
    return style == appleicons::Style::Dark || style == appleicons::Style::ClearDark || style == appleicons::Style::TintedDark;
}

IconTileKind windowsIconKind(const Config& cfg) {
    switch (cfg.theme().dock.iconStyle) {
    case IconStyle::Plate: return IconTileKind::Plate;
    case IconStyle::Original: return IconTileKind::Original;
    default: return IconTileKind::Auto;
    }
}

ComPtr<ID2D1Bitmap1> renderIconTile(Device& dev, const Config& cfg, const IconImage& img, IconTileKind kind, float N) {
    const auto& t = cfg.theme().dock;
    auto* d2d = dev.d2d.Get();
    auto* factory = dev.d2dFactory.Get();
    if (N < 2) return nullptr;
    const auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ComPtr<ID2D1Bitmap1> tile, content;
    if (FAILED(d2d->CreateBitmap(D2D1::SizeU((UINT32)N, (UINT32)N), nullptr, 0, props, &tile))) return nullptr;
    if (FAILED(d2d->CreateBitmap(D2D1::SizeU((UINT32)N, (UINT32)N), nullptr, 0, props, &content))) return nullptr;

    ComPtr<ID2D1Bitmap> icon;
    if (img.valid())
        d2d->CreateBitmap(D2D1::SizeU(img.width, img.height), img.pixels.data(), img.width * 4,
                          D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &icon);
    bool mask = false;
    if (kind == IconTileKind::Auto) {
        mask = img.valid() && isFullBleed(img);
        kind = IconTileKind::Plate;
    }

    const Palette& pal = darkIconPlate(cfg) ? cfg.theme().dark : cfg.theme().light;
    const float P = N * t.iconFraction; // сквиркл значка
    const float off = (N - P) * 0.5f;
    // Сквиркл значка [M]: угол значка Dock Tahoe при 51 px — дуга радиусом ≈ 11.4 px (0.22 размера), стороны прямые;
    // суперэллипс целиком (|x|^5 + |y|^5 = 1) скругляет заметно меньше и без прямых сторон
    ComPtr<ID2D1PathGeometry> shape = makeContinuousRect(factory, D2D1::RectF(off, off, off + P, off + P), P * t.iconCornerRatio, 2.2f, 15);

    ComPtr<ID2D1Image> oldTarget;
    d2d->GetTarget(&oldTarget);
    D2D1::Matrix3x2F oldTransform;
    d2d->GetTransform(&oldTransform);
    d2d->SetTarget(content.Get());
    d2d->BeginDraw();
    d2d->Clear(D2D1::ColorF(0, 0, 0, 0));
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    const bool plate = kind == IconTileKind::Plate;
    if (!plate) {
        if (icon) {
            const float w = (float)img.width, h = (float)img.height;
            // Значок Apple: холст сетки Apple, сквиркл (824/1024 холста) — ровно в размер сквиркла плитки
            const float canvas = kind == IconTileKind::Apple ? N * t.iconFraction / t.appleIconFraction : N;
            const float k = canvas / std::max(w, h);
            const D2D1_RECT_F dst = D2D1::RectF((N - w * k) / 2, (N - h * k) / 2, (N + w * k) / 2, (N + h * k) / 2);
            d2d->DrawBitmap(icon.Get(), dst, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr);
        }
    } else {
        // Подложка Tahoe [M] reference/tahoe-2025/sc-icons-boxes.png: серый сквиркл с вертикальным градиентом
        ComPtr<ID2D1GradientStopCollection> stops;
        D2D1_GRADIENT_STOP gs[2] = {{0, toD2D(pal.plateTop)}, {1, toD2D(pal.plateBottom)}};
        d2d->CreateGradientStopCollection(gs, 2, &stops);
        ComPtr<ID2D1LinearGradientBrush> grad;
        d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, off), D2D1::Point2F(0, off + P)), stops.Get(),
                                       &grad);
        ComPtr<ID2D1Layer> layer;
        d2d->CreateLayer(&layer);
        d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), shape.Get()), layer.Get());
        d2d->FillGeometry(shape.Get(), grad.Get());
        if (mask && icon) {
            // Картинка-квадрат: во весь сквиркл, углы обрезаны
            d2d->DrawBitmap(icon.Get(), D2D1::RectF(off, off, off + P, off + P), 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, opaqueBounds(img));
        } else if (icon) {
            // Картинка внутри — непрозрачной частью на plateContent стороны сквиркла [M] 5 значков: 0.72–0.78
            const D2D1_RECT_F src = opaqueBounds(img);
            const float sw = src.right - src.left, sh = src.bottom - src.top;
            const float k = P * t.plateContent / std::max(sw, sh);
            const float cx = N * 0.5f, cy = N * 0.5f;
            const D2D1_RECT_F dst = D2D1::RectF(cx - sw * k / 2, cy - sh * k / 2, cx + sw * k / 2, cy + sh * k / 2);
            d2d->DrawBitmap(icon.Get(), dst, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, src);
        }
        // Кромка [M] там же: светлая полоса по всему краю (~1.5 % стороны: +27 у края, +14 глубже над серым 141) — край
        // «стекла» значка. Два штриха по краю (внутрь уходит их половина): у самого края ярче
        ComPtr<ID2D1SolidColorBrush> rim;
        d2d->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, t.plateRim), &rim);
        if (rim) {
            d2d->DrawGeometry(shape.Get(), rim.Get(), std::max(1.0f, P * t.plateRimWidth * 2));
            d2d->DrawGeometry(shape.Get(), rim.Get(), std::max(0.5f, P * t.plateRimWidth));
        }
        d2d->PopLayer();
    }
    d2d->EndDraw();

    // Мягкая тень под подложкой (у значков Apple, паков и «Как есть» тень уже в картинке)
    d2d->SetTarget(tile.Get());
    d2d->BeginDraw();
    d2d->Clear(D2D1::ColorF(0, 0, 0, 0));
    if (plate) {
        ComPtr<ID2D1Effect> shadow;
        if (SUCCEEDED(d2d->CreateEffect(CLSID_D2D1Shadow, &shadow))) {
            shadow->SetInput(0, content.Get());
            shadow->SetValue(D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, N / 64.0f);
            shadow->SetValue(D2D1_SHADOW_PROP_COLOR, D2D1::Vector4F(0, 0, 0, 0.30f));
            d2d->DrawImage(shadow.Get(), D2D1::Point2F(0, N / 96.0f));
        }
    }
    d2d->DrawBitmap(content.Get());
    d2d->EndDraw();
    d2d->SetTarget(oldTarget.Get());
    d2d->SetTransform(oldTransform);
    return tile;
}

} // namespace tahoe
