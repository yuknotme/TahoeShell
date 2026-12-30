#include "ui/PinnedShot.h"
#include "core/Lang.h"
#include "design/Design.h"
#include "render/Draw2D.h"

namespace tahoe {

void PinnedShot::pin(std::vector<uint8_t> bgra, UINT w, UINT h, const MonitorInfo& monitor, Backdrop* backdrop, std::optional<RECT> at) {
    if (!w || !h || (size_t)w * h > bgra.size() / 4) return;
    bgra.resize((size_t)w * h * 4);
    pixels_ = std::move(bgra);
    w_ = w;
    h_ = h;
    // D2D — премультиплицированная альфа (прозрачные углы снимка окна)
    std::vector<uint8_t> pm(pixels_);
    for (size_t i = 0; i < pm.size(); i += 4) {
        const uint8_t a = pm[i + 3];
        if (a == 255) continue;
        for (int k = 0; k < 3; ++k) pm[i + k] = (uint8_t)(pm[i + k] * a / 255);
    }
    bitmap_.Reset();
    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    env_.dev->d2d->CreateBitmap(D2D1::SizeU(w, h), pm.data(), w * 4, &props, &bitmap_);
    prepareFor(monitor);
    // Точка снимка — точка экрана; не влезает в 0.8 рабочей области — меньше
    const RECT& work = monitor.work;
    const float fit = std::min({1.0f, (work.right - work.left) * 0.8f / (float)w, (work.bottom - work.top) * 0.8f / (float)h});
    baseScale_ = 1;
    zoom_ = fit;
    opacity_ = 1;
    const LONG cw = std::max(1L, std::lround(w * zoom_)), ch = std::max(1L, std::lround(h * zoom_));
    LONG x = (work.left + work.right) / 2 - cw / 2, y = (work.top + work.bottom) / 2 - ch / 2;
    if (at) {
        x = std::clamp(at->left, work.left, work.right - cw);
        y = std::clamp(at->top, work.top, work.bottom - ch);
    }
    openSpring = &env_.cfg->motion().windows.open;
    closeSpring = &env_.cfg->motion().windows.close;
    show(RECT{x, y, x + cw, y + ch}, monitor, backdrop);
    invalidate();
}

float PinnedShot::shadowExtentPt() const {
    const auto& d = env_.cfg->theme().desktopWindows;
    return d.shadow[1] * 3 + std::abs(d.shadow[2]) + std::max(0.0f, d.shadow[3]) + 4;
}

void PinnedShot::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) {
    // Тень окна (как у окон-панелей, desktopWindows.shadow); сама картинка — в drawContent
    const RECT c = contentRect();
    GlassStyle s = env_.cfg->controlGlass();
    s.tint = env_.cfg->palette().windowBackground;
    s.tint.a = 1;
    s.refraction = 0;
    s.rim = 0;
    s.specular = 0;
    const auto& d = env_.cfg->theme().desktopWindows;
    s.shadowOpacity = d.shadow[0] * (env_.cfg->isDark() ? 1.0f : d.shadowLight) * opacity_;
    s.shadowSigma = d.shadow[1];
    s.shadowOffsetY = d.shadow[2];
    s.shadowSpread = d.shadow[3];
    glassShape(rtv, w, h, bg, s, RectF{0, 0, (float)(c.right - c.left), (float)(c.bottom - c.top)}, pt(env_.cfg->theme().markup.pinCorner),
               appear * opacity_, 0);
}

RectF PinnedShot::closeRect() const {
    const float d = pt(22);
    return RectF{pt(8), pt(8), d, d};
}

