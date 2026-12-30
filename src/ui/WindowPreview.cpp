#include "ui/WindowPreview.h"
#include "core/Log.h"
#include "platform/Launcher.h"
#include "platform/WindowCapture.h"
#include "render/Draw2D.h"
#include "ui/AppExpose.h"

namespace tahoe {

namespace {
RectF inflated(const RectF& r, float d) { return RectF{r.x - d, r.y - d, r.w + 2 * d, r.h + 2 * d}; }
RectF moved(const RectF& r, D2D1_POINT_2F o) { return RectF{r.x + o.x, r.y + o.y, r.w, r.h}; }
// Растёт около своего центра (картинка под курсором подрастает)
RectF grown(const RectF& r, float s) { return RectF{r.cx() - r.w * s * 0.5f, r.cy() - r.h * s * 0.5f, r.w * s, r.h * s}; }
} // namespace

bool aimsAt(POINT apex, POINT p, const RECT& r, DockEdge edge, float slack, float minStep, float* dist) {
    if (IsRectEmpty(&r)) return false;
    // Основание треугольника — ближний край; d0 / d — расстояние до него от вершины и от курсора (по оси к панели)
    float c1x, c1y, c2x, c2y, d0, d;
    if (edge == DockEdge::Bottom) {
        c1x = r.left - slack, c2x = r.right + slack, c1y = c2y = (float)r.bottom;
        d0 = (float)(apex.y - r.bottom), d = (float)(p.y - r.bottom);
    } else if (edge == DockEdge::Left) {
        c1x = c2x = (float)r.left, c1y = r.top - slack, c2y = r.bottom + slack;
        d0 = (float)(r.left - apex.x), d = (float)(r.left - p.x);
    } else {
        c1x = c2x = (float)r.right, c1y = r.top - slack, c2y = r.bottom + slack;
        d0 = (float)(apex.x - r.right), d = (float)(p.x - r.right);
    }
    if (dist) *dist = d;
    if (d0 - d < minStep) return false; // к панели не приблизился (ведут вдоль Dock или назад)
    if (d <= 0) {
        // Уже на уровне панели (в зазоре сбоку от неё) — засчитывается, если напротив неё с запасом
        return edge == DockEdge::Bottom ? p.x >= c1x && p.x <= c2x : p.y >= c1y && p.y <= c2y;
    }
    // Точка в треугольнике: по одну сторону от всех трёх рёбер
    auto side = [](float ax, float ay, float bx, float by, float px, float py) { return (bx - ax) * (py - ay) - (by - ay) * (px - ax); };
    const float ax = (float)apex.x, ay = (float)apex.y, px = (float)p.x, py = (float)p.y;
    const float s1 = side(ax, ay, c1x, c1y, px, py), s2 = side(c1x, c1y, c2x, c2y, px, py), s3 = side(c2x, c2y, ax, ay, px, py);
    const bool neg = s1 < 0 || s2 < 0 || s3 < 0, pos = s1 > 0 || s2 > 0 || s3 > 0;
    return !(neg && pos);
}

void WindowPreview::open(const std::vector<HWND>& windows, const std::wstring& appName, const IconImage& icon, POINT anchor,
                         const MonitorInfo& monitor, Backdrop* backdrop, DockEdge edge) {
    const auto& wp = env_.cfg->theme().windowPreview;
    const auto& mo = env_.cfg->motion().dock;
    std::vector<HWND> list;
    for (HWND w : windows)
        if (IsWindow(w)) list.push_back(w);
    if ((int)list.size() > wp.maxCards) list.resize(wp.maxCards);
    if (list.empty()) {
        hide();
        return;
    }
    const bool wasOpen = isOpen();
    const bool sameApp = wasOpen && appName == appName_ && edge == edge_;
    const bool sameWindows = wasOpen && list == shownWindows_;
    // Полоса остаётся, пока панель открыта у того же края того же монитора (подрос значок под курсором — не повод)
    const bool keepBand = wasOpen && edge == edge_ && monitor.handle == monitor_.handle;

    // Карточки: у тех же окон — та же картинка и то же наведение (без мигания, когда список меняется на месте)
    std::vector<Card> next;
    next.reserve(list.size());
    for (HWND w : list) {
        Card c;
        for (Card& old : cards_)
            if (old.hwnd == w) c = std::move(old);
        c.hwnd = w;
        wchar_t t[256] = {};
        GetWindowTextW(w, t, (int)std::size(t));
        c.title = t[0] ? t : appName;
        c.minimized = IsIconic(w) != FALSE;
        const RECT r = windowVisibleRect(w, c.minimized);
        if (r.right > r.left && r.bottom > r.top) c.aspect = std::clamp((float)(r.right - r.left) / (float)(r.bottom - r.top), 0.2f, 5.0f);
        if (!c.minimized && captures_) captures_->want(w);
        next.push_back(std::move(c));
    }
    cards_ = std::move(next);
    shownWindows_ = list;
    if (!sameApp || iconImage_.width != icon.width) {
        iconImage_ = icon;
        iconDirty_ = true;
    }
    appName_ = appName;
    anchor_ = anchor;
    edge_ = edge;
    for (Card& c : cards_) {
        refreshPicture(c);
        c.lift.setEpsilon(0.002);
    }

    prepareFor(monitor);
    label_ = design().font(wp.labelSize, scale(), DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Center);
    // Полоса над Dock — окно панели. Её толщина — панель без уменьшения: у любой программы панель в неё помещается, и к
    // соседнему значку стекло переезжает внутри того же окна
    const float P = pt(wp.padding), cp = pt(wp.cellPadding), labelBlock = pt(wp.labelGap) + pt(wp.labelHeight);
    const int margin = (int)std::round(pt(wp.screenMargin)), gap = (int)std::round(pt(wp.gapToDock));
    const RECT& wa = monitor.work;
    RECT band{};
    if (edge == DockEdge::Bottom) {
        const int h = (int)std::ceil(2 * P + 2 * cp + pt(wp.pictureHeight) + labelBlock);
        band = RECT{wa.left + margin, anchor.y - gap - h, wa.right - margin, anchor.y - gap};
    } else {
        const int w = (int)std::ceil(2 * P + 2 * cp + pt(wp.pictureWidth));
        const int x = edge == DockEdge::Left ? anchor.x + gap : anchor.x - gap - w;
        band = RECT{x, wa.top + margin, x + w, wa.bottom - margin};
    }
    if (!keepBand) band_ = band;
    layout();
    const Geometry g = target();
    for (Spring* s : {&gx_, &gy_, &gw_, &gh_}) s->setEpsilon(0.05);
    fade_.setEpsilon(0.002);
    if (!keepBand) {
        previewBackdrop_ = backdrop;
        cornerExponent_ = wp.cornerExponent;
        gx_.snap(g.x);
        gy_.snap(g.y);
        gw_.snap(g.w);
        gh_.snap(g.h);
        fade_.snap(1);
        show(band_, monitor, backdrop);
    } else {
        // К соседнему значку — переездом и сменой размера, окна другой программы проявляются
        gx_.setTarget(g.x, mo.previewMorph);
        gy_.setTarget(g.y, mo.previewMorph);
        gw_.setTarget(g.w, mo.previewMorph);
        gh_.setTarget(g.h, mo.previewMorph);
        if (!sameApp) {
            fade_.snap(0);
            fade_.setTarget(1, mo.previewFade);
        }
    }
    if (!sameWindows) {
        hover_ = pressed_ = -1;
        closeHover_ = closePressed_ = false;
        for (Card& c : cards_) c.lift.setTarget(0, mo.previewLift);
    }
    updateHitRegion();
    invalidate();
}

// Строка (Dock внизу): картинки одной высоты, ширина — по пропорциям окна; столбец (Dock сбоку): одной ширины. Ячейка —
// картинка с полем cellPadding и подпись под ней; панель — ячейки с полем padding. Не помещается — картинки мельче
void WindowPreview::layout() {
    const auto& wp = env_.cfg->theme().windowPreview;
    const bool row = edge_ == DockEdge::Bottom;
    const int n = (int)cards_.size();
    const float P = pt(wp.padding), cp = pt(wp.cellPadding), g = pt(wp.gap), labelBlock = pt(wp.labelGap) + pt(wp.labelHeight);
    const float bandLen = row ? (float)(band_.right - band_.left) : (float)(band_.bottom - band_.top);
    auto shapeOf = [&](const Card& c) { return std::clamp(c.aspect, wp.minAspect, wp.maxAspect); };
    float sum = 0; // длина всех картинок вдоль панели при k = 1
    for (const Card& c : cards_) sum += row ? pt(wp.pictureHeight) * shapeOf(c) : pt(wp.pictureWidth) / shapeOf(c);
    const float fixed = 2 * P + (n - 1) * g + n * (row ? 2 * cp : 2 * cp + labelBlock);
    k_ = std::clamp((bandLen - fixed) / std::max(1.0f, sum), wp.minScale, 1.0f);
    float at = P;
    for (Card& c : cards_) {
        if (row) {
            const float h = std::round(pt(wp.pictureHeight) * k_), w = std::round(h * shapeOf(c));
            c.cell = RectF{at, P, w + 2 * cp, h + 2 * cp + labelBlock};
            at += c.cell.w + g;
        } else {
            const float w = std::round(pt(wp.pictureWidth) * k_), h = std::round(w / shapeOf(c));
            c.cell = RectF{P, at, w + 2 * cp, h + 2 * cp + labelBlock};
            at += c.cell.h + g;
        }
        c.picture = RectF{c.cell.x + cp, c.cell.y + cp, c.cell.w - 2 * cp, c.cell.h - 2 * cp - labelBlock};
    }
    float extent = 0;
    for (const Card& c : cards_) extent = std::max(extent, row ? c.cell.bottom() : c.cell.right());
    layoutW_ = row ? at - g + P : extent + P;
    layoutH_ = row ? extent + P : at - g + P;
}

// Над значком: середина панели — над ним, но не за краем экрана; к Dock — вплотную к краю полосы
WindowPreview::Geometry WindowPreview::target() const {
    const float bw = (float)(band_.right - band_.left), bh = (float)(band_.bottom - band_.top);
    Geometry g{0, 0, layoutW_, layoutH_};
    if (edge_ == DockEdge::Bottom) {
        g.x = std::clamp((float)(anchor_.x - band_.left) - layoutW_ / 2, 0.0f, std::max(0.0f, bw - layoutW_));
        g.y = bh - layoutH_;
    } else {
        g.y = std::clamp((float)(anchor_.y - band_.top) - layoutH_ / 2, 0.0f, std::max(0.0f, bh - layoutH_));
        g.x = edge_ == DockEdge::Left ? 0 : bw - layoutW_;
    }
    return g;
}

// Появление — из значка: середина края панели, обращённого к Dock
D2D1::Matrix3x2F WindowPreview::appearTransform(float a) const {
    const float k = (float)env_.cfg->motion().controlCenter.appearScale;
    const float s = k + (1.0f - k) * a;
    const float x = (float)gx_.value(), y = (float)gy_.value(), w = (float)gw_.value(), h = (float)gh_.value();
    const D2D1_POINT_2F p = edge_ == DockEdge::Left    ? D2D1::Point2F(x, y + h / 2)
                            : edge_ == DockEdge::Right ? D2D1::Point2F(x + w, y + h / 2)
                                                       : D2D1::Point2F(x + w / 2, y + h);
    return D2D1::Matrix3x2F::Scale(s, s, p) * D2D1::Matrix3x2F::Translation(margin(), margin());
}

RectF WindowPreview::glassRect(float a) const {
    const D2D1::Matrix3x2F m = appearTransform(a) * D2D1::Matrix3x2F::Translation(-margin(), -margin());
    const D2D1_POINT_2F p0 = m.TransformPoint(D2D1::Point2F((float)gx_.value(), (float)gy_.value()));
    const D2D1_POINT_2F p1 = m.TransformPoint(D2D1::Point2F((float)(gx_.value() + gw_.value()), (float)(gy_.value() + gh_.value())));
    return RectF{p0.x, p0.y, p1.x - p0.x, p1.y - p0.y};
}

// Ячейки разложены под целевой размер; пока стекло переезжает — по его середине, прижаты к стороне Dock
D2D1_POINT_2F WindowPreview::panelOrigin() const {
    const float x = (float)gx_.value(), y = (float)gy_.value(), w = (float)gw_.value(), h = (float)gh_.value();
    if (edge_ == DockEdge::Bottom) return D2D1::Point2F(x + (w - layoutW_) / 2, y + h - layoutH_);
    return D2D1::Point2F(edge_ == DockEdge::Left ? x : x + w - layoutW_, y + (h - layoutH_) / 2);
}

bool WindowPreview::refreshPicture(Card& c) {
    if (c.minimized) {
        // Свёрнутое: кадр, с которым оно ушло в Dock (нет — карточка со значком)
        if (c.bitmap || !minimizedPicture_ || !env_.dev) return false;
        ComPtr<ID3D11Texture2D> tex;
        RECT crop{};
        if (minimizedPicture_(c.hwnd, tex, crop)) c.bitmap = croppedBitmap(*env_.dev, tex.Get(), crop);
        return (bool)c.bitmap;
    }
    WindowCapture* cap = captures_ ? captures_->get(c.hwnd) : nullptr;
    if (!cap || !cap->texture() || cap->frameCount() == c.frames || !env_.dev) return false;
    RECT wr{}, vis = windowVisibleRect(c.hwnd, false);
    GetWindowRect(c.hwnd, &wr);
    ComPtr<ID3D11Texture2D> tex;
    RECT crop{};
    if (!captures_->copyFrame(c.hwnd, wr, vis, vis, tex, crop)) return false;
    auto bmp = croppedBitmap(*env_.dev, tex.Get(), crop);
    if (!bmp) return false;
    c.bitmap = std::move(bmp);
    c.frames = cap->frameCount();
    return true;
}

std::vector<HWND> WindowPreview::liveWindows() const {
    std::vector<HWND> out;
    if (!visible()) return out;
    for (const Card& c : cards_)
        if (!c.minimized) out.push_back(c.hwnd);
    return out;
}

// Живые картинки: не чаще refreshMs — окно с видео не гоняет стекло на частоте монитора; последний кадр не теряется
void WindowPreview::framesArrived() {
    if (!isOpen()) return;
    const ULONGLONG now = GetTickCount64(), every = (ULONGLONG)env_.cfg->theme().windowPreview.refreshMs;
    if (now - lastRefresh_ < every) {
        if (!refreshQueued_ && inputWindow()) {
            SetTimer(inputWindow(), kTimerRefresh, (UINT)(every - (now - lastRefresh_)), nullptr);
            refreshQueued_ = true;
        }
        return;
    }
    lastRefresh_ = now;
    bool any = false;
    for (Card& c : cards_) any |= refreshPicture(c);
    if (any) invalidate();
}

void WindowPreview::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float a) {
    const auto& wp = env_.cfg->theme().windowPreview;
    const float k = (float)env_.cfg->motion().controlCenter.appearScale;
    const float s = k + (1.0f - k) * a;
    // Концентрично: угол картинки + поле ячейки + поле панели (как у переключателя программ)
    const float radius = pt(wp.pictureRadius + wp.cellPadding + wp.padding) * s;
    glassShape(rtv, w, h, bg, env_.cfg->switcherGlass(), glassRect(a), radius, a, a);
}

