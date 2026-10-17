#include "ui/VolumeHud.h"
#include "render/Draw2D.h"

namespace tahoe {

void VolumeHud::showVolume(POINT anchor, const MonitorInfo& monitor, Backdrop* backdrop, float volume, bool muted,
                           const std::wstring& device) {
    volume_ = volume;
    muted_ = muted;
    device_ = device.empty() ? L"Звук" : device;
    shownFor_ = 0;
    if (!isOpen()) {
        const auto& c = env_.cfg->theme().controlCenter;
        const float s = monitor.scale * env_.cfg->theme().uiScale;
        int w = (int)std::ceil(c.hudWidth * s), h = (int)std::ceil(c.hudHeight * s);
        int right = std::min<int>(anchor.x, monitor.work.right - (int)std::round(8 * s));
        RECT content{right - w, anchor.y, right, anchor.y + h};
        show(content, monitor, backdrop);
        float lum = backdropLuminance();
        lightText_ = lum < 0 || lum < 0.62f;
        auto* dw = env_.dev->dwrite.Get();
        title_ = makeTextFormat(dw, env_.cfg->theme().fontFamilies, pt(13), DWRITE_FONT_WEIGHT_SEMI_BOLD);
        glyph_ = makeTextFormat(dw, {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"}, pt(15));
        if (glyph_) glyph_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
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
    float s = 0.94f + 0.06f * a;
    RectF r{W * (1 - s) * 0.5f, 0, W * s, H * s};
    glassShape(rtv, w, h, bg, env_.cfg->controlGlass(), r, r.h * 0.5f, a, a);
}

void VolumeHud::drawContent(ID2D1DeviceContext* d2d, float a) {
    const RECT& c = contentRect();
    const auto& cc = env_.cfg->theme().controlCenter;
    float W = (float)(c.right - c.left), H = (float)(c.bottom - c.top);
    D2D1_COLOR_F text = lightText_ ? D2D1::ColorF(1, 1, 1, 0.95f * a) : D2D1::ColorF(0, 0, 0, 0.85f * a);
    D2D1_COLOR_F faint = lightText_ ? D2D1::ColorF(1, 1, 1, 0.25f * a) : D2D1::ColorF(0, 0, 0, 0.15f * a);
    float pad = pt(24);
    brush_->SetColor(text);
    if (title_) d2d->DrawTextW(device_.c_str(), (UINT32)device_.size(), title_.Get(), D2D1::RectF(pad, pt(6), W - pad, pt(26)), brush_.Get(),
                              D2D1_DRAW_TEXT_OPTIONS_CLIP);
    float ty = H * 0.66f, icon = pt(18);
    const wchar_t* lo = muted_ ? L"" : L"";
    const wchar_t* hi = L"";
    if (glyph_) {
        d2d->DrawTextW(lo, 1, glyph_.Get(), D2D1::RectF(pad - pt(6), ty - icon * 0.6f, pad + icon - pt(6), ty + icon * 0.6f), brush_.Get());
        d2d->DrawTextW(hi, 1, glyph_.Get(), D2D1::RectF(W - pad - icon + pt(6), ty - icon * 0.6f, W - pad + pt(6), ty + icon * 0.6f), brush_.Get());
    }
    float x0 = pad + icon + pt(2), x1 = W - pad - icon - pt(2), th = pt(cc.hudTrack);
    brush_->SetColor(faint);
    d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, ty - th / 2, x1, ty + th / 2), th / 2, th / 2), brush_.Get());
    brush_->SetColor(D2D1::ColorF(1, 1, 1, a));
    float v = muted_ ? 0 : std::clamp(volume_, 0.0f, 1.0f);
    if (v > 0) d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, ty - th / 2, x0 + (x1 - x0) * v, ty + th / 2), th / 2, th / 2), brush_.Get());
    // Деления под полосой (16, как в Tahoe)
    brush_->SetColor(faint);
    for (int i = 0; i <= 16; ++i) {
        float x = x0 + (x1 - x0) * i / 16.0f;
        d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(x, ty + pt(6)), pt(1), pt(1)), brush_.Get());
    }
}

} // namespace tahoe
