#include "ui/TrayPopup.h"
#include "render/Draw2D.h"

namespace tahoe {

// Вся раскладка — в pt (как в theme.json), в пиксели переводится при рисовании и проверке попаданий

void TrayPopup::build() {
    const auto& tp = env_.cfg->theme().trayPopup;
    const auto& pn = env_.cfg->theme().panel;
    cells_.clear();
    sections_[0] = Section{L"В строке меню", L"Нет закреплённых значков", 0, 0, 0, true};
    sections_[1] = Section{L"Скрытые", L"Все значки — в строке меню", 0, 0, 0, false};
    width_ = pn.padding * 2 + tp.columns * tp.cell;
    float y = pn.padding * 0.5f;
    for (Section& s : sections_) {
        s.top = y;
        s.gridTop = y + pn.sectionHeight;
        int n = 0;
        if (tray_)
            for (const TrayIcon& i : tray_->icons()) {
                if (i.hidden || !i.icon) continue; // значок, который приложение само скрыло, не показываем нигде
                const bool pinned = pins_ && pins_->isPinned(i);
                if (pinned != s.pinned) continue;
                Cell c;
                c.key = i.key;
                c.name = !i.appName.empty() ? i.appName : i.tip;
                c.serial = i.serial;
                c.pinned = pinned;
                int col = n % tp.columns, row = n / tp.columns;
                c.rect = RectF{pn.padding + col * tp.cell, s.gridTop + row * tp.cell, tp.cell, tp.cell};
                cells_.push_back(std::move(c));
                ++n;
            }
        int rows = (n + tp.columns - 1) / tp.columns;
        s.bottom = s.gridTop + (n ? rows * tp.cell : tp.emptyHeight);
        y = s.bottom + pn.padding * 0.25f;
    }
    footerTop_ = y;
    height_ = footerTop_ + tp.footerHeight;
    if (hover_ >= (int)cells_.size()) hover_ = -1;
    pressed_ = -1;
}

RECT TrayPopup::contentRectFor(POINT anchor) const {
    const float scale = env_.cfg->scaleFor(monitor_.scale, monitor_.rect);
    const auto& tp = env_.cfg->theme().trayPopup;
    int w = (int)std::ceil(width_ * scale), h = (int)std::ceil(height_ * scale);
    // Под кнопкой по центру, у края экрана — сдвиг внутрь (как Пункт управления)
    int x = std::clamp<int>(anchor.x - w / 2, monitor_.work.left + (int)std::round(8 * scale),
                            monitor_.work.right - w - (int)std::round(8 * scale));
    int top = anchor.y + (int)std::round(tp.offsetY * scale);
    return RECT{x, top, x + w, top + h};
}

void TrayPopup::open(POINT anchor, const MonitorInfo& monitor, Backdrop* backdrop) {
    anchor_ = anchor;
    openBackdrop_ = backdrop;
    monitor_ = monitor;
    hover_ = -1;
    build();
    show(contentRectFor(anchor), monitor, backdrop);
    const auto& tp = env_.cfg->theme().trayPopup;
    section_ = design().font(env_.cfg->theme().panel.sectionSize, scale(), DWRITE_FONT_WEIGHT_SEMI_BOLD);
    footer_ = design().font(tp.footerFont, scale(), DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Center);
    empty_ = design().font(tp.footerFont, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
    updateHitRegion();
    invalidate();
}

void TrayPopup::refresh() {
    // Картинки значков, которых больше нет или которые сменились
    if (tray_) {
        std::map<uint64_t, ComPtr<ID2D1Bitmap>> keep;
        for (const TrayIcon& i : tray_->icons())
            if (auto it = bitmaps_.find(i.serial); it != bitmaps_.end()) keep.emplace(it->first, it->second);
        bitmaps_.swap(keep);
    }
    if (!isOpen()) return;
    build();
    show(contentRectFor(anchor_), monitor_, openBackdrop_);
    updateHitRegion();
    invalidate();
}

int TrayPopup::count(bool pinned) const {
    int n = 0;
    for (const Cell& c : cells_) n += c.pinned == pinned;
    return n;
}

bool TrayPopup::testCellCenter(bool pinned, int i, float& xPt, float& yPt) const {
    for (const Cell& c : cells_) {
        if (c.pinned != pinned || i-- > 0) continue;
        xPt = c.rect.cx();
        yPt = c.rect.y + c.rect.h * 0.5f;
        return true;
    }
    return false;
}

const TrayIcon* TrayPopup::iconFor(const Cell& c) const {
    if (!tray_) return nullptr;
    for (const TrayIcon& i : tray_->icons())
        if (i.key == c.key) return &i;
    return nullptr;
}

ID2D1Bitmap* TrayPopup::bitmapFor(const TrayIcon& icon) {
    auto it = bitmaps_.find(icon.serial);
    if (it != bitmaps_.end()) return it->second.Get();
    ComPtr<ID2D1Bitmap> bmp;
    auto* wic = env_.dev->wic.Get();
    ComPtr<IWICBitmap> wb;
    ComPtr<IWICFormatConverter> conv;
    if (icon.icon && wic && SUCCEEDED(wic->CreateBitmapFromHICON(icon.icon, &wb)) && SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(wb.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        env_.dev->d2d->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &bmp);
    bitmaps_[icon.serial] = bmp;
    return bmp.Get();
}

void TrayPopup::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float a) {
    const float k = (float)env_.cfg->motion().controlCenter.appearScale;
    const float s = k + (1.0f - k) * a;
    const float W = pt(width_), H = pt(height_);
    // Растёт из-под кнопки (верх по центру)
    RectF r{W * (1 - s) / 2, 0, W * s, H * s};
    glassShape(rtv, w, h, bg, env_.cfg->menuGlass(), r, pt(env_.cfg->theme().trayPopup.radius) * s, a, a);
}

void TrayPopup::drawContent(ID2D1DeviceContext* d2d, float a) {
    const auto& tp = env_.cfg->theme().trayPopup;
    const auto& pn = env_.cfg->theme().panel;
    const float k = (float)env_.cfg->motion().controlCenter.appearScale;
    const float s = k + (1.0f - k) * a;
    d2d->SetTransform(D2D1::Matrix3x2F::Scale(s, s, D2D1::Point2F(pt(width_) / 2, 0)) *
                      D2D1::Matrix3x2F::Translation(margin(), margin()));
    const Palette& pal = env_.cfg->palette();
    Color secondary = pal.menuSecondary;
    secondary.a *= a;
    auto P = [&](float v) { return pt(v); };

    for (const Section& sec : sections_) {
        brush_->SetColor(toD2D(secondary));
        design().drawText(d2d, section_, sec.title, D2D1::RectF(P(pn.padding + 4), P(sec.top), P(width_ - pn.padding), P(sec.gridTop)),
                          brush_.Get());
        if (count(sec.pinned) == 0)
            design().drawText(d2d, empty_, sec.empty, D2D1::RectF(P(pn.padding), P(sec.gridTop), P(width_ - pn.padding), P(sec.bottom)),
                              brush_.Get());
    }
    for (size_t i = 0; i < cells_.size(); ++i) {
        const Cell& c = cells_[i];
        D2D1_RECT_F r = D2D1::RectF(P(c.rect.x), P(c.rect.y), P(c.rect.right()), P(c.rect.bottom()));
        if ((int)i == hover_ || (int)i == pressed_) {
            Color hl = pal.menuText;
            hl.a = ((int)i == pressed_ ? pn.pressAlpha : pn.hoverAlpha) * a;
            brush_->SetColor(toD2D(hl));
            const float in = P(2);
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.left + in, r.top + in, r.right - in, r.bottom - in), P(pn.cellRadius),
                                                        P(pn.cellRadius)),
                                      brush_.Get());
        }
        const TrayIcon* icon = iconFor(c);
        if (!icon) continue;
        if (ID2D1Bitmap* bmp = bitmapFor(*icon)) {
            const float sz = P(tp.icon), cx = (r.left + r.right) / 2, cy = (r.top + r.bottom) / 2;
            d2d->DrawBitmap(bmp, D2D1::RectF(cx - sz / 2, cy - sz / 2, cx + sz / 2, cy + sz / 2), a,
                            D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        }
    }
    // Низ: разделитель как в меню и имя значка под курсором (или подсказка)
    Color line = pal.menuSeparator;
    line.a *= a;
    brush_->SetColor(toD2D(line));
    d2d->FillRectangle(D2D1::RectF(P(pn.padding), P(footerTop_), P(width_ - pn.padding), P(footerTop_) + std::max(1.0f, P(0.5f))),
                       brush_.Get());
    std::wstring footer = L"Правый клик — закрепить или убрать";
    Color fc = secondary;
    if (hover_ >= 0 && hover_ < (int)cells_.size() && !cells_[hover_].name.empty()) {
        footer = cells_[hover_].name;
        fc = pal.menuText;
        fc.a *= a;
    }
    brush_->SetColor(toD2D(fc));
    design().drawText(d2d, footer_, footer, D2D1::RectF(P(pn.padding), P(footerTop_), P(width_ - pn.padding), P(height_)), brush_.Get());
}