// Прямо по стеклу и без пересчёта цвета: осветление ячейки под курсором (сложение, как у переключателя программ) и
// картинки окон — это пиксели самих окон, они уже в цветах экрана
void WindowPreview::drawOverGlass(ID2D1DeviceContext* d2d, float a) {
    const auto& wp = env_.cfg->theme().windowPreview;
    const Palette& pal = env_.cfg->palette();
    const float alpha = a * (float)std::clamp(fade_.value(), 0.0, 1.0);
    if (alpha <= 0.002f) return;
    d2d->SetTransform(appearTransform(a));
    const D2D1_POINT_2F o = panelOrigin();
    const D2D1_RECT_F clip = D2D1::RectF((float)gx_.value(), (float)gy_.value(), (float)(gx_.value() + gw_.value()), (float)(gy_.value() + gh_.value()));
    d2d->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    const float cellR = pt(wp.pictureRadius + wp.cellPadding);
    for (const Card& c : cards_) {
        const float hl = (float)std::clamp(c.lift.value(), 0.0, 1.0);
        if (hl <= 0.002f) continue;
        const RectF r = moved(c.cell, o);
        ComPtr<ID2D1PathGeometry> shape = makeContinuousRect(env_.dev->d2dFactory.Get(), D2D1::RectF(r.x, r.y, r.right(), r.bottom()), cellR, wp.cornerExponent);
        if (!shape) continue;
        brush_->SetColor(D2D1::ColorF(1, 1, 1, wp.highlight * hl * alpha));
        d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
        d2d->FillGeometry(shape.Get(), brush_.Get());
        d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    }
    const float lift = (float)env_.cfg->motion().dock.previewLiftScale - 1.0f;
    const bool dark = env_.cfg->isDark();
    for (const Card& c : cards_) {
        const RectF r = grown(moved(c.picture, o), 1.0f + lift * (float)std::clamp(c.lift.value(), 0.0, 1.0));
        const float radius = pt(wp.pictureRadius) * std::max(0.6f, k_);
        const float op = alpha * (c.minimized ? wp.minimizedOpacity : 1.0f);
        // Мягкая тень, как у окон в «Показать все окна»: несколько расширяющихся слоёв, чуть ниже картинки
        const float sh = pt(wp.shadowSize);
        for (int i = 1; i <= 5; ++i) {
            const float d = sh * i / 5.0f;
            brush_->SetColor(D2D1::ColorF(0, 0, 0, wp.shadowOpacity * op / 5.0f * (1.0f - (i - 1) / 5.0f)));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.x - d, r.y - d + sh * 0.3f, r.right() + d, r.bottom() + d + sh * 0.3f),
                                                        radius + d, radius + d),
                                      brush_.Get());
        }
        const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(toD2D(r), radius, radius);
        if (c.bitmap) {
            // Окно уже или шире пределов — середина окна, без растяжения
            const D2D1_SIZE_F bs = c.bitmap->GetSize();
            const float want = r.w / std::max(1.0f, r.h);
            D2D1_RECT_F src = D2D1::RectF(0, 0, bs.width, bs.height);
            if (bs.width / std::max(1.0f, bs.height) > want) {
                const float sw = bs.height * want;
                src.left = (bs.width - sw) / 2;
                src.right = src.left + sw;
            } else {
                const float shh = bs.width / std::max(0.01f, want);
                src.top = 0; // высокое окно — его верх: заголовок и начало содержимого
                src.bottom = shh;
            }
            ComPtr<ID2D1RoundedRectangleGeometry> geo;
            env_.dev->d2dFactory->CreateRoundedRectangleGeometry(rr, &geo);
            if (geo) d2d->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), geo.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE), nullptr);
            d2d->DrawBitmap(c.bitmap.Get(), toD2D(r), op, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, &src);
            if (geo) d2d->PopLayer();
        } else {
            // Картинки нет (захват ещё не прислал кадр, свёрнутое без кадра) — карточка цвета окон, значок — в drawContent
            Color bg = pal.windowBackground;
            bg.a *= op;
            brush_->SetColor(toD2D(bg));
            d2d->FillRoundedRectangle(rr, brush_.Get());
        }
        // Светлый (в светлом оформлении — тёмный) контур в пиксель — край окна на стекле не расплывается
        brush_->SetColor(dark ? D2D1::ColorF(1, 1, 1, wp.outline * op) : D2D1::ColorF(0, 0, 0, wp.outline * op));
        const float hw = 0.5f * std::max(1.0f, pt(1));
        d2d->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.x + hw, r.y + hw, r.right() - hw, r.bottom() - hw), radius - hw, radius - hw),
                                  brush_.Get(), 2 * hw);
    }
    d2d->PopAxisAlignedClip();
}

