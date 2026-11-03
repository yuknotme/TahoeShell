#include "ui/TahoeWindow.h"
#include "design/Design.h"
#include "platform/IconLoader.h"
#include "platform/Launcher.h"
#include "platform/WindowCapture.h"
#include "render/Draw2D.h"

namespace tahoe {

namespace {
Color mixC(Color a, Color b, float t) { return Color{a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t}; }
} // namespace

void TahoeWindow::openWindow(const MonitorInfo& monitor, SIZE sizePt, std::optional<POINT> at, Backdrop* backdrop) {
    const float s = env_.cfg->scaleFor(monitor.scale);
    const RECT& work = monitor.work;
    const int w = std::min((int)std::ceil(sizePt.cx * s), (int)(work.right - work.left));
    const int h = std::min((int)std::ceil(sizePt.cy * s), (int)(work.bottom - work.top));
    int x = (work.left + work.right) / 2 - w / 2, y = (work.top + work.bottom) / 2 - h / 2;
    if (at) {
        x = std::clamp<int>(at->x, work.left, work.right - w);
        y = std::clamp<int>(at->y, work.top, work.bottom - h);
    }
    openSpring = &env_.cfg->motion().windows.open;
    closeSpring = &env_.cfg->motion().windows.close;
    show(RECT{x, y, x + w, y + h}, monitor, backdrop);
    width_ = (float)w;
    height_ = (float)h;
    // Форма углов — «Джинну» (свёрнутое окно — картинка по форме окна, без тени за углами)
    SetPropW(inputWindow(), kCornerRadiusProp, (HANDLE)(INT_PTR)std::lround(windowRadius() * 100));
    SetPropW(inputWindow(), kCornerExponentProp, (HANDLE)(INT_PTR)std::lround(env_.cfg->theme().cornerExponent * 100));
    updateHitRegion();
    invalidate();
}

void TahoeWindow::setHeightPt(float hPt) {
    if (!isOpen()) return;
    const RECT cur = contentRect();
    const int h = std::min((int)std::ceil(pt(hPt)), (int)(monitor_.work.bottom - cur.top));
    if (h == cur.bottom - cur.top) return;
    reshow(RECT{cur.left, cur.top, cur.right, cur.top + h});
    height_ = (float)h;
    updateHitRegion();
    invalidate();
}

float TahoeWindow::windowRadius() const { return pt(radiusPt_ > 0 ? radiusPt_ : env_.cfg->theme().desktopWindows.radius); }

float TahoeWindow::trafficX() const { return pt(trafficXPt_ > 0 ? trafficXPt_ : env_.cfg->theme().desktopWindows.trafficX); }

float TahoeWindow::titleHeight() const {
    const auto& d = env_.cfg->theme().desktopWindows;
    if (toolbarPt_ > 0) return pt(toolbarPt_);
    return pt(panel_ ? d.panelTitleHeight : d.titleHeight);
}

float TahoeWindow::trafficCy() const {
    return panel_ || toolbarPt_ > 0 ? titleHeight() / 2 : pt(env_.cfg->theme().desktopWindows.trafficY);
}

float TahoeWindow::appearScale(float a) const {
    // [M] «Об этом Mac»: появляясь, окно вырастает из openScale, уходя — уменьшается к closeScale (у середины)
    const auto& w = env_.cfg->motion().windows;
    const float from = (float)(isOpen() ? w.openScale : w.closeScale);
    return from + (1.0f - from) * std::clamp(a, 0.0f, 1.0f);
}

ID2D1SolidColorBrush* TahoeWindow::col(Color c, float a) {
    c.a *= a;
    brush_->SetColor(toD2D(c));
    return brush_.Get();
}

ComPtr<ID2D1Bitmap> TahoeWindow::makeBitmap(const IconImage& img) {
    ComPtr<ID2D1Bitmap> bmp;
    if (img.valid())
        env_.dev->d2d->CreateBitmap(D2D1::SizeU(img.width, img.height), img.pixels.data(), img.width * 4,
                                    D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &bmp);
    return bmp;
}

void TahoeWindow::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float a) {
    // Окно — сплошной фон окна, «непрерывные» углы, мягкая тень (тот же шейдер стекла с непрозрачным тинтом)
    GlassStyle s = env_.cfg->controlGlass();
    s.tint = background_ ? *background_ : env_.cfg->palette().windowBackground;
    s.tint.a = 1;
    s.refraction = 0;
    s.rim = 0; // кромку рисует drawContent — как у Mac (светлая внутри, тёмная снаружи)
    s.specular = 0.05f;
    const float k = appearScale(a);
    const RectF r{width_ * (1 - k) / 2, height_ * (1 - k) / 2, width_ * k, height_ * k};
    // [M] Тень — гауссова, как у Mac (desktopWindows.shadow)
    const auto& d = env_.cfg->theme().desktopWindows;
    s.shadowOpacity = d.shadow[0] * (env_.cfg->isDark() ? 1.0f : d.shadowLight);
    s.shadowSigma = d.shadow[1];
    s.shadowOffsetY = d.shadow[2];
    s.shadowSpread = d.shadow[3];
    glassShape(rtv, w, h, bg, s, r, windowRadius() * k, appearOpacity(a), 0);
}

