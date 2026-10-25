#include "ui/AppSwitcher.h"
#include "design/Design.h"
#include "render/Draw2D.h"

namespace tahoe {

namespace {
double smoothstep01(double x) {
    x = std::clamp(x, 0.0, 1.0);
    return x * x * (3 - 2 * x);
}
} // namespace

AppSwitcher::AppSwitcher() {
    dismissOnOutsideClick = false; // закрывается выбором (Alt отпустили), Esc или нажатием на значок
    windowTitle = L"Переключатель программ";
}

float AppSwitcher::fit(const MonitorInfo& monitor, size_t count) const {
    const auto& t = env_.cfg->theme().appSwitcher;
    const float s = env_.cfg->scaleFor(monitor.scale);
    const float monW = (float)(monitor.rect.right - monitor.rect.left) / s;
    const float n = (float)std::max<size_t>(1, count);
    const float need = n * t.cell + (n - 1) * t.gap;
    const float avail = monW - 2 * (t.screenMargin + t.padding);
    if (need <= avail || need <= 0) return 1;
    return std::max(t.minCell / t.cell, avail / need);
}

float AppSwitcher::squircleFor(const MonitorInfo& monitor, size_t count) const {
    const auto& t = env_.cfg->theme().appSwitcher;
    return t.icon * env_.cfg->theme().dock.appleIconFraction * fit(monitor, count) * env_.cfg->scaleFor(monitor.scale);
}

void AppSwitcher::begin(std::vector<App> apps, const MonitorInfo& monitor, Backdrop* backdrop, int dir) {
    if (state_ != State::Idle) {
        step(dir);
        return;
    }
    const bool stillVisible = fading_;
    apps_ = std::move(apps);
    target_ = monitor;
    backdrop_ = backdrop;
    const int n = (int)apps_.size();
    // [M] Первое нажатие выбирает следующую программу — ту, где были до текущей
    sel_ = n > 1 ? (dir < 0 ? n - 1 : 1) : 0;
    fading_ = false;
    fadeT_ = 0;
    pendingFor_ = 0;
    pressCell_ = -1;
    state_ = State::Pending;
    if (stillVisible) showPanel(); // панель ещё гасла — сразу снова целиком
    invalidate();
}

void AppSwitcher::step(int dir) {
    if (state_ == State::Idle || apps_.empty()) return;
    const int n = (int)apps_.size();
    sel_ = ((sel_ + dir) % n + n) % n;
    if (state_ == State::Pending) showPanel(); // листают — значит, выбирают глазами
    invalidate();
}

void AppSwitcher::finish(bool activate) {
    if (state_ == State::Idle) return;
    const bool shown = state_ == State::Shown;
    state_ = State::Idle;
    if (activate && selected() && onActivate) {
        const App chosen = *selected(); // обработчик может пересобрать список
        onActivate(chosen);
    }
    if (shown) {
        fading_ = true;
        fadeT_ = 0;
    }
    invalidate();
}

void AppSwitcher::refresh(std::vector<App> apps) {
    if (state_ == State::Idle) return;
    HWND selWin = selected() && !selected()->windows.empty() ? selected()->windows.front() : nullptr;
    const bool selFinder = selected() && selected()->finder;
    apps_ = std::move(apps);
    if (apps_.empty()) {
        finish(false);
        return;
    }
    int found = -1;
    for (int i = 0; i < (int)apps_.size() && found < 0; ++i) {
        const App& a = apps_[i];
        if ((selFinder && a.finder) || (selWin && std::find(a.windows.begin(), a.windows.end(), selWin) != a.windows.end())) found = i;
    }
    // Выбранная закрылась (Q) — выбор остаётся на том же месте, то есть на следующей
    sel_ = found >= 0 ? found : std::clamp(sel_, 0, (int)apps_.size() - 1);
    if (state_ == State::Shown) showPanel(); // ширина панели — по числу программ
    invalidate();
}

void AppSwitcher::showPanel() {
    const auto& t = env_.cfg->theme().appSwitcher;
    k_ = fit(target_, apps_.size());
    const float s = env_.cfg->scaleFor(target_.scale);
    const float n = (float)std::max<size_t>(1, apps_.size());
    // [M] Поля 28 со всех сторон, подпись выбранной — в нижнем поле
    const float wPt = 2 * t.padding + n * t.cell * k_ + (n - 1) * t.gap * k_;
    const float hPt = 2 * t.padding + t.cell * k_;
    const int w = (int)std::lround(wPt * s), h = (int)std::lround(hPt * s);
    // [M] По центру экрана — монитора целиком, а не рабочей области
    const RECT& m = target_.rect;
    const int left = m.left + (m.right - m.left - w) / 2, top = m.top + (m.bottom - m.top - h) / 2;
    cornerExponent_ = t.cornerExponent;
    show(RECT{left, top, left + w, top + h}, target_, backdrop_);
    appear_.snap(1); // [M] сразу целиком: без проявления и масштаба
    state_ = State::Shown;
    GetCursorPos(&mouse_); // выбор наведением — только когда мышь двигают, а не когда панель появилась под курсором
    invalidate();
}

double AppSwitcher::fadeOpacity() const {
    if (!fading_) return 1.0;
    // [M] rec23: гаснет за ~0.21 с, медленно в начале и в конце (smoothstep) — как анимация Core Animation, а не пружина
    const double T = std::max(0.01, env_.cfg->motion().appSwitcher.fadeOut);
    return 1.0 - smoothstep01(fadeT_ / T);
}

bool AppSwitcher::tickContent(double dt) {
    if (state_ == State::Pending) {
        pendingFor_ += dt;
        if (pendingFor_ >= env_.cfg->motion().appSwitcher.showDelay) showPanel();
        return true;
    }
    if (fading_) {
        fadeT_ += dt;
        if (fadeT_ >= env_.cfg->motion().appSwitcher.fadeOut) {
            fading_ = false;
            hide(false);
            return false;
        }
        return true;
    }
    return false;
}

RectF AppSwitcher::cellRect(int i) const {
    const auto& t = env_.cfg->theme().appSwitcher;
    const float cell = pt(t.cell * k_), gap = pt(t.gap * k_), pad = pt(t.padding);
    return RectF{pad + i * (cell + gap), pad, cell, cell};
}

RectF AppSwitcher::testCellRect(int i) const {
    const RectF r = cellRect(i);
    const float s = scale();
    return RectF{r.x / s, r.y / s, r.w / s, r.h / s};
}

int AppSwitcher::cellAt(POINT local) const {
    const auto& t = env_.cfg->theme().appSwitcher;
    const float half = pt(t.gap * k_) * 0.5f;
    const RECT& c = contentRect();
    const float H = (float)(c.bottom - c.top);
    // Ячейка с половинами промежутков и на всю высоту панели — проще попасть
    for (int i = 0; i < (int)apps_.size(); ++i) {
        const RectF r = cellRect(i);
        if (local.x >= r.x - half && local.x < r.right() + half && local.y >= 0 && local.y < H) return i;
    }
    return -1;
}

std::vector<RECT> AppSwitcher::hitRects() {
    const RECT& c = contentRect();
    return {RECT{0, 0, c.right - c.left, c.bottom - c.top}};
}

void AppSwitcher::onMouse(UINT msg, POINT local) {
    if (state_ != State::Shown) return;
    if (msg == WM_MOUSEMOVE) {
        const RECT& c = contentRect();
        const POINT screen{local.x + c.left, local.y + c.top};
        const bool moved = screen.x != mouse_.x || screen.y != mouse_.y;
        mouse_ = screen;
        if (!moved && !testEvent()) return;
        const int i = cellAt(local);
        if (i >= 0 && i != sel_) {
            sel_ = i;
            invalidate();
        }
    } else if (msg == WM_LBUTTONDOWN) {
        pressCell_ = cellAt(local);
    } else if (msg == WM_LBUTTONUP) {
        const int i = cellAt(local);
        if (i >= 0 && i == pressCell_) {
            sel_ = i;
            finish(true);
        }
        pressCell_ = -1;
    }
}

void AppSwitcher::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float a) {
    const auto& t = env_.cfg->theme().appSwitcher;
    const RECT& c = contentRect();
    const float W = (float)(c.right - c.left), H = (float)(c.bottom - c.top);
    // [M] Угол панели — поле плюс угол ячейки: концентрично со светлым сквирклом выбранной (62 = 28 + 34)
    glassShape(rtv, w, h, bg, env_.cfg->switcherGlass(), RectF{0, 0, W, H}, pt(t.padding + t.cellRadius * k_), a * (float)fadeOpacity(), 1.0f);
}