void WindowPreview::drawContent(ID2D1DeviceContext* d2d, float a) {
    const auto& wp = env_.cfg->theme().windowPreview;
    const Palette& pal = env_.cfg->palette();
    if (iconDirty_) {
        iconDirty_ = false;
        icon_.Reset();
        if (iconImage_.valid())
            d2d->CreateBitmap(D2D1::SizeU(iconImage_.width, iconImage_.height), iconImage_.pixels.data(), iconImage_.width * 4,
                              D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &icon_);
    }
    const float alpha = a * (float)std::clamp(fade_.value(), 0.0, 1.0);
    if (alpha <= 0.002f) return;
    d2d->SetTransform(appearTransform(a));
    const D2D1_POINT_2F o = panelOrigin();
    const D2D1_RECT_F clip = D2D1::RectF((float)gx_.value(), (float)gy_.value(), (float)(gx_.value() + gw_.value()), (float)(gy_.value() + gh_.value()));
    d2d->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
    const float lift = (float)env_.cfg->motion().dock.previewLiftScale - 1.0f;
    const float cp = pt(wp.cellPadding);
    for (int i = 0; i < (int)cards_.size(); ++i) {
        const Card& c = cards_[i];
        const float hl = (float)std::clamp(c.lift.value(), 0.0, 1.0);
        const RectF pic = moved(c.picture, o);
        // Значок программы на карточке без картинки
        if (!c.bitmap && icon_) {
            const float side = std::min(pic.w, pic.h) * env_.cfg->theme().dock.thumbnailPlaceholderIcon;
            d2d->DrawBitmap(icon_.Get(), D2D1::RectF(pic.cx() - side / 2, pic.cy() - side / 2, pic.cx() + side / 2, pic.cy() + side / 2),
                            alpha * (c.minimized ? wp.minimizedOpacity : 1.0f), D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
        // Заголовок окна — под картинкой, по середине ячейки; у окна под курсором — ярче
        Color tc = pal.menuText;
        tc.a *= alpha * (wp.labelDim + (1.0f - wp.labelDim) * hl);
        brush_->SetColor(toD2D(tc));
        const float top = pic.bottom() + pt(wp.labelGap);
        design().drawTextRaw(d2d, label_, c.title, D2D1::RectF(pic.x - cp * 0.5f, top, pic.right() + cp * 0.5f, top + pt(wp.labelHeight)), brush_.Get());
        // «×» — в левом верхнем углу подросшей картинки, как у Mac; кружок и крестик — как у закреплённого снимка
        if (i == hover_ && hl > 0.01f) {
            const RectF big = grown(pic, 1.0f + lift * hl);
            const float cs = pt(wp.closeSize);
            const RectF cr{big.x + cs * 0.25f - cs / 2, big.y + cs * 0.25f - cs / 2, cs, cs};
            Color bg = pal.pinBar;
            bg.a *= alpha * hl * (closePressed_ ? 1.0f : closeHover_ ? 1.0f : 0.88f);
            brush_->SetColor(toD2D(bg));
            const float grow = closeHover_ ? 1.08f : 1.0f;
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cr.cx(), cr.cy()), cr.w / 2 * grow, cr.h / 2 * grow), brush_.Get());
            Color fg = pal.label;
            fg.a *= alpha * hl;
            brush_->SetColor(toD2D(fg));
            design().drawSymbol(d2d, "xmark", D2D1::Point2F(cr.cx(), cr.cy()), pt(wp.closeSymbol), brush_.Get(), DWRITE_FONT_WEIGHT_BOLD);
        }
    }
    d2d->PopAxisAlignedClip();
    d2d->SetTransform(D2D1::Matrix3x2F::Translation(margin(), margin()));
}