float TahoeWindow::shadowExtentPt() const {
    const auto& d = env_.cfg->theme().desktopWindows;
    return d.shadow[1] * 3 + std::abs(d.shadow[2]) + std::max(0.0f, d.shadow[3]) + 4;
}

void TahoeWindow::drawContent(ID2D1DeviceContext* d2d, float a) {
    const auto& d = env_.cfg->theme().desktopWindows;
    const auto& S = env_.cfg->theme().settings;
    const Palette& pal = env_.cfg->palette();
    auto P = [&](float v) { return pt(v); };
    // Появление и уход — всё содержимое тем же масштабом, что стекло (у середины окна)
    D2D1_MATRIX_3X2_F was;
    d2d->GetTransform(&was);
    const float k = appearScale(a);
    a = appearOpacity(a);
    d2d->SetTransform(D2D1::Matrix3x2F::Scale(k, k, D2D1::Point2F(width_ / 2, height_ / 2)) * was);
    struct Restore {
        ID2D1DeviceContext* d;
        D2D1_MATRIX_3X2_F m;
        ~Restore() { d->SetTransform(m); }
    } restore{d2d, was};
    drawBody(d2d, a);
    // Кромка [M] «Об этом Mac»: снаружи тёмная линия 1 px, внутри светлая (по верху ярче — к концу верхних углов сходит
    // к боковой), углы — те же «непрерывные», что у стекла окна
    {
        const bool dark = env_.cfg->isDark();
        const float r = windowRadius(), lw = std::max(1.0f, std::round(P(1)));
        auto* f = env_.dev->d2dFactory.Get();
        if (auto out = makeContinuousRect(f, D2D1::RectF(-lw / 2, -lw / 2, width_ + lw / 2, height_ + lw / 2), r + lw / 2,
                                          env_.cfg->theme().cornerExponent))
            d2d->DrawGeometry(out.Get(), col(Color{0, 0, 0, dark ? d.outlineDark : d.outlineLight}, a), lw);
        if (auto rim = makeContinuousRect(f, D2D1::RectF(lw / 2, lw / 2, width_ - lw / 2, height_ - lw / 2), r - lw / 2,
                                          env_.cfg->theme().cornerExponent)) {
            const Color top{1, 1, 1, (dark ? d.rimTopDark : d.rimTopLight) * a};
            const Color side = dark ? Color{1, 1, 1, d.rimSideDark * a} : Color{0, 0, 0, d.rimSideLight * a};
            // [M] В тёмном кромка прибавляется к фону (plus-lighter): цвет фона в ней сохраняется, как у Mac
            if (dark) d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
            const D2D1_GRADIENT_STOP st[3] = {{0.0f, toD2D(top)}, {std::min(0.5f, r / std::max(1.0f, height_)), toD2D(side)}, {1.0f, toD2D(side)}};
            ComPtr<ID2D1GradientStopCollection> coll;
            ComPtr<ID2D1LinearGradientBrush> gb;
            if (SUCCEEDED(d2d->CreateGradientStopCollection(st, 3, &coll)) &&
                SUCCEEDED(d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(0, height_)),
                                                         coll.Get(), &gb)))
                d2d->DrawGeometry(rim.Get(), gb.Get(), lw);
            d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
        }
    }
    // Светофор: серый, пока окно не в фокусе; × и − при наведении. У панели — только «закрыть»
    const Color lights[3] = {S.trafficRed, S.trafficYellow, S.trafficGreen};
    const Color rims[3] = {S.trafficRedRim, S.trafficYellowRim, S.trafficGreenRim};
    const float dia = P(d.traffic), cy = trafficCy();
    const int count = panel_ ? 1 : 3;
    const bool dark = env_.cfg->isDark();
    // [M] Серые кнопки — полупрозрачные: обои под окном окрашивают их так же, как фон (88/72/40 над 48/36/10)
    const Color gray = dark ? Color{1, 1, 1, d.trafficGrayDark} : Color{0, 0, 0, d.trafficGrayLight};
    for (int i = 0; i < count; ++i) {
        const float cx = trafficX() + i * P(d.trafficPitch);
        // Зелёная («во весь экран») у этих окон недоступна — как у окон, которые нельзя развернуть (кроме zoomable_)
        const bool disabled = (i == 2 && !zoomable_) || (i == 1 && !minimizable_);
        const bool lit = (active_ || trafficHover_) && !disabled;
        if (!lit) { // серая — ровная, без кромки
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), dia / 2, dia / 2), col(gray, a));
            continue;
        }
        Color c = lights[i];
        // Кромка 1 px [M] (снимки Mac): у цветной — насыщеннее середины
        Color r = rims[i];
        if (trafficPress_ == i) c = mixC(c, Color{0, 0, 0, 1}, 0.18f), r = mixC(r, Color{0, 0, 0, 1}, 0.18f);
        d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), dia / 2, dia / 2), col(c, a));
        const float rw = std::max(1.0f, P(1.0f));
        d2d->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), dia / 2 - rw / 2, dia / 2 - rw / 2), col(r, a), rw);
        if (!trafficHover_ || disabled) continue;
        ID2D1SolidColorBrush* g = col(Color{0, 0, 0, 0.55f}, a);
        const float k = dia * 0.22f, sw = std::max(1.0f, P(1.1f));
        if (i == 0) {
            d2d->DrawLine(D2D1::Point2F(cx - k, cy - k), D2D1::Point2F(cx + k, cy + k), g, sw);
            d2d->DrawLine(D2D1::Point2F(cx - k, cy + k), D2D1::Point2F(cx + k, cy - k), g, sw);
        } else if (i == 1) {
            d2d->DrawLine(D2D1::Point2F(cx - k * 1.2f, cy), D2D1::Point2F(cx + k * 1.2f, cy), g, sw);
        } else {
            // [A] зелёная — две стрелки по диагонали («во весь экран»)
            ComPtr<ID2D1PathGeometry> geo;
            ComPtr<ID2D1GeometrySink> sink;
            const float q = dia * 0.24f, gap = dia * 0.05f;
            if (SUCCEEDED(env_.dev->d2dFactory->CreatePathGeometry(&geo)) && SUCCEEDED(geo->Open(&sink))) {
                sink->BeginFigure(D2D1::Point2F(cx - q, cy - q), D2D1_FIGURE_BEGIN_FILLED);
                sink->AddLine(D2D1::Point2F(cx + q * 0.55f - gap, cy - q));
                sink->AddLine(D2D1::Point2F(cx - q, cy + q * 0.55f - gap));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                sink->BeginFigure(D2D1::Point2F(cx + q, cy + q), D2D1_FIGURE_BEGIN_FILLED);
                sink->AddLine(D2D1::Point2F(cx - q * 0.55f + gap, cy + q));
                sink->AddLine(D2D1::Point2F(cx + q, cy - q * 0.55f + gap));
                sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                sink->Close();
                d2d->FillGeometry(geo.Get(), g);
            }
        }
    }
    // Заголовок по центру: значок и текст (у панели — мельче и тусклее); у окна с панелью инструментов его рисует наследник
    if (toolbarPt_ > 0) return;
    Font f = design().font(panel_ ? d.panelTitleSize : d.titleSize, scale(), DWRITE_FONT_WEIGHT_SEMI_BOLD);
    const float tw = titleRaw_ ? design().measureRaw(f, title_) : design().measure(f, title_);
    const float icon = titleIcon_ ? P(d.titleSize + 3) : 0, gap = titleIcon_ ? P(5) : 0;
    const float x0 = std::max(trafficX() + P(d.trafficPitch) * count, (width_ - tw - icon - gap) / 2);
    if (titleIcon_) d2d->DrawBitmap(titleIcon_.Get(), D2D1::RectF(x0, cy - icon / 2, x0 + icon, cy + icon / 2), a);
    const Color tc = panel_ || !active_ ? pal.tertiaryLabel : pal.secondaryLabel;
    const D2D1_RECT_F tr = D2D1::RectF(x0 + icon + gap, 0, width_ - P(8), titleHeight());
    if (titleRaw_) design().drawTextRaw(d2d, f, title_, tr, col(tc, a), true);
    else design().drawText(d2d, f, title_, tr, col(tc, a), true);
}