void PinnedShot::drawContent(ID2D1DeviceContext* d2d, float appear) {
    const RECT c = contentRect();
    const float W = (float)(c.right - c.left), H = (float)(c.bottom - c.top);
    const Palette& pal = env_.cfg->palette();
    auto* f = env_.dev->d2dFactory.Get();
    auto shape = makeContinuousRect(f, D2D1::RectF(0, 0, W, H), pt(env_.cfg->theme().markup.pinCorner), env_.cfg->theme().cornerExponent);
    if (bitmap_ && shape) {
        d2d->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), shape.Get()), nullptr);
        d2d->DrawBitmap(bitmap_.Get(), D2D1::RectF(0, 0, W, H), appear * opacity_,
                        zoom_ >= 0.999f && zoom_ <= 1.001f ? D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        d2d->PopLayer();
        brush_->SetColor(toD2D(Color{pal.groupSeparator.r, pal.groupSeparator.g, pal.groupSeparator.b, pal.groupSeparator.a * 2 * appear}));
        d2d->DrawGeometry(shape.Get(), brush_.Get(), std::max(1.0f, pt(1)));
    }
    const float hv = (float)hoverShow_.value() * appear;
    if (hv > 0.01f) {
        // [≈ Kadr] «×» в углу при наведении
        const RectF r = closeRect();
        Color bg = pal.pinBar;
        bg.a *= hv * (closePressed_ ? 1.0f : 0.92f);
        brush_->SetColor(toD2D(bg));
        d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(r.cx(), r.cy()), r.w / 2, r.h / 2), brush_.Get());
        Color fg = pal.label;
        fg.a *= hv;
        brush_->SetColor(toD2D(fg));
        design().drawSymbol(d2d, "xmark", D2D1::Point2F(r.cx(), r.cy()), pt(10), brush_.Get(), DWRITE_FONT_WEIGHT_BOLD);
    }
    if (labelLeft_ > 0) {
        // Масштаб и прозрачность после колеса — подпись снизу посередине
        wchar_t text[48];
        swprintf_s(text, L"%d %%  ·  %d %%", (int)std::lround(zoom_ * 100), (int)std::lround(opacity_ * 100));
        const Font fnt = design().font(env_.cfg->theme().markup.pinText, scale(), DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Center);
        const float tw = design().measureRaw(fnt, text) + pt(24), th = pt(26);
        const D2D1_RECT_F r = D2D1::RectF(W / 2 - tw / 2, H - th - pt(10), W / 2 + tw / 2, H - pt(10));
        const float la = (float)std::min(1.0, labelLeft_ / 0.3) * appear;
        Color bg = pal.pinBar;
        bg.a *= la;
        brush_->SetColor(toD2D(bg));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(r, th / 2, th / 2), brush_.Get());
        Color fg = pal.label;
        fg.a *= la;
        brush_->SetColor(toD2D(fg));
        design().drawTextRaw(d2d, fnt, text, r, brush_.Get(), false);
    }
}

std::vector<RECT> PinnedShot::hitRects() {
    const RECT c = contentRect();
    return {RECT{0, 0, c.right - c.left, c.bottom - c.top}};
}

LPCWSTR PinnedShot::cursorAt(POINT p) {
    return closeRect().contains((float)p.x, (float)p.y) ? nullptr : IDC_SIZEALL;
}

void PinnedShot::setZoom(float z, POINT anchor) {
    // Колесо — у курсора: точка картинки под ним остаётся на месте
    const float minSide = pt(env_.cfg->theme().markup.pinMin);
    // [≈] Сторона окна — не больше 8192 px: половина предела текстуры D3D11 (16384) с запасом на поле тени. Без этого
    // у узкой полоски (уже pinMin) нижняя граница выходила больше верхней (×4), std::clamp ломался, и колесо раздувало
    // окно до десятков тысяч пикселей
    constexpr float kMaxSidePx = 8192.0f;
    const float hi = std::min(4.0f, kMaxSidePx / (float)std::max(w_, h_));
    const float lo = std::min(std::max(0.05f, minSide / (float)std::min(w_, h_)), hi);
    z = std::clamp(z, lo, hi);
    if (std::abs(z - zoom_) < 1e-4f) return;
    const RECT c = contentRect();
    const float k = z / zoom_;
    const LONG cw = std::max(1L, (LONG)std::lround(w_ * z)), ch = std::max(1L, (LONG)std::lround(h_ * z));
    const LONG x = anchor.x - (LONG)std::lround((anchor.x - c.left) * k), y = anchor.y - (LONG)std::lround((anchor.y - c.top) * k);
    zoom_ = z;
    reshow(RECT{x, y, x + cw, y + ch});
    labelLeft_ = 1.2;
    invalidate();
}

void PinnedShot::testWheel(int delta, bool ctrl) {
    if (ctrl) {
        opacity_ = std::clamp(opacity_ + 0.1f * (delta / 120.0f), 0.2f, 1.0f);
        labelLeft_ = 1.2;
        invalidate();
        return;
    }
    const RECT c = contentRect();
    setZoom(zoom_ * std::pow(1.1f, delta / 120.0f), POINT{(c.left + c.right) / 2, (c.top + c.bottom) / 2});
}

void PinnedShot::onMouse(UINT msg, POINT p) {
    switch (msg) {
    case WM_MOUSEMOVE: {
        if (!hover_) {
            hover_ = true;
            hoverShow_.setTarget(1, env_.cfg->motion().markup.hover);
            invalidate();
        }
        if (dragging_) {
            POINT now;
            GetCursorPos(&now);
            moveBy(now.x - dragFrom_.x, now.y - dragFrom_.y, now);
            dragFrom_ = now;
        }
        break;
    }
    case WM_MOUSELEAVE:
        hover_ = false;
        hoverShow_.setTarget(0, env_.cfg->motion().markup.hover);
        invalidate();
        break;
    case WM_LBUTTONDOWN: {
        if (closeRect().contains((float)p.x, (float)p.y)) {
            closePressed_ = true;
            invalidate();
            break;
        }
        const ULONGLONG now = GetTickCount64();
        if (now - lastClick_ <= GetDoubleClickTime()) {
            lastClick_ = 0;
            hide(); // [≈ Kadr] двойной щелчок — закрыть
            break;
        }
        lastClick_ = now;
        dragging_ = true;
        GetCursorPos(&dragFrom_);
        break;
    }
    case WM_LBUTTONUP:
        dragging_ = false;
        if (closePressed_) {
            closePressed_ = false;
            if (closeRect().contains((float)p.x, (float)p.y)) hide(true);
            invalidate();
        }
        break;
    case WM_RBUTTONUP: {
        POINT s;
        GetCursorPos(&s);
        menu(s);
        break;
    }
    case WM_MOUSEWHEEL: {
        const int delta = (int)p.x;
        if (GetKeyState(VK_CONTROL) < 0) {
            testWheel(delta, true);
        } else {
            POINT c;
            GetCursorPos(&c);
            setZoom(zoom_ * std::pow(1.1f, delta / 120.0f), c);
        }
        break;
    }
    case WM_KEYDOWN:
        if (p.x == VK_ESCAPE) hide(true);
        break;
    default: break;
    }
}