std::vector<RECT> WindowPreview::hitRects() {
    return {RECT{(LONG)std::floor(gx_.value()), (LONG)std::floor(gy_.value()), (LONG)std::ceil(gx_.value() + gw_.value()),
                 (LONG)std::ceil(gy_.value() + gh_.value())}};
}

bool WindowPreview::tickContent(double dt) {
    bool moving = false, geometry = false;
    for (Spring* s : {&gx_, &gy_, &gw_, &gh_}) geometry |= s->step(dt);
    moving |= geometry;
    moving |= fade_.step(dt);
    for (Card& c : cards_) moving |= c.lift.step(dt);
    if (geometry) updateHitRegion();
    // Панель ушла совсем — картинки больше не нужны
    if (!isOpen() && appear_.value() <= 0.002 && !cards_.empty()) {
        cards_.clear();
        shownWindows_.clear();
        if (captures_) captures_->requestPrune();
    }
    return moving;
}

void WindowPreview::onHide() {
    if (HWND h = inputWindow()) {
        KillTimer(h, kTimerClose);
        KillTimer(h, kTimerRefresh);
    }
    refreshQueued_ = false;
    closePending_ = false;
    dockHover_ = selfHover_ = false;
    hover_ = pressed_ = -1;
}

RectF WindowPreview::closeRect(const Card& c) const {
    const auto& wp = env_.cfg->theme().windowPreview;
    const float cs = pt(wp.closeSize);
    const RectF big = grown(c.picture, (float)env_.cfg->motion().dock.previewLiftScale);
    // Попадание — чуть шире кружка (мелкую цель легко промахнуть)
    return inflated(RectF{big.x + cs * 0.25f - cs / 2, big.y + cs * 0.25f - cs / 2, cs, cs}, pt(2));
}