std::vector<RECT> TahoeWindow::hitRects() { return {RECT{0, 0, (LONG)std::ceil(width_), (LONG)std::ceil(height_)}}; }

RectF TahoeWindow::trafficRect() const {
    const auto& d = env_.cfg->theme().desktopWindows;
    const int count = panel_ ? 1 : 3;
    return RectF{trafficX() - pt(d.traffic) / 2 - pt(3), trafficCy() - pt(d.traffic) / 2 - pt(3),
                 pt(d.trafficPitch) * (count - 1) + pt(d.traffic) + pt(6), pt(d.traffic) + pt(6)};
}

int TahoeWindow::trafficAt(float x, float y) const {
    const auto& d = env_.cfg->theme().desktopWindows;
    // зелёная недоступна (кроме zoomable_), жёлтая — если окно не сворачивается
    const int count = panel_ ? 1 : zoomable_ ? 3 : !minimizable_ ? 1 : 2;
    for (int i = 0; i < count; ++i) {
        if (i == 1 && !minimizable_) continue;
        const float cx = trafficX() + i * pt(d.trafficPitch), cy = trafficCy();
        if (std::hypot(x - cx, y - cy) <= pt(d.traffic) * 0.5f + pt(2)) return i;
    }
    return -1;
}

void TahoeWindow::onMouse(UINT msg, POINT p) {
    const float fx = (float)p.x, fy = (float)p.y;
    switch (msg) {
    case WM_KEYDOWN:
        if (p.x == VK_ESCAPE) hide(true);
        return;
    case WM_MOUSELEAVE:
        if (trafficHover_ && trafficPress_ < 0) {
            trafficHover_ = false;
            invalidate();
        }
        bodyMouse(msg, p);
        return;
    case WM_MOUSEMOVE: {
        const bool th = trafficRect().contains(fx, fy) || trafficPress_ >= 0;
        if (th != trafficHover_) {
            trafficHover_ = th;
            invalidate();
        }
        if (movingWindow_) {
            POINT now;
            GetCursorPos(&now);
            moveBy(now.x - moveStart_.x, now.y - moveStart_.y);
            moveStart_ = now;
            return;
        }
        bodyMouse(msg, p);
        return;
    }
    case WM_LBUTTONDOWN:
        if (int t = trafficAt(fx, fy); t >= 0) {
            trafficPress_ = t;
            invalidate();
            return;
        }
        if (bodyMouse(msg, p)) return;
        // Пустое место — окно тянется за него, как за заголовок
        movingWindow_ = true;
        GetCursorPos(&moveStart_);
        return;
    case WM_LBUTTONUP:
        if (trafficPress_ >= 0) {
            const int was = trafficPress_;
            trafficPress_ = -1;
            invalidate();
            if (trafficAt(fx, fy) == was) {
                if (was == 0) hide(true);
                else if (was == 2) onZoom();
                else minimizeWindow(inputWindow()); // анимацию Windows — заранее выключить: «Джинн» свой
            }
            return;
        }
        if (movingWindow_) {
            movingWindow_ = false;
            return;
        }
        bodyMouse(msg, p);
        return;
    default:
        bodyMouse(msg, p);
        return;
    }
}

bool TahoeWindow::onKeyMsg(UINT msg, WPARAM wp) {
    if (bodyKey(msg, wp)) return true;
    if (msg == WM_KEYDOWN && (wp == VK_ESCAPE || (wp == 'W' && GetKeyState(VK_CONTROL) < 0))) {
        hide(true); // Esc и Ctrl+W (⌘W на Mac) закрывают
        return true;
    }
    return false;
}

void TahoeWindow::onActivated(bool active) {
    if (active_ == active) return;
    active_ = active;
    if (!active) trafficHover_ = false;
    invalidate();
}

} // namespace tahoe
