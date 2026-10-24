#include "ui/VolumeHud.h"
#include "core/Lang.h"
#include "design/Design.h"
#include "render/Draw2D.h"

namespace tahoe {

void VolumeHud::showVolume(POINT anchor, const MonitorInfo& monitor, Backdrop* backdrop, float volume, bool muted,
                           const std::wstring& device) {
    volume_ = volume;
    muted_ = muted;
    device_ = device.empty() ? lang::tr(L"Звук") : device; // имя устройства — как есть (рисуется без перевода)
    shownFor_ = 0;
    if (!isOpen()) {
        const auto& c = env_.cfg->theme().controlCenter;
        const float s = env_.cfg->scaleFor(monitor.scale);
        int w = (int)std::ceil(c.hudWidth * s), h = (int)std::ceil(c.hudHeight * s);
        // Как Пункт управления: по центру под значком, у края экрана — сдвиг внутрь
        const int margin = (int)std::round(c.screenMargin * s);
        int left = std::clamp<int>(anchor.x - w / 2, monitor.rect.left + margin, monitor.rect.right - margin - w);
        RECT content{left, anchor.y, left + w, anchor.y + h};
        show(content, monitor, backdrop);
        float lum = backdropLuminance();
        lightText_ = lum < 0 || lum < 0.62f;
    }
    invalidate();
}

bool VolumeHud::tickContent(double dt) {
    if (!isOpen()) return false;
    shownFor_ += dt;
    if (shownFor_ >= env_.cfg->theme().controlCenter.hudHold) hide(true);
    return true; // считаем время показа
}

void VolumeHud::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float a) {
    const RECT& c = contentRect();
    float W = (float)(c.right - c.left), H = (float)(c.bottom - c.top);
    const float k = (float)env_.cfg->motion().controlCenter.appearScale;
    float s = k + (1.0f - k) * a;
    RectF r{W * (1 - s) * 0.5f, 0, W * s, H * s};
    glassShape(rtv, w, h, bg, env_.cfg->controlGlass(), r, pt(env_.cfg->theme().controlCenter.hudRadius) * s, a, a);
}

void VolumeHud::drawContent(ID2D1DeviceContext* d2d, float a) {
    const RECT& c = contentRect();
    const auto& cc = env_.cfg->theme().controlCenter;
    float W = (float)(c.right - c.left);
    // Цвета — общие с модулем «Звук» Пункта управления (theme.vibrant)
    const VibrantColors V = env_.cfg->vibrant(lightText_);
    auto vc = [&](Color c) { return D2D1::ColorF(c.r, c.g, c.b, c.a * a); };
    const D2D1_COLOR_F text = vc(V.label), glyph = vc(V.glyph);
    const float dy = pt(cc.symbolDY);

    // Название устройства — как заголовок модуля Пункта управления (полужирный, «светится» поверх стекла), по базовой линии
    Font f = design().font(cc.hudTitleSize, scale(), DWRITE_FONT_WEIGHT_SEMI_BOLD);
    float tx = pt(cc.hudTitleX);
    if (auto lay = design().layoutRaw(f, device_, W - tx * 2, f.lineHeight * 2)) {
        ComPtr<IDWriteInlineObject> dots;
        env_.dev->dwrite->CreateEllipsisTrimmingSign(f.format.Get(), &dots);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        lay->SetTrimming(&trim, dots.Get());
        DWRITE_LINE_METRICS lm{};
        UINT32 n = 0;
        lay->GetLineMetrics(&lm, 1, &n);
        DWRITE_TEXT_METRICS tm{};
        lay->GetMetrics(&tm);
        brush_->SetColor(text);
        if (V.plusLighter) d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
        d2d->DrawTextLayout(D2D1::Point2F(tx, pt(cc.hudTitleBaseline) - (tm.top + lm.baseline)), lay.Get(), brush_.Get());
        if (V.plusLighter) d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    }
    float ty = pt(cc.hudTrackY);
    brush_->SetColor(glyph);
    design().drawSymbol(d2d, muted_ ? "speaker.slash.fill" : "speaker.fill", D2D1::Point2F(pt(cc.hudIconX), ty + dy), pt(cc.hudIcon),
                        brush_.Get());
    design().drawSymbol(d2d, "speaker.wave.3.fill", D2D1::Point2F(W - pt(cc.hudIconRightX), ty + dy), pt(cc.hudIcon), brush_.Get());
    float x0 = pt(cc.hudTrackStart), x1 = W - pt(cc.hudTrackEndInset), th = pt(cc.hudTrack);
    brush_->SetColor(vc(V.track));
    d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, ty - th / 2, x1, ty + th / 2), th / 2, th / 2), brush_.Get());
    brush_->SetColor(vc(V.trackFill));
    float v = muted_ ? 0 : std::clamp(volume_, 0.0f, 1.0f);
    if (v > 0) d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, ty - th / 2, x0 + (x1 - x0) * v, ty + th / 2), th / 2, th / 2), brush_.Get());
    // Деления под полосой (17 точек, как в Tahoe)
    brush_->SetColor(vc(V.ticks));
    for (int i = 0; i <= 16; ++i) {
        float x = x0 + (x1 - x0) * i / 16.0f;
        d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, ty + pt(cc.hudDotsDY)), pt(1), pt(1)), brush_.Get());
    }
}

} // namespace tahoe