int WindowPreview::cardAt(POINT p) const {
    const D2D1_POINT_2F o = panelOrigin();
    for (int i = 0; i < (int)cards_.size(); ++i)
        if (moved(cards_[i].cell, o).contains((float)p.x, (float)p.y)) return i;
    return -1;
}

void WindowPreview::setDockHover(bool on) {
    dockHover_ = on;
    if (on && inputWindow()) {
        KillTimer(inputWindow(), kTimerClose);
        closePending_ = false;
    }
    scheduleClose();
}

void WindowPreview::scheduleClose() {
    if (!isOpen() || dockHover_ || selfHover_ || !inputWindow()) return;
    GetCursorPos(&closeFrom_);
    closeSince_ = GetTickCount64();
    closePending_ = true;
    SetTimer(inputWindow(), kTimerClose, (UINT)std::lround(env_.cfg->motion().dock.previewCloseDelay * 1000), nullptr);
}

RECT WindowPreview::screenRect() const {
    if (!isOpen()) return RECT{};
    const RECT& c = contentRect();
    return RECT{c.left + (LONG)std::floor(gx_.target()), c.top + (LONG)std::floor(gy_.target()),
                c.left + (LONG)std::ceil(gx_.target() + gw_.target()), c.top + (LONG)std::ceil(gy_.target() + gh_.target())};
}

