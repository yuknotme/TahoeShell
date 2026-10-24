#include "platform/CaptureVisibility.h"
#include "core/Lang.h"
#include "ui/DragGhost.h"
#include "render/Draw2D.h"

namespace tahoe {

namespace {
constexpr wchar_t kGhostClass[] = L"TahoeShell.DragGhost";
}

LRESULT CALLBACK DragGhost::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void DragGhost::init(Device& dev, Config& cfg, std::function<void()> requestFrame) {
    dev_ = &dev;
    cfg_ = &cfg;
    requestFrame_ = std::move(requestFrame);
    labelA_.setEpsilon(0.002);
    dev.d2d->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush_);
}

void DragGhost::ensureWindow(int size) {
    if (!hwnd_) {
        static bool registered = false;
        HINSTANCE inst = GetModuleHandleW(nullptr);
        if (!registered) {
            WNDCLASSEXW wc{sizeof(wc)};
            wc.lpfnWndProc = wndProc;
            wc.hInstance = inst;
            wc.lpszClassName = kGhostClass;
            RegisterClassExW(&wc);
            registered = true;
        }
        hwnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW |
                                    WS_EX_NOACTIVATE,
                                kGhostClass, L"", WS_POPUP, 0, 0, size, size, nullptr, nullptr, inst, nullptr);
        SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);
        capture::protect(hwnd_);
        BOOL noTransitions = TRUE;
        DwmSetWindowAttribute(hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED, &noTransitions, sizeof(noTransitions));
    }
    if (size != size_) {
        size_ = size;
        SetWindowPos(hwnd_, HWND_TOPMOST, 0, 0, size, size, SWP_NOMOVE | SWP_NOACTIVATE);
        if (!surface_.hwnd()) surface_.create(*dev_, hwnd_, size, size);
        else surface_.resize(size, size);
    }
}

void DragGhost::destroy() {
    surface_.destroy();
    if (hwnd_) DestroyWindow(hwnd_);
    hwnd_ = nullptr;
}