void AppSwitcher::drawOverGlass(ID2D1DeviceContext* d2d, float a) {
    const App* s = selected();
    if (!s) return;
    const auto& t = env_.cfg->theme().appSwitcher;
    const float op = a * (float)fadeOpacity();
    if (op <= 0.002f) return;
    // [M] Выбранная ячейка «осветляет» стекло сложением (+~65 из 255 по всем каналам и на розовом, и на синем):
    // сквиркл того же рисунка, что значки, — по ячейке 120, угол 34
    const RectF r = cellRect(sel_);
    ComPtr<ID2D1PathGeometry> shape =
        makeContinuousRect(env_.dev->d2dFactory.Get(), D2D1::RectF(r.x, r.y, r.right(), r.bottom()), pt(t.cellRadius * k_), t.cornerExponent);
    brush_->SetColor(D2D1::ColorF(1, 1, 1, t.highlight * op));
    d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
    d2d->FillGeometry(shape.Get(), brush_.Get());
    d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
}

void AppSwitcher::drawContent(ID2D1DeviceContext* d2d, float a) {
    const auto& t = env_.cfg->theme().appSwitcher;
    const float op = a * (float)fadeOpacity();
    if (op <= 0.002f) return;
    // Значки — плитки Dock, построенные под этот размер: 1:1, по центру ячеек
    for (int i = 0; i < (int)apps_.size(); ++i) {
        const App& app = apps_[i];
        if (!app.tile) continue;
        const RectF c = cellRect(i);
        const D2D1_SIZE_U px = app.tile->GetPixelSize();
        const float w = (float)px.width, h = (float)px.height;
        const float x = std::round(c.cx() - w * 0.5f), y = std::round(c.cy() - h * 0.5f);
        d2d->DrawBitmap(app.tile.Get(), D2D1::RectF(x, y, x + w, y + h), op, D2D1_INTERPOLATION_MODE_LINEAR, nullptr);
    }
    // [M] Подпись выбранной: 13 pt полужирным, белая, по центру под ячейкой, базовая линия — на 16 pt ниже неё
    const App* s = selected();
    if (!s || s->name.empty()) return;
    const RectF c = cellRect(sel_);
    const RECT& cr = contentRect();
    const float W = (float)(cr.right - cr.left);
    Font f = design().font(t.labelSize, scale(), DWRITE_FONT_WEIGHT_SEMI_BOLD);
    const float boxW = W - pt(t.padding);
    auto lay = design().layoutRaw(f, s->name, boxW, f.lineHeight * 2); // имя программы — как есть
    if (!lay) return;
    lay->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    lay->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    ComPtr<IDWriteInlineObject> dots;
    env_.dev->dwrite->CreateEllipsisTrimmingSign(f.format.Get(), &dots);
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    lay->SetTrimming(&trim, dots.Get());
    DWRITE_LINE_METRICS lm{};
    UINT32 lines = 0;
    lay->GetLineMetrics(&lm, 1, &lines);
    DWRITE_TEXT_METRICS tm{};
    lay->GetMetrics(&tm);
    // Длинное имя не выходит за панель: середина — под ячейкой, но не ближе половины поля к краю
    const float textW = std::min(tm.width, boxW);
    const float half = pt(t.padding) * 0.5f;
    const float cx = std::clamp(c.cx(), half + textW * 0.5f, W - half - textW * 0.5f);
    brush_->SetColor(D2D1::ColorF(1, 1, 1, op));
    d2d->DrawTextLayout(D2D1::Point2F(cx - boxW * 0.5f, c.bottom() + pt(t.labelBaseline) - (tm.top + lm.baseline)), lay.Get(), brush_.Get());
}

} // namespace tahoe