void WindowPreview::onTimer(UINT_PTR id) {
    if (id == kTimerRefresh) {
        KillTimer(inputWindow(), kTimerRefresh);
        refreshQueued_ = false;
        lastRefresh_ = 0;
        framesArrived();
        return;
    }
    if (id != kTimerClose) return;
    KillTimer(inputWindow(), kTimerClose);
    if (dockHover_ || selfHover_ || pressed_ >= 0 || !closePending_) return;
    // Курсор ушёл из Dock, но идёт к панели (наискосок, через зазор) — подождать ещё, пока приближается (не дольше aimMax)
    const auto& mo = env_.cfg->motion().dock;
    const auto& wp = env_.cfg->theme().windowPreview;
    POINT p{};
    GetCursorPos(&p);
    if (GetTickCount64() - closeSince_ < (ULONGLONG)(mo.previewAimMax * 1000) &&
        aimsAt(closeFrom_, p, screenRect(), edge_, pt(wp.aimSlack), pt(wp.aimStep))) {
        closeFrom_ = p;
        SetTimer(inputWindow(), kTimerClose, (UINT)std::lround(mo.previewAimHold * 1000), nullptr);
        TLOG("window panel: the pointer left the Dock towards it - waits");
        return;
    }
    closePending_ = false;
    TLOG("window panel: closes (the pointer left the icon and the panel)");
    hide();
}