bool PinnedShot::onKeyMsg(UINT msg, WPARAM wp) {
    if (msg != WM_KEYDOWN) return msg == WM_CHAR;
    const bool ctrl = GetKeyState(VK_CONTROL) < 0;
    const RECT c = contentRect();
    const POINT mid{(c.left + c.right) / 2, (c.top + c.bottom) / 2};
    if (wp == VK_ESCAPE || (ctrl && wp == 'W')) {
        hide(true);
        return true;
    }
    if (ctrl && wp == 'C') {
        if (onCopy) onCopy(pixels_, w_, h_);
        return true;
    }
    if (wp == VK_OEM_PLUS || wp == VK_ADD) setZoom(zoom_ * 1.25f, mid);
    else if (wp == VK_OEM_MINUS || wp == VK_SUBTRACT) setZoom(zoom_ / 1.25f, mid);
    else if (wp == '0' || wp == VK_NUMPAD0) setZoom(1.0f, mid);
    else return false;
    return true;
}

bool PinnedShot::tickContent(double dt) {
    bool anim = false;
    if (!hoverShow_.resting()) {
        hoverShow_.step(dt);
        anim = true;
    }
    if (labelLeft_ > 0) {
        labelLeft_ -= dt;
        anim = true;
    }
    return anim;
}

void PinnedShot::menu(POINT screen) {
    auto item = [](const wchar_t* title, bool checked, std::function<void()> fn, const char* icon = nullptr) {
        MenuItem m;
        m.title = lang::tr(title);
        m.raw = true;
        m.checked = checked;
        if (icon) m.icon = icon;
        m.action = std::move(fn);
        return m;
    };
    std::vector<MenuItem> items;
    items.push_back(item(L"Скопировать", false, [this] { if (onCopy) onCopy(pixels_, w_, h_); }, "doc.on.doc"));
    items.back().shortcut = L"Ctrl+C";
    items.push_back(MenuItem::sep());
    MenuItem zoom = item(L"Масштаб", false, nullptr, "plus.magnifyingglass");
    for (int z : {50, 100, 150, 200}) {
        const RECT c = contentRect();
        const POINT mid{(c.left + c.right) / 2, (c.top + c.bottom) / 2};
        MenuItem m = item(L"", std::lround(zoom_ * 100) == z, [this, z, mid] { setZoom(z / 100.0f, mid); });
        m.title = std::to_wstring(z) + L" %";
        zoom.children.push_back(m);
    }
    items.push_back(zoom);
    MenuItem vis = item(L"Прозрачность", false, nullptr, "circle.lefthalf.filled");
    for (int o : {100, 80, 60, 40}) {
        MenuItem m = item(L"", std::lround(opacity_ * 100) == o, [this, o] {
            opacity_ = o / 100.0f;
            invalidate();
        });
        m.title = std::to_wstring(o) + L" %";
        vis.children.push_back(m);
    }
    items.push_back(vis);
    items.push_back(MenuItem::sep());
    items.push_back(item(L"Закрыть", false, [this] { hide(true); }, "xmark"));
    items.back().shortcut = L"Esc";
    if (onMenu) onMenu(std::move(items), screen);
}

void PinnedShot::onHide() {
    if (onClosed) onClosed();
}

void PinnedShot::releaseIfClosed() {
    if (isOpen() || visible() || !appear_.resting() || pixels_.empty()) return;
    // App держит до 20 объектов для повторного использования. До конца анимации снимок нужен,
    // после — освобождаем BGRA, D2D-копию, поверхность композитора и область стекла.
    destroy();
    std::vector<uint8_t>().swap(pixels_);
    bitmap_.Reset();
    w_ = h_ = 0;
    lastClick_ = 0;
    hover_ = dragging_ = closePressed_ = false;
    hoverShow_.snap(0);
    labelLeft_ = 0;
}

void PinnedShot::onCaptureLost() {
    // Мышь отняли посреди нажатия (Win, Alt+Tab): иначе снимок потом ездил за курсором без кнопки; «×» не нажимается
    dragging_ = false;
    if (closePressed_) {
        closePressed_ = false;
        invalidate();
    }
}

} // namespace tahoe