void DragGhost::place(POINT c) {
    center_ = c;
    SetWindowPos(hwnd_, HWND_TOPMOST, c.x - size_ / 2, c.y - size_ / 2, 0, 0, SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
}

void DragGhost::begin(ComPtr<ID2D1Bitmap1> tile, float tileSizePx, POINT center, float scale) {
    tile_ = std::move(tile);
    tilePx_ = tileSizePx;
    scale_ = scale;
    labelFormat_ = makeTextFormat(dev_->dwrite.Get(), cfg_->theme().fontFamilies, 13 * scale, DWRITE_FONT_WEIGHT_MEDIUM);
    if (labelFormat_) labelFormat_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    ensureWindow((int)std::ceil(tilePx_ * 2.6f));
    visible_ = true;
    dragging_ = true;
    flying_ = false;
    label_ = false;
    labelA_.snap(0);
    poofTime_ = -1;
    place(center);
    dirty_ = true;
    if (requestFrame_) requestFrame_();
}

void DragGhost::move(POINT center) {
    if (!dragging_) return;
    place(center);
}

void DragGhost::setRemoveLabel(bool show) {
    if (show == label_) return;
    label_ = show;
    labelA_.setTarget(show ? 1 : 0, cfg_->motion().dock.tooltipFade);
    dirty_ = true;
    if (requestFrame_) requestFrame_();
}

void DragGhost::end() {
    dragging_ = false;
    flying_ = false;
    visible_ = false;
    if (hwnd_) ShowWindow(hwnd_, SW_HIDE);
}

void DragGhost::flyTo(POINT target) {
    if (!visible_) return;
    dragging_ = false;
    flying_ = true;
    x_.setEpsilon(0.5);
    y_.setEpsilon(0.5);
    x_.snap(center_.x);
    y_.snap(center_.y);
    // Подпись «Удалить» гаснет: иконку оставили
    if (label_) setRemoveLabel(false);
    retarget(target);
}

void DragGhost::retarget(POINT target) {
    if (!flying_) return;
    const auto& spring = cfg_->motion().dock.flyBack;
    if (x_.target() != target.x || x_.params().response != spring.response) x_.setTarget(target.x, spring);
    if (y_.target() != target.y || y_.params().response != spring.response) y_.setTarget(target.y, spring);
    if (requestFrame_) requestFrame_();
}

void DragGhost::poof(POINT center) {
    dragging_ = false;
    flying_ = false;
    poofTime_ = 0;
    place(center);
    dirty_ = true;
    if (requestFrame_) requestFrame_();
}

bool DragGhost::tick(double dt) {
    if (!visible_) return false;
    bool anim = labelA_.step(dt);
    if (flying_) {
        const bool moving = x_.step(dt) | y_.step(dt);
        place(POINT{(LONG)std::lround(x_.value()), (LONG)std::lround(y_.value())});
        anim |= moving;
    }
    if (poofTime_ >= 0) {
        poofTime_ += dt;
        anim = true;
        if (poofTime_ > cfg_->motion().dock.poofDuration) {
            poofTime_ = -1;
            end();
            return false;
        }
    }
    if (anim) dirty_ = true;
    return anim;
}

void DragGhost::render() {
    if (!visible_ || !dirty_ || !surface_.hwnd() || !surface_.ready()) return;
    dirty_ = false;
    auto* d2d = dev_->d2d.Get();
    surface_.beginFrame();
    d2d->SetTarget(surface_.d2dTarget());
    d2d->BeginDraw();
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    const float c = size_ * 0.5f;
    if (poofTime_ < 0) {
        // Иконка (чуть прозрачнее, как «в руке») и подпись «Убрать» над ней
        if (tile_)
            d2d->DrawBitmap(tile_.Get(), D2D1::RectF(c - tilePx_ / 2, c - tilePx_ / 2, c + tilePx_ / 2, c + tilePx_ / 2), 0.92f,
                            D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr);
        float la = (float)clamp01(labelA_.value());
        if (la > 0.01f && labelFormat_) {
            const std::wstring text = lang::tr(L"Убрать");
            float w = 64 * scale_, h = 22 * scale_;
            float top = c - tilePx_ / 2 - h - 6 * scale_;
            brush_->SetColor(D2D1::ColorF(0.12f, 0.12f, 0.13f, 0.78f * la));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c - w / 2, top, c + w / 2, top + h), h / 2, h / 2), brush_.Get());
            brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.95f * la));
            labelFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            d2d->DrawTextW(text.c_str(), (UINT32)text.size(), labelFormat_.Get(), D2D1::RectF(c - w / 2, top, c + w / 2, top + h), brush_.Get());
        }
    } else {
        // «Пуф»: облачко из нескольких мягких клубов разлетается и тает
        const double dur = std::max(0.05, cfg_->motion().dock.poofDuration);
        float t = (float)std::min(1.0, poofTime_ / dur);
        float ease = 1 - (1 - t) * (1 - t);
        const int puffs = 7;
        for (int i = 0; i < puffs; ++i) {
            float ang = (float)(i * 2 * kPi / puffs + 0.4);
            float dist = tilePx_ * (0.12f + 0.42f * ease);
            float r = tilePx_ * (0.20f + 0.26f * ease) * (i % 2 ? 0.85f : 1.0f);
            D2D1_POINT_2F pc = D2D1::Point2F(c + std::cos(ang) * dist, c + std::sin(ang) * dist * 0.85f);
            D2D1_GRADIENT_STOP gs[2] = {{0, D2D1::ColorF(1, 1, 1, 0.85f * (1 - t))}, {1, D2D1::ColorF(0.85f, 0.86f, 0.9f, 0)}};
            ComPtr<ID2D1GradientStopCollection> stops;
            d2d->CreateGradientStopCollection(gs, 2, &stops);
            ComPtr<ID2D1RadialGradientBrush> rb;
            d2d->CreateRadialGradientBrush(D2D1::RadialGradientBrushProperties(pc, D2D1::Point2F(0, 0), r, r), stops.Get(), &rb);
            if (rb) d2d->FillEllipse(D2D1::Ellipse(pc, r, r), rb.Get());
        }
    }
    d2d->EndDraw();
    d2d->SetTarget(nullptr);
    surface_.present();
}

} // namespace tahoe