void WindowPreview::closeWindow(int index) {
    if (index < 0 || index >= (int)cards_.size()) return;
    HWND w = cards_[index].hwnd;
    // Как «Закрыть окно» у панели задач Windows: программа сама решает (может спросить, сохранить ли)
    PostMessageW(w, WM_SYSCOMMAND, SC_CLOSE, 0);
    std::vector<HWND> rest;
    for (const Card& c : cards_)
        if (c.hwnd != w) rest.push_back(c.hwnd);
    if (rest.empty()) {
        hide();
        return;
    }
    const std::wstring name = appName_;
    const IconImage icon = iconImage_;
    const MonitorInfo monitor = monitor_;
    open(rest, name, icon, anchor_, monitor, previewBackdrop_, edge_); // остальные съезжаются, панель сужается пружиной
}

void WindowPreview::onMouse(UINT msg, POINT p) {
    const auto& lift = env_.cfg->motion().dock.previewLift;
    auto setHover = [&](int h, bool onClose) {
        if (h == hover_ && onClose == closeHover_) return;
        hover_ = h;
        closeHover_ = onClose;
        for (int i = 0; i < (int)cards_.size(); ++i) cards_[i].lift.setTarget(i == h ? 1.0 : 0.0, lift);
        invalidate();
    };
    const D2D1_POINT_2F o = panelOrigin();
    auto onCloseOf = [&](int i) { return i >= 0 && moved(closeRect(cards_[i]), o).contains((float)p.x, (float)p.y); };
    switch (msg) {
    case WM_MOUSELEAVE:
        selfHover_ = false;
        if (pressed_ < 0) setHover(-1, false);
        scheduleClose();
        break;
    case WM_MOUSEMOVE: {
        selfHover_ = true;
        KillTimer(inputWindow(), kTimerClose);
        closePending_ = false;
        int h = cardAt(p);
        // «×» торчит из угла картинки за ячейку — он всё равно её
        if (h < 0 && hover_ >= 0 && onCloseOf(hover_)) h = hover_;
        setHover(h, h >= 0 && onCloseOf(h));
        break;
    }
    case WM_LBUTTONDOWN:
        pressed_ = hover_ >= 0 && onCloseOf(hover_) ? hover_ : cardAt(p);
        closePressed_ = pressed_ >= 0 && onCloseOf(pressed_);
        invalidate();
        break;
    case WM_LBUTTONUP: {
        int idx = cardAt(p);
        if (pressed_ >= 0 && onCloseOf(pressed_)) idx = pressed_;
        const bool onClose = onCloseOf(idx);
        const int was = pressed_;
        const bool wasClose = closePressed_;
        pressed_ = -1;
        closePressed_ = false;
        if (idx >= 0 && idx == was) {
            if (wasClose && onClose) {
                closeWindow(idx);
            } else if (!wasClose) {
                HWND w = cards_[idx].hwnd;
                hide();
                activateWindow(w); // свёрнутое — разворачивается (из миниатюры — обратным «Джинном»)
            }
        }
        invalidate();
        break;
    }
    }
}

} // namespace tahoe
