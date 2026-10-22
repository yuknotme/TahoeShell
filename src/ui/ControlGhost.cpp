#include "ui/ControlGhost.h"

namespace tahoe {

void ControlGhost::begin(ControlId id, ControlSize size, POINT screen, const MonitorInfo& monitor, Backdrop* backdrop, bool lightText) {
    const auto& c = env_.cfg->theme().controlCenter;
    const float s = env_.cfg->scaleFor(monitor.scale);
    id_ = id;
    size_ = size;
    lightText_ = lightText;
    const float C = c.cell * s, G = c.gap * s;
    w_ = std::ceil(sizeCols(size) * C + (sizeCols(size) - 1) * G);
    h_ = std::ceil(sizeRows(size) * C + (sizeRows(size) - 1) * G);
    const int w = (int)w_, h = (int)h_;
    show(RECT{screen.x - w / 2, screen.y - h / 2, screen.x - w / 2 + w, screen.y - h / 2 + h}, monitor, backdrop);
    invalidate();
}

void ControlGhost::moveTo(POINT screen) {
    if (!isOpen()) return;
    const RECT& r = contentRect();
    const int dx = screen.x - (r.left + r.right) / 2, dy = screen.y - (r.top + r.bottom) / 2;
    if (dx || dy) moveBy(dx, dy);
    invalidate();
}

void ControlGhost::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float a) {
    const auto& c = env_.cfg->theme().controlCenter;
    const RectF r{0, 0, w_, h_};
    float rad = h_ * 0.5f;
    if (size_ == ControlSize::Small) rad = w_ * 0.5f;
    else if (size_ == ControlSize::Large) rad = pt(c.cell * c.moduleRadius);
    else if (size_ == ControlSize::Wide) rad = pt(c.cell * c.sliderRadius);
    cornerExponent_ = c.cornerExponent; // как у модулей Пункта управления
    glassShape(rtv, w, h, bg, env_.cfg->controlGlass(), r, rad, a, a);
}

void ControlGhost::drawContent(ID2D1DeviceContext* d2d, float a) {
    if (!controls_) return;
    ControlPainter painter(d2d, brush_.Get(), ControlPainter::Env{env_.dev, env_.cfg, controls_, artwork ? artwork() : nullptr}, scale(), lightText_);
    ControlPainter::View v;
    v.id = id_;
    v.size = size_;
    v.on = controls_->isOn(id_) ? 1.0f : 0.0f;
    painter.module(v, RectF{0, 0, w_, h_}, a);
}

} // namespace tahoe