std::vector<RECT> TrayPopup::hitRects() { return {RECT{0, 0, (LONG)std::ceil(pt(width_)), (LONG)std::ceil(pt(height_))}}; }

int TrayPopup::cellAt(POINT p) const {
    const float x = p.x / scale(), y = p.y / scale();
    for (size_t i = 0; i < cells_.size(); ++i)
        if (cells_[i].rect.contains(x, y)) return (int)i;
    return -1;
}

void TrayPopup::onMouse(UINT msg, POINT p) {
    switch (msg) {
    case WM_MOUSELEAVE:
        if (hover_ >= 0 && pressed_ < 0) {
            hover_ = -1;
            invalidate();
        }
        break;
    case WM_MOUSEMOVE: {
        int h = cellAt(p);
        if (h != hover_) {
            hover_ = h;
            invalidate();
        }
        break;
    }
    case WM_LBUTTONDOWN:
        pressed_ = cellAt(p);
        invalidate();
        break;
    case WM_LBUTTONUP: {
        int idx = cellAt(p);
        if (idx >= 0 && idx == pressed_) {
            const Cell c = cells_[idx];
            const RECT cr = contentRect();
            POINT at{cr.left + (LONG)std::round(pt(c.rect.cx())), cr.top + (LONG)std::round(pt(c.rect.bottom()))};
            hide();
            // Приложение открывает своё окно или меню у точки под значком — как при клике на панели задач
            if (const TrayIcon* icon = iconFor(c)) tray_->click(*icon, false, at);
        }
        pressed_ = -1;
        invalidate();
        break;
    }
    case WM_RBUTTONUP: {
        int idx = cellAt(p);
        if (idx < 0) break;
        const Cell& c = cells_[idx];
        const RECT cr = contentRect();
        POINT at{cr.left + (LONG)std::round(pt(c.rect.x)), cr.top + (LONG)std::round(pt(c.rect.bottom()))};
        if (const TrayIcon* icon = iconFor(c); icon && onContext) onContext(*icon, at);
        break;
    }
    }
}

} // namespace tahoe
