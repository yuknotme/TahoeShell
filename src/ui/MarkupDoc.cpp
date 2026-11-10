#include "ui/MarkupDoc.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "design/Design.h"

namespace tahoe {

namespace {

using Tool = MarkupDoc::Tool;
using BlurKind = MarkupDoc::BlurKind;
using TextStyle = MarkupDoc::TextStyle;

WPARAM g_nextTag = 1;

D2D1_RECT_F norm(D2D1_RECT_F r) {
    return D2D1::RectF(std::min(r.left, r.right), std::min(r.top, r.bottom), std::max(r.left, r.right), std::max(r.top, r.bottom));
}

D2D1_POINT_2F pt2(float x, float y) { return D2D1::Point2F(x, y); }

float dist(D2D1_POINT_2F a, D2D1_POINT_2F b) { return std::hypot(a.x - b.x, a.y - b.y); }

float distToSegment(D2D1_POINT_2F p, D2D1_POINT_2F a, D2D1_POINT_2F b) {
    const float dx = b.x - a.x, dy = b.y - a.y, l2 = dx * dx + dy * dy;
    const float t = l2 > 0 ? std::clamp(((p.x - a.x) * dx + (p.y - a.y) * dy) / l2, 0.0f, 1.0f) : 0.0f;
    return dist(p, pt2(a.x + dx * t, a.y + dy * t));
}

bool inRect(D2D1_POINT_2F p, D2D1_RECT_F r, float pad = 0) {
    r = norm(r);
    return p.x >= r.left - pad && p.x <= r.right + pad && p.y >= r.top - pad && p.y <= r.bottom + pad;
}

float luminance(Color c) { return 0.2126f * c.r + 0.7152f * c.g + 0.0722f * c.b; }

// Контрастный цвет текста на заливке
Color onColor(Color c) { return luminance(c) > 0.6f ? Color{0, 0, 0, 0.88f} : Color{1, 1, 1, 1}; }

bool sameColor(Color a, Color b) { return std::abs(a.r - b.r) + std::abs(a.g - b.g) + std::abs(a.b - b.b) < 0.02f; }

bool strokeTool(Tool t, BlurKind b) { return t == Tool::Pen || t == Tool::Highlighter || (t == Tool::Blur && b == BlurKind::Brush); }

} // namespace

// ───────────────────────────── картинка ─────────────────────────────

void MarkupDoc::setImage(std::vector<uint8_t> bgra, UINT w, UINT h, float scale) {
    pixels_ = std::move(bgra);
    imgW_ = w;
    imgH_ = h;
    scale_ = std::max(0.5f, scale);
    image_.Reset();
    for (auto& b : blurred_) b.Reset();
    reset();
    if (pixels_.empty() || !dev_) return;
    // D2D — премультиплицированная альфа
    std::vector<uint8_t> pm(pixels_);
    for (size_t i = 0; i < pm.size(); i += 4) {
        const uint8_t a = pm[i + 3];
        if (a == 255) continue;
        pm[i] = (uint8_t)(pm[i] * a / 255);
        pm[i + 1] = (uint8_t)(pm[i + 1] * a / 255);
        pm[i + 2] = (uint8_t)(pm[i + 2] * a / 255);
    }
    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    dev_->d2d->CreateBitmap(D2D1::SizeU(imgW_, imgH_), pm.data(), imgW_ * 4, &props, &image_);
}

void MarkupDoc::reset() {
    shapes_.clear();
    undo_.clear();
    redo_.clear();
    selected_ = editing_ = -1;
    grab_ = Grab::None;
    area_ = RECT{};
    tag_ = g_nextTag++; // ответы распознавания и перевода прежнего снимка сюда уже не попадут
    scan_.reset();
    translation_.reset();
    scanning_ = liveText_ = translating_ = showTranslation_ = translateWanted_ = false;
    privacy_ = privacyPending_ = PrivacyLevel::Off;
    textFrom_ = textTo_ = -1;
}

void MarkupDoc::release() {
    reset();
    image_.Reset();
    for (auto& b : blurred_) b.Reset();
    pixels_.clear();
    pixels_.shrink_to_fit();
    imgW_ = imgH_ = 0;
}

void MarkupDoc::changed() {
    if (onChanged) onChanged();
}

// ───────────────────────────── инструмент, цвет, толщина, отмена ─────────────────────────────

float MarkupDoc::widthFor(int i) const {
    const auto& m = cfg_->theme().markup;
    const float w[3] = {m.width1, m.width2, m.width3};
    return pt(w[std::clamp(i, 0, 2)]);
}

void MarkupDoc::setTool(Tool t) {
    finishText();
    tool_ = t;
    if (t != Tool::Select) selected_ = -1;
    if (liveText_ && t != Tool::Select) toggleLiveText();
    changed();
}

void MarkupDoc::setColor(Color c) {
    color_ = c;
    if (selected_ >= 0 && selected_ < (int)shapes_.size() && shapes_[selected_].kind != Tool::Blur) {
        pushUndo();
        shapes_[selected_].color = c;
    }
    changed();
}

float MarkupDoc::fontFor(int i) const {
    // [≈ Kadr: кегль — по толщине] тонкая — мелкий, средняя — средний, толстая — крупный
    const auto& m = cfg_->theme().markup;
    const float f[3] = {m.textSmall, m.textMedium, m.textLarge};
    return pt(f[std::clamp(i, 0, 2)]);
}

void MarkupDoc::setTextStyle(TextStyle st) {
    textStyle_ = st;
    // [≈ Kadr] меняется набираемый текст, иначе выбранный
    const int target = editing_ >= 0 ? editing_ : selected_;
    if (target >= 0 && target < (int)shapes_.size() && shapes_[target].kind == Tool::Text && shapes_[target].textStyle != st) {
        if (editing_ < 0) pushUndo();
        shapes_[target].textStyle = st;
    }
    changed();
}

void MarkupDoc::setBlurStrength(int st) {
    blurStrength_ = std::clamp(st, 0, 2);
    if (selected_ >= 0 && selected_ < (int)shapes_.size() && shapes_[selected_].kind == Tool::Blur && shapes_[selected_].strength != blurStrength_) {
        pushUndo();
        shapes_[selected_].strength = blurStrength_;
        prepare();
    }
    changed();
}

void MarkupDoc::setWidthIndex(int i) {
    widthIndex_ = std::clamp(i, 0, 2);
    const int target = editing_ >= 0 ? editing_ : selected_;
    if (target >= 0 && target < (int)shapes_.size() && shapes_[target].kind == Tool::Text) {
        if (editing_ < 0) pushUndo();
        shapes_[target].fontSize = fontFor(widthIndex_);
    } else if (selected_ >= 0 && selected_ < (int)shapes_.size()) {
        Shape& s = shapes_[selected_];
        if (s.kind == Tool::Step) {
            pushUndo();
            s.width = pt(cfg_->theme().markup.stepRadius) * std::sqrt(widthFor(widthIndex_) / widthFor(1));
        } else if (s.kind != Tool::Blur && s.kind != Tool::Hide) {
            pushUndo();
            s.width = widthFor(widthIndex_);
        }
    }
    changed();
}

void MarkupDoc::pushUndo() {
    // [Kadr] 80 шагов
    undo_.push_back(shapes_);
    if (undo_.size() > 80) undo_.erase(undo_.begin());
    redo_.clear();
}

void MarkupDoc::undo(bool redo) {
    finishText();
    auto& from = redo ? redo_ : undo_;
    auto& to = redo ? undo_ : redo_;
    if (from.empty()) return;
    to.push_back(shapes_);
    shapes_ = std::move(from.back());
    from.pop_back();
    selected_ = -1;
    if (!std::any_of(shapes_.begin(), shapes_.end(), [](const Shape& s) { return s.automatic; })) privacy_ = PrivacyLevel::Off;
    changed();
}

bool MarkupDoc::deselect() {
    if (editing_ >= 0) {
        finishText();
        return true;
    }
    if (selected_ < 0) return false;
    selected_ = -1;
    changed();
    return true;
}

bool MarkupDoc::deleteSelected() {
    if (selected_ < 0 || selected_ >= (int)shapes_.size()) return false;
    pushUndo();
    shapes_.erase(shapes_.begin() + selected_);
    selected_ = -1;
    changed();
    return true;
}

// ───────────────────────────── размытие ─────────────────────────────

float MarkupDoc::blurSigma(int strength) const {
    const auto& m = cfg_->theme().markup;
    return pt(strength <= 0 ? m.blurWeak : strength == 1 ? m.blurMedium : m.blurStrong);
}

ID2D1Bitmap1* MarkupDoc::blurred(int strength) {
    strength = std::clamp(strength, 0, 2);
    if (blurred_[strength] || !image_) return blurred_[strength].Get();
    // Размытая копия всей картинки — один раз на силу; фигуры размытия — её куски по своей форме
    auto* d2d = dev_->d2d.Get();
    ComPtr<ID2D1Effect> fx;
    ComPtr<ID2D1Bitmap1> out;
    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(d2d->CreateEffect(CLSID_D2D1GaussianBlur, &fx)) || FAILED(d2d->CreateBitmap(D2D1::SizeU(imgW_, imgH_), nullptr, 0, &props, &out))) return nullptr;
    fx->SetInput(0, image_.Get());
    fx->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, blurSigma(strength));
    fx->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
    fx->SetValue(D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION, D2D1_GAUSSIANBLUR_OPTIMIZATION_QUALITY);
    // Только вне кадра (prepare, экспорт): своё BeginDraw, обрезки и слои чужого кадра сюда не попадают
    ComPtr<ID2D1Image> old;
    d2d->GetTarget(&old);
    D2D1_MATRIX_3X2_F was;
    d2d->GetTransform(&was);
    d2d->SetTarget(out.Get());
    d2d->BeginDraw();
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    d2d->Clear(D2D1::ColorF(0, 0, 0, 0));
    d2d->DrawImage(fx.Get());
    const HRESULT hr = d2d->EndDraw();
    d2d->SetTarget(old.Get());
    d2d->SetTransform(was);
    if (FAILED(hr)) return nullptr;
    blurred_[strength] = out;
    return out.Get();
}

void MarkupDoc::prepare() {
    for (const Shape& s : shapes_)
        if (s.kind == Tool::Blur) blurred(s.strength);
}

// ───────────────────────────── попадания ─────────────────────────────

D2D1_RECT_F MarkupDoc::bounds(const Shape& s) const {
    switch (s.kind) {
    case Tool::Pen:
    case Tool::Highlighter:
    case Tool::Line:
    case Tool::Arrow: {
        if (s.pts.empty()) return D2D1::RectF();
        D2D1_RECT_F r = D2D1::RectF(s.pts[0].x, s.pts[0].y, s.pts[0].x, s.pts[0].y);
        for (const auto& p : s.pts) r = D2D1::RectF(std::min(r.left, p.x), std::min(r.top, p.y), std::max(r.right, p.x), std::max(r.bottom, p.y));
        const float pad = s.width * (s.kind == Tool::Highlighter ? cfg_->theme().markup.highlighterWidth : 1.0f) / 2;
        return D2D1::RectF(r.left - pad, r.top - pad, r.right + pad, r.bottom + pad);
    }
    case Tool::Blur:
        if (s.blur == BlurKind::Brush && !s.pts.empty()) {
            Shape t = s;
            t.kind = Tool::Pen;
            t.width = s.width * 4;
            return bounds(t);
        }
        return norm(s.rect);
    case Tool::Step: {
        const float r = s.width;
        return D2D1::RectF(s.rect.left - r, s.rect.top - r, s.rect.left + r, s.rect.top + r);
    }
    case Tool::Text: {
        auto l = textLayout(s);
        DWRITE_TEXT_METRICS tm{};
        if (l) l->GetMetrics(&tm);
        const float pad = s.textStyle == TextStyle::Plain || s.textStyle == TextStyle::Outline ? s.fontSize * 0.1f : s.fontSize * 0.45f;
        return D2D1::RectF(s.rect.left - pad, s.rect.top - pad, s.rect.left + std::max(tm.widthIncludingTrailingWhitespace, s.fontSize * 0.4f) + pad,
                           s.rect.top + std::max(tm.height, s.fontSize * 1.2f) + pad);
    }
    default: return norm(s.rect);
    }
}

std::vector<D2D1_POINT_2F> MarkupDoc::handles(const Shape& s) const {
    switch (s.kind) {
    case Tool::Line:
    case Tool::Arrow: return s.pts;
    case Tool::Rect:
    case Tool::Oval:
    case Tool::Loupe:
    case Tool::Hide: {
        const D2D1_RECT_F r = norm(s.rect);
        return {pt2(r.left, r.top), pt2(r.right, r.top), pt2(r.left, r.bottom), pt2(r.right, r.bottom)};
    }
    case Tool::Blur:
        if (s.blur != BlurKind::Brush) {
            const D2D1_RECT_F r = norm(s.rect);
            return {pt2(r.left, r.top), pt2(r.right, r.top), pt2(r.left, r.bottom), pt2(r.right, r.bottom)};
        }
        return {};
    default: return {};
    }
}

int MarkupDoc::hitHandle(D2D1_POINT_2F d) const {
    if (selected_ < 0 || selected_ >= (int)shapes_.size()) return -1;
    const auto hs = handles(shapes_[selected_]);
    const float r = pt(cfg_->theme().markup.handle + 4);
    for (int i = 0; i < (int)hs.size(); ++i)
        if (dist(hs[i], d) <= r) return i;
    return -1;
}

int MarkupDoc::hitShape(D2D1_POINT_2F d) const {
    const float slop = pt(cfg_->theme().markup.hitSlop);
    for (int i = (int)shapes_.size() - 1; i >= 0; --i) {
        const Shape& s = shapes_[i];
        const float hw = s.width / 2 + slop;
        switch (s.kind) {
        case Tool::Pen:
        case Tool::Highlighter: {
            const float w = (s.kind == Tool::Highlighter ? s.width * cfg_->theme().markup.highlighterWidth : s.width) / 2 + slop;
            for (size_t k = 0; k + 1 < s.pts.size(); ++k)
                if (distToSegment(d, s.pts[k], s.pts[k + 1]) <= w) return i;
            if (s.pts.size() == 1 && dist(d, s.pts[0]) <= w) return i;
            break;
        }
        case Tool::Line:
        case Tool::Arrow:
            if (s.pts.size() == 2 && distToSegment(d, s.pts[0], s.pts[1]) <= hw) return i;
            break;
        case Tool::Rect: {
            const D2D1_RECT_F r = norm(s.rect);
            if (inRect(d, r, hw) && !inRect(d, D2D1::RectF(r.left + hw, r.top + hw, r.right - hw, r.bottom - hw))) return i;
            break;
        }
        case Tool::Oval: {
            const D2D1_RECT_F r = norm(s.rect);
            const float rx = std::max(1.0f, (r.right - r.left) / 2), ry = std::max(1.0f, (r.bottom - r.top) / 2);
            const float nx = (d.x - (r.left + rx)) / rx, ny = (d.y - (r.top + ry)) / ry;
            const float e = std::sqrt(nx * nx + ny * ny);
            if (std::abs(e - 1) * std::min(rx, ry) <= hw) return i;
            break;
        }
        case Tool::Loupe: {
            const D2D1_RECT_F r = norm(s.rect);
            const float rx = std::max(1.0f, (r.right - r.left) / 2), ry = std::max(1.0f, (r.bottom - r.top) / 2);
            const float nx = (d.x - (r.left + rx)) / rx, ny = (d.y - (r.top + ry)) / ry;
            if (nx * nx + ny * ny <= 1.05f) return i;
            break;
        }
        case Tool::Blur:
            if (s.blur == BlurKind::Brush) {
                for (size_t k = 0; k + 1 < s.pts.size(); ++k)
                    if (distToSegment(d, s.pts[k], s.pts[k + 1]) <= s.width * 2 + slop) return i;
            } else if (s.blur == BlurKind::Outside) {
                const D2D1_RECT_F r = norm(s.rect);
                if (inRect(d, r, hw) && !inRect(d, D2D1::RectF(r.left + hw, r.top + hw, r.right - hw, r.bottom - hw))) return i;
            } else if (inRect(d, s.rect)) {
                return i;
            }
            break;
        default:
            if (inRect(d, bounds(s), slop)) return i;
            break;
        }
    }
    return -1;
}

bool MarkupDoc::hitTest(D2D1_POINT_2F d) const { return hitHandle(d) >= 0 || hitShape(d) >= 0; }

void MarkupDoc::moveShape(Shape& s, float dx, float dy) {
    for (auto& p : s.pts) p = pt2(p.x + dx, p.y + dy);
    s.rect = D2D1::RectF(s.rect.left + dx, s.rect.top + dy, s.rect.right + dx, s.rect.bottom + dy);
}

int MarkupDoc::testBlurShapes() const {
    return (int)std::count_if(shapes_.begin(), shapes_.end(), [](const Shape& s) { return s.kind == Tool::Blur; });
}

LPCWSTR MarkupDoc::cursorAt(D2D1_POINT_2F d) const {
    if (liveText_) return wordAt(d) >= 0 ? IDC_IBEAM : IDC_ARROW;
    switch (tool_) {
    case Tool::Select: return hitHandle(d) >= 0 || hitShape(d) >= 0 ? IDC_SIZEALL : nullptr;
    case Tool::Text: return IDC_IBEAM;
    case Tool::Eraser: return IDC_HAND;
    default: return IDC_CROSS;
    }
}

// ───────────────────────────── текст на картинке ─────────────────────────────

ComPtr<IDWriteTextLayout> MarkupDoc::textLayout(const Shape& s) const {
    const Font f = design().font(s.fontSize, 1.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    ComPtr<IDWriteTextLayout> l;
    const std::wstring& t = s.text.empty() ? std::wstring(L" ") : s.text;
    if (!f.format || FAILED(dev_->dwrite->CreateTextLayout(t.c_str(), (UINT32)t.size(), f.format.Get(), 20000, 20000, &l))) return nullptr;
    l->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    l->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    l->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    return l;
}

void MarkupDoc::beginText(D2D1_POINT_2F at) {
    // По уже написанному тексту — править его; иначе новый
    for (int i = (int)shapes_.size() - 1; i >= 0; --i)
        if (shapes_[i].kind == Tool::Text && inRect(at, bounds(shapes_[i]))) {
            pushUndo();
            editing_ = selected_ = i;
            changed();
            return;
        }
    pushUndo();
    Shape s;
    s.kind = Tool::Text;
    s.color = color_;
    s.textStyle = textStyle_;
    s.fontSize = fontFor(widthIndex_);
    s.rect = D2D1::RectF(at.x, at.y - s.fontSize * 0.6f, at.x, at.y);
    shapes_.push_back(s);
    editing_ = selected_ = (int)shapes_.size() - 1;
    changed();
}

void MarkupDoc::finishText() {
    if (editing_ < 0) return;
    if (editing_ < (int)shapes_.size() && shapes_[editing_].text.empty()) {
        shapes_.erase(shapes_.begin() + editing_);
        if (!undo_.empty()) undo_.pop_back(); // пустой текст — как не было
        selected_ = -1;
    }
    editing_ = -1;
    changed();
}

// ───────────────────────────── мышь ─────────────────────────────

bool MarkupDoc::press(D2D1_POINT_2F d, const D2D1_RECT_F& area) {
    if (!image_) return false;
    grabFrom_ = grabLast_ = d;
    grabMoved_ = false;
    grabBefore_ = shapes_;
    if (liveText_) {
        if (!inRect(d, area)) return false;
        textFrom_ = textTo_ = wordAt(d);
        grab_ = Grab::TextSelect;
        changed();
        return true;
    }
    if (editing_ >= 0) {
        const bool inside = editing_ < (int)shapes_.size() && inRect(d, bounds(shapes_[editing_]));
        finishText();
        if (inside || tool_ == Tool::Text) return true; // щелчок мимо набираемого текста — только закончить его
    }
    const bool in = inRect(d, area);
    drawArea_ = area;
    switch (tool_) {
    case Tool::Select: {
        // [≈ Kadr] ручки выбранной фигуры — и за краем выделения; сами фигуры — только в нём
        if (const int h = hitHandle(d); h >= 0) {
            pushUndo();
            grab_ = Grab::Handle;
            grabHandle_ = h;
        } else if (const int i = in ? hitShape(d) : -1; i >= 0) {
            pushUndo();
            selected_ = i;
            grab_ = Grab::Move;
            // [≈ Kadr] свойства выбранной фигуры — в плашку: цвет, оформление текста, сила размытия
            const Shape& sh = shapes_[i];
            if (sh.kind != Tool::Blur && sh.kind != Tool::Hide) color_ = sh.color;
            if (sh.kind == Tool::Text) textStyle_ = sh.textStyle;
            if (sh.kind == Tool::Blur) blurStrength_ = sh.strength;
        } else {
            if (selected_ >= 0) {
                selected_ = -1;
                changed();
            }
            return false; // пустое место — выделение решает хозяин
        }
        changed();
        return true;
    }
    case Tool::Eraser:
        if (!in) return false;
        pushUndo();
        grab_ = Grab::Erase;
        for (int i = hitShape(d); i >= 0; i = hitShape(d)) shapes_.erase(shapes_.begin() + i);
        selected_ = -1;
        changed();
        return true;
    case Tool::Text:
        if (!in) return false;
        beginText(d);
        return true;
    case Tool::Step: {
        if (!in) return false;
        pushUndo();
        Shape s;
        s.kind = Tool::Step;
        s.color = color_;
        s.width = pt(cfg_->theme().markup.stepRadius) * std::sqrt(widthFor(widthIndex_) / widthFor(1));
        s.rect = D2D1::RectF(d.x, d.y, d.x, d.y);
        int n = 0;
        for (const Shape& o : shapes_)
            if (o.kind == Tool::Step) n = std::max(n, o.number);
        s.number = n + 1;
        shapes_.push_back(s);
        selected_ = (int)shapes_.size() - 1;
        changed();
        return true;
    }
    default: {
        if (!in) return false;
        pushUndo();
        Shape s;
        s.kind = tool_;
        // «Скрыть» красным не закрашивают — чёрным
        s.color = tool_ == Tool::Hide && sameColor(color_, Color{1, 0.271f, 0.227f, 1}) ? Color{0, 0, 0, 1} : color_;
        s.width = widthFor(widthIndex_);
        s.blur = blurKind_;
        s.strength = blurStrength_;
        if (strokeTool(tool_, blurKind_)) s.pts = {d};
        else if (tool_ == Tool::Line || tool_ == Tool::Arrow) s.pts = {d, d};
        else s.rect = D2D1::RectF(d.x, d.y, d.x, d.y);
        shapes_.push_back(s);
        selected_ = -1;
        grab_ = Grab::Draw;
        prepare();
        changed();
        return true;
    }
    }
}

void MarkupDoc::drag(D2D1_POINT_2F d) {
    if (grab_ == Grab::None) return;
    const float dx = d.x - grabLast_.x, dy = d.y - grabLast_.y;
    if (std::abs(d.x - grabFrom_.x) + std::abs(d.y - grabFrom_.y) > 1.5f) grabMoved_ = true;
    const bool shift = GetKeyState(VK_SHIFT) < 0;
    switch (grab_) {
    case Grab::Draw: {
        if (shapes_.empty()) break;
        // [≈ Kadr] точки фигуры — внутри выделения
        d = pt2(std::clamp(d.x, drawArea_.left, drawArea_.right), std::clamp(d.y, drawArea_.top, drawArea_.bottom));
        Shape& s = shapes_.back();
        if (strokeTool(s.kind, s.blur)) {
            if (s.pts.empty() || dist(s.pts.back(), d) > 1.0f) s.pts.push_back(d);
        } else if (s.kind == Tool::Line || s.kind == Tool::Arrow) {
            D2D1_POINT_2F e = d;
            if (shift) { // по 45°
                const float ang = std::atan2(d.y - s.pts[0].y, d.x - s.pts[0].x), len = dist(d, s.pts[0]);
                const float q = (float)(std::round(ang / (kPi / 4)) * (kPi / 4));
                e = pt2(s.pts[0].x + std::cos(q) * len, s.pts[0].y + std::sin(q) * len);
            }
            s.pts[1] = e;
        } else {
            D2D1_POINT_2F e = d;
            if (shift || s.kind == Tool::Loupe) { // квадрат и круг
                const float side = std::max(std::abs(d.x - grabFrom_.x), std::abs(d.y - grabFrom_.y));
                e = pt2(grabFrom_.x + (d.x >= grabFrom_.x ? side : -side), grabFrom_.y + (d.y >= grabFrom_.y ? side : -side));
            }
            s.rect = D2D1::RectF(grabFrom_.x, grabFrom_.y, e.x, e.y);
        }
        break;
    }
    case Grab::Move:
        if (selected_ >= 0 && selected_ < (int)shapes_.size()) moveShape(shapes_[selected_], dx, dy);
        break;
    case Grab::Handle:
        if (selected_ >= 0 && selected_ < (int)shapes_.size()) {
            Shape& s = shapes_[selected_];
            if (s.kind == Tool::Line || s.kind == Tool::Arrow) {
                if (grabHandle_ < (int)s.pts.size()) s.pts[grabHandle_] = d;
            } else {
                // От рамки в миг нажатия (как CaptureOverlay::dragTo от grabbed_): упорядочивать на каждом движении нельзя —
                // ручку протянули за противоположный край, рамка перевернулась, а номер ручки прежний: дальше она тянула
                // другой край, и рамка схлопывалась в полоску у курсора. Перевёрнутую упорядочит отпускание (release)
                D2D1_RECT_F r = selected_ < (int)grabBefore_.size() ? norm(grabBefore_[selected_].rect) : norm(s.rect);
                if (grabHandle_ % 2 == 0) r.left = d.x;
                else r.right = d.x;
                if (grabHandle_ < 2) r.top = d.y;
                else r.bottom = d.y;
                s.rect = r;
            }
        }
        break;
    case Grab::TextSelect:
        if (const int w = wordAt(d); w >= 0) textTo_ = w;
        break;
    case Grab::Erase:
        for (int i = hitShape(d); i >= 0; i = hitShape(d)) {
            shapes_.erase(shapes_.begin() + i);
            selected_ = -1;
        }
        break;
    default: break;
    }
    grabLast_ = d;
    changed();
}

void MarkupDoc::release(D2D1_POINT_2F d) {
    if (grab_ == Grab::None) return;
    drag(d);
    const Grab was = grab_;
    grab_ = Grab::None;
    if (was == Grab::Draw && !shapes_.empty()) {
        // Случайный щелчок без протяжки — фигуры нет
        const Shape& s = shapes_.back();
        const D2D1_RECT_F bb = bounds(s);
        const float tinyPx = pt(3);
        const bool tiny = (s.kind == Tool::Line || s.kind == Tool::Arrow) ? dist(s.pts[0], s.pts[1]) < tinyPx
                          : strokeTool(s.kind, s.blur)                    ? false
                                                                          : (bb.right - bb.left < tinyPx || bb.bottom - bb.top < tinyPx);
        if (tiny) {
            shapes_.pop_back();
            if (!undo_.empty()) undo_.pop_back();
        } else {
            shapes_.back().rect = norm(shapes_.back().rect);
            if (!strokeTool(s.kind, s.blur)) selected_ = (int)shapes_.size() - 1;
        }
    } else if ((was == Grab::Move || was == Grab::Handle) && !grabMoved_ && !undo_.empty()) {
        undo_.pop_back(); // только выбрали — правки не было
    } else if (was == Grab::Erase && !undo_.empty() && undo_.back().size() == shapes_.size()) {
        undo_.pop_back(); // ничего не стёрли
    }
    if ((was == Grab::Move || was == Grab::Handle) && selected_ >= 0 && selected_ < (int)shapes_.size()) {
        Shape& s = shapes_[selected_];
        if (s.kind != Tool::Step && s.kind != Tool::Text) s.rect = norm(s.rect);
    }
    grabBefore_.clear();
    changed();
}

void MarkupDoc::cancelDrag() {
    if (grab_ == Grab::None) return;
    if (grab_ != Grab::TextSelect) {
        shapes_ = std::move(grabBefore_);
        if (!undo_.empty()) undo_.pop_back();
        selected_ = -1;
    }
    grab_ = Grab::None;
    grabBefore_.clear();
    changed();
}

// ───────────────────────────── клавиатура ─────────────────────────────

bool MarkupDoc::character(wchar_t c) {
    if (editing_ < 0 || editing_ >= (int)shapes_.size()) return false;
    Shape& s = shapes_[editing_];
    if (c == 8) {
        if (!s.text.empty()) s.text.pop_back();
    } else if (c == 13) {
        s.text += L'\n';
    } else if (c == 22) { // Ctrl+V
        if (OpenClipboard(nullptr)) {
            if (HANDLE h = GetClipboardData(CF_UNICODETEXT))
                if (const auto* t = (const wchar_t*)GlobalLock(h)) {
                    std::wstring add = t;
                    add.erase(std::remove(add.begin(), add.end(), L'\r'), add.end());
                    s.text += add.substr(0, 2000);
                    GlobalUnlock(h);
                }
            CloseClipboard();
        }
    } else if (c >= 32 && c != 127) {
        s.text += c;
    } else {
        return true; // прочие управляющие — тексту не нужны, но и дальше не идут
    }
    changed();
    return true;
}

bool MarkupDoc::keyDown(WPARAM vk, bool ctrl, bool shift) {
    if (editing_ >= 0) {
        // Набор текста: Esc — закончить; остальное (кроме отмены) — тексту (WM_CHAR)
        if (vk == VK_ESCAPE) {
            finishText();
            return true;
        }
        return !(ctrl && (vk == 'Z' || vk == 'Y'));
    }
    if (ctrl) {
        switch (vk) {
        case 'Z': undo(shift); return true;
        case 'Y': undo(true); return true;
        case 'A':
            if (liveText_) {
                testSelectAllText();
                return true;
            }
            return false;
        default: return false;
        }
    }
    switch (vk) {
    case VK_DELETE:
    case VK_BACK: return deleteSelected();
    case VK_OEM_4: // [ и ] — тоньше и толще [≈ Kadr]
    case VK_OEM_6:
        setWidthIndex(widthIndex_ + (vk == VK_OEM_6 ? 1 : -1));
        toast(lang::tr(widthIndex_ == 0 ? L"Тонкая" : widthIndex_ == 1 ? L"Средняя" : L"Толстая"));
        return true;
    default: return false;
    }
}

// ───────────────────────────── рисование ─────────────────────────────

void MarkupDoc::drawShape(ID2D1DeviceContext* d2d, const Shape& s, bool exporting, float viewScale) {
    const auto& m = cfg_->theme().markup;
    auto* f = dev_->d2dFactory.Get();
    ComPtr<ID2D1SolidColorBrush> brush;
    d2d->CreateSolidColorBrush(toD2D(s.color), &brush);
    ComPtr<ID2D1StrokeStyle> round;
    f->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND), nullptr, 0,
                         &round);
    // Гладкая линия через середины соседних точек (рука на мыши дрожит)
    auto path = [&](const std::vector<D2D1_POINT_2F>& p) {
        ComPtr<ID2D1PathGeometry> g;
        ComPtr<ID2D1GeometrySink> sink;
        if (p.empty() || FAILED(f->CreatePathGeometry(&g)) || FAILED(g->Open(&sink))) return g;
        sink->BeginFigure(p[0], D2D1_FIGURE_BEGIN_HOLLOW);
        if (p.size() == 1) sink->AddLine(pt2(p[0].x + 0.01f, p[0].y));
        for (size_t i = 1; i + 1 < p.size(); ++i)
            sink->AddQuadraticBezier(D2D1::QuadraticBezierSegment(p[i], pt2((p[i].x + p[i + 1].x) / 2, (p[i].y + p[i + 1].y) / 2)));
        if (p.size() > 1) sink->AddLine(p.back());
        sink->EndFigure(D2D1_FIGURE_END_OPEN);
        sink->Close();
        return g;
    };
    auto bitmapBrush = [&](ID2D1Bitmap1* bmp) {
        ComPtr<ID2D1BitmapBrush1> b;
        if (bmp) d2d->CreateBitmapBrush(bmp, D2D1::BitmapBrushProperties1(D2D1_EXTEND_MODE_CLAMP, D2D1_EXTEND_MODE_CLAMP, D2D1_INTERPOLATION_MODE_LINEAR), &b);
        return b;
    };
    switch (s.kind) {
    case Tool::Pen:
    case Tool::Highlighter: {
        const bool hl = s.kind == Tool::Highlighter;
        Color c = s.color;
        if (hl) c.a *= m.highlighterAlpha;
        brush->SetColor(toD2D(c));
        if (auto g = path(s.pts)) d2d->DrawGeometry(g.Get(), brush.Get(), hl ? s.width * m.highlighterWidth : s.width, round.Get());
        break;
    }
    case Tool::Line:
        if (s.pts.size() == 2) d2d->DrawLine(s.pts[0], s.pts[1], brush.Get(), s.width, round.Get());
        break;
    case Tool::Arrow: {
        // [≈ Mac «Разметка»] линия и сплошной наконечник
        if (s.pts.size() != 2) break;
        const D2D1_POINT_2F a = s.pts[0], b = s.pts[1];
        const float len = dist(a, b);
        if (len < 0.5f) break;
        const float head = std::min(len * 0.6f, s.width * m.arrowHead + pt(6)), hw = head * 0.55f;
        const float ux = (b.x - a.x) / len, uy = (b.y - a.y) / len;
        const D2D1_POINT_2F base = pt2(b.x - ux * head, b.y - uy * head);
        d2d->DrawLine(a, pt2(base.x + ux * 1.5f, base.y + uy * 1.5f), brush.Get(), s.width, round.Get());
        ComPtr<ID2D1PathGeometry> g;
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(f->CreatePathGeometry(&g)) && SUCCEEDED(g->Open(&sink))) {
            sink->BeginFigure(b, D2D1_FIGURE_BEGIN_FILLED);
            sink->AddLine(pt2(base.x - uy * hw, base.y + ux * hw));
            sink->AddLine(pt2(base.x + uy * hw, base.y - ux * hw));
            sink->EndFigure(D2D1_FIGURE_END_CLOSED);
            sink->Close();
            d2d->FillGeometry(g.Get(), brush.Get());
            d2d->DrawGeometry(g.Get(), brush.Get(), std::max(1.0f, s.width * 0.5f), round.Get());
        }
        break;
    }
    case Tool::Rect: d2d->DrawRectangle(norm(s.rect), brush.Get(), s.width, round.Get()); break;
    case Tool::Oval: {
        const D2D1_RECT_F r = norm(s.rect);
        d2d->DrawEllipse(D2D1::Ellipse(pt2((r.left + r.right) / 2, (r.top + r.bottom) / 2), (r.right - r.left) / 2, (r.bottom - r.top) / 2), brush.Get(),
                         s.width);
        break;
    }
    case Tool::Loupe: {
        // [A Mac «Разметка» → «Лупа»] круг, в нём — увеличенная картинка под ним, кольцо цвета фигуры
        const D2D1_RECT_F r = norm(s.rect);
        const D2D1_POINT_2F c = pt2((r.left + r.right) / 2, (r.top + r.bottom) / 2);
        const D2D1_ELLIPSE e = D2D1::Ellipse(c, (r.right - r.left) / 2, (r.bottom - r.top) / 2);
        if (auto bb = bitmapBrush(image_.Get())) {
            bb->SetTransform(D2D1::Matrix3x2F::Translation(-c.x, -c.y) * D2D1::Matrix3x2F::Scale(m.loupeZoom, m.loupeZoom) * D2D1::Matrix3x2F::Translation(c.x, c.y));
            d2d->FillEllipse(e, bb.Get());
        }
        d2d->DrawEllipse(e, brush.Get(), std::max(pt(2), s.width));
        break;
    }
    case Tool::Hide: d2d->FillRectangle(norm(s.rect), brush.Get()); break;
    case Tool::Blur: {
        auto bb = bitmapBrush(blurred_[std::clamp(s.strength, 0, 2)].Get()); // готовится заранее (prepare): в кадре цель не меняем
        if (!bb) break;
        const D2D1_RECT_F r = norm(s.rect);
        if (s.blur == BlurKind::Rect) {
            d2d->FillRectangle(r, bb.Get());
        } else if (s.blur == BlurKind::Oval) {
            d2d->FillEllipse(D2D1::Ellipse(pt2((r.left + r.right) / 2, (r.top + r.bottom) / 2), (r.right - r.left) / 2, (r.bottom - r.top) / 2), bb.Get());
        } else if (s.blur == BlurKind::Brush) {
            if (auto g = path(s.pts)) d2d->DrawGeometry(g.Get(), bb.Get(), s.width * 4, round.Get());
        } else {
            // «Размыть вокруг»: всё, кроме рамки
            ComPtr<ID2D1RectangleGeometry> all, keep;
            ComPtr<ID2D1PathGeometry> rest;
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(f->CreateRectangleGeometry(D2D1::RectF(0, 0, (float)imgW_, (float)imgH_), &all)) && SUCCEEDED(f->CreateRectangleGeometry(r, &keep)) &&
                SUCCEEDED(f->CreatePathGeometry(&rest)) && SUCCEEDED(rest->Open(&sink)) &&
                SUCCEEDED(all->CombineWithGeometry(keep.Get(), D2D1_COMBINE_MODE_EXCLUDE, nullptr, sink.Get())) && SUCCEEDED(sink->Close()))
                d2d->FillGeometry(rest.Get(), bb.Get());
            if (!exporting) {
                // Пока снимок не сделан — рамка того, что оставили (её можно взять и сдвинуть)
                brush->SetColor(D2D1::ColorF(1, 1, 1, 0.7f));
                d2d->DrawRectangle(r, brush.Get(), std::max(1.0f, 1.0f / viewScale));
            }
        }
        break;
    }
    case Tool::Step: {
        // Кружок с номером (Kadr «Нумерация»)
        const D2D1_ELLIPSE e = D2D1::Ellipse(pt2(s.rect.left, s.rect.top), s.width, s.width);
        d2d->FillEllipse(e, brush.Get());
        const Font fnt = design().font(s.width * 1.15f, 1.0f, DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center);
        brush->SetColor(toD2D(onColor(s.color)));
        design().drawTextRaw(d2d, fnt, std::to_wstring(s.number), D2D1::RectF(s.rect.left - s.width, s.rect.top - s.width, s.rect.left + s.width, s.rect.top + s.width),
                             brush.Get(), false);
        break;
    }
    case Tool::Text: {
        auto l = textLayout(s);
        if (!l) break;
        DWRITE_TEXT_METRICS tm{};
        l->GetMetrics(&tm);
        const D2D1_POINT_2F o = pt2(s.rect.left, s.rect.top);
        const float w = std::max(tm.widthIncludingTrailingWhitespace, s.fontSize * 0.4f), h = std::max(tm.height, s.fontSize * 1.2f);
        Color textColor = s.color;
        if (s.textStyle == TextStyle::Filled || s.textStyle == TextStyle::Callout) {
            const float pad = s.fontSize * 0.4f;
            const D2D1_ROUNDED_RECT rr = D2D1::RoundedRect(D2D1::RectF(o.x - pad, o.y - pad * 0.6f, o.x + w + pad, o.y + h + pad * 0.6f), pad, pad);
            if (s.textStyle == TextStyle::Filled) {
                d2d->FillRoundedRectangle(rr, brush.Get());
                textColor = onColor(s.color);
            } else {
                // Выноска: белое «облачко» с хвостиком и обводкой цвета текста
                ComPtr<ID2D1PathGeometry> g;
                ComPtr<ID2D1GeometrySink> sink;
                ComPtr<ID2D1RoundedRectangleGeometry> body;
                if (SUCCEEDED(f->CreateRoundedRectangleGeometry(rr, &body)) && SUCCEEDED(f->CreatePathGeometry(&g)) && SUCCEEDED(g->Open(&sink))) {
                    ComPtr<ID2D1PathGeometry> tail;
                    ComPtr<ID2D1GeometrySink> ts;
                    f->CreatePathGeometry(&tail);
                    tail->Open(&ts);
                    const float bx = rr.rect.left + pad * 1.2f, by = rr.rect.bottom - 1;
                    ts->BeginFigure(pt2(bx, by), D2D1_FIGURE_BEGIN_FILLED);
                    ts->AddLine(pt2(bx - pad * 0.6f, by + pad * 1.6f));
                    ts->AddLine(pt2(bx + pad * 1.4f, by));
                    ts->EndFigure(D2D1_FIGURE_END_CLOSED);
                    ts->Close();
                    body->CombineWithGeometry(tail.Get(), D2D1_COMBINE_MODE_UNION, nullptr, sink.Get());
                    sink->Close();
                    ComPtr<ID2D1SolidColorBrush> white;
                    d2d->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &white);
                    d2d->FillGeometry(g.Get(), white.Get());
                    d2d->DrawGeometry(g.Get(), brush.Get(), std::max(1.5f, s.fontSize * 0.08f), round.Get());
                }
                if (luminance(textColor) > 0.85f) textColor = Color{0, 0, 0, 0.88f};
            }
        } else if (s.textStyle == TextStyle::Outline) {
            // Обводка контрастным цветом — текст читается на любом фоне
            ComPtr<ID2D1SolidColorBrush> ob;
            d2d->CreateSolidColorBrush(toD2D(onColor(s.color)), &ob);
            const float k = std::max(1.0f, s.fontSize * 0.07f);
            for (int i = 0; i < 8; ++i) {
                const float ang = (float)(i * kPi / 4);
                d2d->DrawTextLayout(pt2(o.x + std::cos(ang) * k, o.y + std::sin(ang) * k), l.Get(), ob.Get());
            }
        }
        brush->SetColor(toD2D(textColor));
        d2d->DrawTextLayout(o, l.Get(), brush.Get());
        break;
    }
    default: break;
    }
}

void MarkupDoc::drawTranslation(ID2D1DeviceContext* d2d) {
    // Перевод поверх строк [≈ Kadr: фон строки — цвет вокруг неё, текст — контрастный]
    if (!translation_ || !showTranslation_ || !scan_) return;
    ComPtr<ID2D1SolidColorBrush> brush;
    d2d->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), &brush);
    for (size_t i = 0; i < scan_->lines.size() && i < translation_->lines.size(); ++i) {
        const TextLine& l = scan_->lines[i];
        // Строку скрыли (и после перевода) или её не переводили — перевод поверх размытия и «Скрыть» не рисуется
        if (i >= translateSent_.size() || !translateSent_[i] || lineHidden(l.box)) continue;
        const RectF box{l.box.x - 2, l.box.y - 2, l.box.w + 4, l.box.h + 4};
        const Color bg = sampleBackground(box);
        brush->SetColor(toD2D(bg));
        d2d->FillRectangle(toD2D(box), brush.Get());
        float size = std::max(6.0f, l.box.h * 0.82f);
        Font fnt = design().font(size, 1.0f, DWRITE_FONT_WEIGHT_REGULAR);
        const float tw = design().measureRaw(fnt, translation_->lines[i]);
        if (tw > box.w && tw > 0) {
            size = std::max(size * 0.6f, size * box.w / tw);
            fnt = design().font(size, 1.0f, DWRITE_FONT_WEIGHT_REGULAR);
        }
        brush->SetColor(toD2D(onColor(bg)));
        design().drawTextRaw(d2d, fnt, translation_->lines[i], D2D1::RectF(box.x + 1, box.y, box.x + std::max(box.w, tw) + 4, box.bottom()), brush.Get(), false);
    }
}

bool MarkupDoc::lineHidden(const RectF& line) const {
    // Строка под размытием или «Скрыть» хоть краем (рамка строки — как у её перевода, ±2): перевод рисовался поверх всех
    // фигур — и поверх цензуры, а текст скрытых строк уходил в Google
    const D2D1_RECT_F b = D2D1::RectF(line.x - 2, line.y - 2, line.right() + 2, line.bottom() + 2);
    auto overlaps = [&](const D2D1_RECT_F& r) { return b.left < r.right && b.right > r.left && b.top < r.bottom && b.bottom > r.top; };
    for (const Shape& s : shapes_) {
        if (s.kind == Tool::Hide) {
            if (overlaps(norm(s.rect))) return true;
        } else if (s.kind == Tool::Blur) {
            if (s.blur == BlurKind::Outside) {
                // «Размыть вокруг»: размыто всё, кроме рамки — не скрыта только строка целиком в ней
                const D2D1_RECT_F r = norm(s.rect);
                if (b.left < r.left || b.right > r.right || b.top < r.top || b.bottom > r.bottom) return true;
            } else if (overlaps(bounds(s))) { // рамка, овал (по описанному прямоугольнику), кисть (по её рамке)
                return true;
            }
        }
    }
    return false;
}

void MarkupDoc::draw(ID2D1DeviceContext* d2d, const D2D1_RECT_F& area, float viewScale) {
    if (!image_) return;
    const auto& m = cfg_->theme().markup;
    const Color accent = cfg_->palette().accent;
    auto* f = dev_->d2dFactory.Get();
    // Фигуры и перевод — только в выделении (снимок — тоже только оно)
    d2d->PushAxisAlignedClip(area, D2D1_ANTIALIAS_MODE_ALIASED);
    for (const Shape& s : shapes_) drawShape(d2d, s, false, viewScale);
    drawTranslation(d2d);
    // Live Text: всё вокруг строк темнее, выделенные слова — цветом выделения
    if (liveText_ && scan_) {
        ComPtr<ID2D1SolidColorBrush> dim;
        d2d->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, m.textOverlay), &dim);
        std::vector<ID2D1Geometry*> parts;
        std::vector<ComPtr<ID2D1RectangleGeometry>> keep;
        for (const TextLine& l : scan_->lines) {
            ComPtr<ID2D1RectangleGeometry> g;
            const float p = l.box.h * 0.15f;
            if (SUCCEEDED(f->CreateRectangleGeometry(D2D1::RectF(l.box.x - p, l.box.y - p, l.box.right() + p, l.box.bottom() + p), &g))) {
                keep.push_back(g);
                parts.push_back(g.Get());
            }
        }
        // Строк нет — темнее всё выделение. [M 02.11] Группа геометрий из пустого списка роняла оболочку (CreateGeometryGroup
        // читает массив по нулевому указателю)
        ComPtr<ID2D1RectangleGeometry> all;
        ComPtr<ID2D1GeometryGroup> lines;
        ComPtr<ID2D1PathGeometry> rest;
        ComPtr<ID2D1GeometrySink> sink;
        if (parts.empty()) {
            d2d->FillRectangle(area, dim.Get());
        } else if (SUCCEEDED(f->CreateRectangleGeometry(area, &all)) && SUCCEEDED(f->CreateGeometryGroup(D2D1_FILL_MODE_WINDING, parts.data(), (UINT32)parts.size(), &lines)) &&
                   SUCCEEDED(f->CreatePathGeometry(&rest)) && SUCCEEDED(rest->Open(&sink)) &&
                   SUCCEEDED(all->CombineWithGeometry(lines.Get(), D2D1_COMBINE_MODE_EXCLUDE, nullptr, sink.Get())) && SUCCEEDED(sink->Close())) {
            d2d->FillGeometry(rest.Get(), dim.Get());
        }
        if (textFrom_ >= 0 && textTo_ >= 0) {
            const auto order = wordOrder();
            const int lo = std::min(textFrom_, textTo_), hi = std::max(textFrom_, textTo_);
            ComPtr<ID2D1SolidColorBrush> sel;
            d2d->CreateSolidColorBrush(D2D1::ColorF(accent.r, accent.g, accent.b, 0.38f), &sel);
            for (int i = lo; i <= hi && i < (int)order.size(); ++i) {
                const RectF& wb = scan_->lines[order[i].first].words[order[i].second].box;
                d2d->FillRectangle(D2D1::RectF(wb.x - 1, wb.y - 1, wb.right() + 1, wb.bottom() + 1), sel.Get());
            }
        }
    }
    d2d->PopAxisAlignedClip();
    // Выбранная фигура: рамка и ручки (у набираемого текста — курсор) — и за краем выделения
    if (selected_ >= 0 && selected_ < (int)shapes_.size()) {
        const Shape& s = shapes_[selected_];
        const float lw = std::max(1.0f, pt(1)) / viewScale;
        const D2D1_RECT_F bb = bounds(s);
        ComPtr<ID2D1SolidColorBrush> ac, white;
        d2d->CreateSolidColorBrush(toD2D(accent), &ac);
        d2d->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &white);
        ComPtr<ID2D1StrokeStyle> dash;
        const float dashes[] = {4, 3};
        f->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_LINE_JOIN_MITER, 10, D2D1_DASH_STYLE_CUSTOM),
                             dashes, 2, &dash);
        if (s.kind != Tool::Line && s.kind != Tool::Arrow)
            d2d->DrawRectangle(D2D1::RectF(bb.left - pt(2), bb.top - pt(2), bb.right + pt(2), bb.bottom + pt(2)), ac.Get(), lw, dash.Get());
        const float hr = pt(m.handle);
        for (const auto& h : handles(s)) {
            d2d->FillEllipse(D2D1::Ellipse(h, hr + lw, hr + lw), ac.Get());
            d2d->FillEllipse(D2D1::Ellipse(h, hr, hr), white.Get());
        }
        if (editing_ == selected_ && s.kind == Tool::Text) {
            // Курсор ввода — в конце текста
            if (auto l = textLayout(s)) {
                DWRITE_HIT_TEST_METRICS hm{};
                float cx = 0, cy = 0;
                l->HitTestTextPosition((UINT32)s.text.size(), FALSE, &cx, &cy, &hm);
                if (s.text.empty()) cx = 0;
                const float ch = hm.height > 0 ? hm.height : s.fontSize * 1.2f;
                d2d->FillRectangle(D2D1::RectF(s.rect.left + cx, s.rect.top + cy, s.rect.left + cx + std::max(1.5f, s.fontSize * 0.07f), s.rect.top + cy + ch), ac.Get());
            }
        }
    }
}

bool MarkupDoc::crop(const RECT& area, std::vector<uint8_t>& bgra, UINT& w, UINT& h) const {
    const LONG x0 = std::clamp(area.left, 0L, (LONG)imgW_), y0 = std::clamp(area.top, 0L, (LONG)imgH_);
    const LONG x1 = std::clamp(area.right, x0, (LONG)imgW_), y1 = std::clamp(area.bottom, y0, (LONG)imgH_);
    if (x1 - x0 < 1 || y1 - y0 < 1 || pixels_.empty()) return false;
    w = (UINT)(x1 - x0);
    h = (UINT)(y1 - y0);
    bgra.resize((size_t)w * h * 4);
    for (UINT y = 0; y < h; ++y) memcpy(bgra.data() + (size_t)y * w * 4, pixels_.data() + ((size_t)(y0 + y) * imgW_ + x0) * 4, (size_t)w * 4);
    return true;
}

bool MarkupDoc::render(const RECT& area, float corner, std::vector<uint8_t>& bgra, UINT& w, UINT& h) {
    finishText();
    if (!image_) return false;
    const LONG x0 = std::clamp(area.left, 0L, (LONG)imgW_ - 1), y0 = std::clamp(area.top, 0L, (LONG)imgH_ - 1);
    const LONG x1 = std::clamp(area.right, x0 + 1, (LONG)imgW_), y1 = std::clamp(area.bottom, y0 + 1, (LONG)imgH_);
    w = (UINT)(x1 - x0);
    h = (UINT)(y1 - y0);
    prepare(); // размытые копии — до своего кадра (их готовят на том же контексте)
    auto* d2d = dev_->d2d.Get();
    ComPtr<ID2D1Bitmap1> target, cpu;
    const auto fmt = D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED);
    if (FAILED(d2d->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, fmt), &target)) ||
        FAILED(d2d->CreateBitmap(D2D1::SizeU(w, h), nullptr, 0, D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW, fmt), &cpu)))
        return false;
    ComPtr<ID2D1Image> old;
    d2d->GetTarget(&old);
    D2D1_MATRIX_3X2_F was;
    d2d->GetTransform(&was);
    const D2D1_TEXT_ANTIALIAS_MODE aa = d2d->GetTextAntialiasMode();
    d2d->SetTarget(target.Get());
    d2d->BeginDraw();
    d2d->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE); // прозрачная цель: ClearType нельзя
    d2d->Clear(D2D1::ColorF(0, 0, 0, 0));
    d2d->SetTransform(D2D1::Matrix3x2F::Translation((float)-x0, (float)-y0));
    // Окно Windows 11 — углы прозрачные: и картинка, и разметка — внутри скруглённой рамки
    ComPtr<ID2D1RoundedRectangleGeometry> roundClip;
    if (corner > 0) dev_->d2dFactory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(D2D1::RectF((float)x0, (float)y0, (float)x1, (float)y1), corner, corner), &roundClip);
    if (roundClip) d2d->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), roundClip.Get()), nullptr);
    d2d->DrawBitmap(image_.Get(), D2D1::RectF(0, 0, (float)imgW_, (float)imgH_), 1.0f, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    for (const Shape& s : shapes_) drawShape(d2d, s, true, 1.0f);
    drawTranslation(d2d);
    if (roundClip) d2d->PopLayer();
    const HRESULT hr = d2d->EndDraw();
    d2d->SetTextAntialiasMode(aa);
    d2d->SetTarget(old.Get());
    d2d->SetTransform(was);
    if (FAILED(hr) || FAILED(cpu->CopyFromBitmap(nullptr, target.Get(), nullptr))) return false;
    D2D1_MAPPED_RECT mapped{};
    if (FAILED(cpu->Map(D2D1_MAP_OPTIONS_READ, &mapped))) return false;
    bgra.resize((size_t)w * h * 4);
    for (UINT y = 0; y < h; ++y) memcpy(bgra.data() + (size_t)y * w * 4, mapped.bits + (size_t)y * mapped.pitch, (size_t)w * 4);
    cpu->Unmap();
    // Обратно к обычной альфе (PNG, CF_DIB): цвет под прозрачными углами окна — из исходника
    for (UINT y = 0; y < h; ++y)
        for (UINT x = 0; x < w; ++x) {
            uint8_t* p = bgra.data() + ((size_t)y * w + x) * 4;
            const uint8_t a = p[3];
            if (a == 255) continue;
            const uint8_t* src = pixels_.data() + ((size_t)(y + y0) * imgW_ + (x + x0)) * 4;
            if (a == 0) {
                memcpy(p, src, 3);
                continue;
            }
            for (int k = 0; k < 3; ++k) p[k] = (uint8_t)std::min(255, (p[k] * 255 + a / 2) / a);
        }
    return true;
}

// ───────────────────────────── Live Text, перевод, «Скрыть личное» ─────────────────────────────

void MarkupDoc::areaChanged(const RECT& area) {
    if (EqualRect(&area, &area_)) return;
    area_ = area;
    // Распознанное — для прежней рамки: заново по требованию; перевод и подсветка строк уходят с ним
    tag_ = g_nextTag++;
    scan_.reset();
    scanning_ = translateWanted_ = translating_ = false;
    privacyPending_ = PrivacyLevel::Off;
    translation_.reset();
    showTranslation_ = false;
    if (liveText_) {
        liveText_ = false;
        textFrom_ = textTo_ = -1;
    }
}

void MarkupDoc::ensureScan() {
    if (scan_ || scanning_ || !onRecognize) return;
    std::vector<uint8_t> px;
    UINT w = 0, h = 0;
    if (!crop(area_, px, w, h)) return;
    scanning_ = true;
    onRecognize(std::move(px), w, h, tag_);
}

void MarkupDoc::toggleLiveText() {
    liveText_ = !liveText_;
    textFrom_ = textTo_ = -1;
    if (liveText_) {
        finishText();
        selected_ = -1;
        ensureScan();
        if (scanning_) toast(lang::tr(L"Распознаю текст…"));
        else if (scan_ && scan_->empty()) toast(lang::tr(L"Текст не найден"));
    }
    changed();
}

void MarkupDoc::textFound(WPARAM tag, TextScan scan) {
    if (tag != tag_) return; // ответ на прежнюю рамку
    scanning_ = false;
    // Рамки слов — в точках вырезки: обратно в точки картинки
    const float ox = (float)area_.left, oy = (float)area_.top;
    for (TextLine& l : scan.lines) {
        l.box.x += ox;
        l.box.y += oy;
        for (TextWord& w : l.words) {
            w.box.x += ox;
            w.box.y += oy;
        }
    }
    for (QrCode& q : scan.codes) OffsetRect(&q.box, area_.left, area_.top);
    scan_ = std::move(scan);
    if (liveText_) {
        if (scan_->empty()) toast(lang::tr(scan_->ok ? L"Текст не найден" : L"В Windows нет распознавания текста"));
        else if (onCopyText) {
            // [≈ Kadr «Текст»] весь текст сразу в буфер; выделить часть — протянуть по словам и Ctrl+C
            // Буфер держит другая программа — не «скопирован» (раньше писали, даже если ничего не попало)
            const bool copied = onCopyText(scan_->all());
            toast(lang::tr(!copied ? L"Буфер обмена занят" : scan_->lines.empty() ? L"QR-код скопирован" : L"Текст скопирован"));
        }
    }
    if (privacyPending_ != PrivacyLevel::Off) {
        const PrivacyLevel l = privacyPending_;
        privacyPending_ = PrivacyLevel::Off;
        applyPrivacy(l);
    }
    if (translateWanted_) {
        translateWanted_ = false;
        startTranslate();
    }
    changed();
}

void MarkupDoc::applyPrivacy(PrivacyLevel level) {
    if (level != PrivacyLevel::Off && !scan_) {
        privacyPending_ = level;
        ensureScan();
        toast(lang::tr(L"Ищу личные данные…"));
        changed();
        return;
    }
    finishText();
    pushUndo();
    shapes_.erase(std::remove_if(shapes_.begin(), shapes_.end(), [](const Shape& s) { return s.automatic; }), shapes_.end());
    selected_ = -1;
    privacy_ = level;
    if (level == PrivacyLevel::Off) {
        toast(lang::tr(L"Скрытие убрано"));
    } else {
        const auto rects = privacyRects(*scan_, level);
        for (const RectF& r : rects) {
            Shape s;
            s.kind = Tool::Blur;
            s.blur = BlurKind::Rect;
            s.strength = 2;
            s.automatic = true;
            s.rect = D2D1::RectF(r.x, r.y, r.right(), r.bottom());
            shapes_.push_back(s);
        }
        if (rects.empty()) {
            privacy_ = PrivacyLevel::Off;
            undo_.pop_back();
            toast(lang::tr(L"Личных данных не нашлось"));
        } else {
            toast(lang::trf(L"Скрыто: {0}", {std::to_wstring(rects.size())}));
        }
    }
    prepare();
    changed();
}

void MarkupDoc::startTranslate() {
    if (!scan_) {
        translateWanted_ = true;
        ensureScan();
        toast(lang::tr(L"Распознаю текст…"));
        changed();
        return;
    }
    // Строки под размытием и «Скрыть» в перевод (в сеть) не уходят; ответ — по отправленным, по местам — в translated
    std::vector<std::wstring> lines;
    translateSent_.assign(scan_->lines.size(), false);
    for (size_t i = 0; i < scan_->lines.size(); ++i)
        if (!lineHidden(scan_->lines[i].box)) {
            lines.push_back(scan_->lines[i].text);
            translateSent_[i] = true;
        }
    if (lines.empty()) {
        toast(lang::tr(L"Переводить нечего"));
        return;
    }
    translating_ = true;
    toast(lang::tr(L"Перевожу через Google…"));
    if (onTranslate) onTranslate(std::move(lines), tag_);
    changed();
}

void MarkupDoc::toggleTranslation() {
    if (!translation_) {
        startTranslate();
        return;
    }
    showTranslation_ = !showTranslation_;
    changed();
}

void MarkupDoc::translated(WPARAM tag, Translation t) {
    if (tag != tag_) return;
    translating_ = false;
    if (!t.ok) {
        toast(t.error.empty() ? lang::tr(L"Перевод не удался") : t.error);
        changed();
        return;
    }
    // Перевели только отправленные строки (startTranslate): по их местам среди строк снимка, у пропущенных — пусто
    std::vector<std::wstring> full(scan_ ? scan_->lines.size() : 0);
    translateSent_.resize(full.size(), false);
    for (size_t i = 0, k = 0; i < full.size(); ++i) {
        if (!translateSent_[i]) continue;
        if (k < t.lines.size()) full[i] = std::move(t.lines[k++]);
        else translateSent_[i] = false; // ответ короче — этой строке перевода нет
    }
    t.lines = std::move(full);
    translation_ = std::move(t);
    showTranslation_ = true;
    if (liveText_) {
        liveText_ = false;
        textFrom_ = textTo_ = -1;
    }
    toast(languageName(translation_->from) + L" → " + languageName(translation_->to));
    changed();
}

std::vector<std::pair<int, int>> MarkupDoc::wordOrder() const {
    std::vector<std::pair<int, int>> out;
    if (!scan_) return out;
    for (int l = 0; l < (int)scan_->lines.size(); ++l)
        for (int w = 0; w < (int)scan_->lines[l].words.size(); ++w) out.push_back({l, w});
    return out;
}

int MarkupDoc::wordAt(D2D1_POINT_2F d) const {
    if (!scan_) return -1;
    const auto order = wordOrder();
    int best = -1;
    float bestD = 1e9f;
    for (int i = 0; i < (int)order.size(); ++i) {
        const TextLine& l = scan_->lines[order[i].first];
        const RectF& b = l.words[order[i].second].box;
        // В строке — ближайшее слово по горизонтали
        if (d.y < l.box.y - l.box.h * 0.3f || d.y > l.box.bottom() + l.box.h * 0.3f) continue;
        const float dx = d.x < b.x ? b.x - d.x : d.x > b.right() ? d.x - b.right() : 0;
        if (dx < bestD && dx < l.box.h * 2) bestD = dx, best = i;
    }
    return best;
}

std::wstring MarkupDoc::selectedText() const {
    if (!scan_) return {};
    if (textFrom_ < 0 || textTo_ < 0) return scan_->all();
    const auto order = wordOrder();
    const int lo = std::min(textFrom_, textTo_), hi = std::max(textFrom_, textTo_);
    std::wstring out;
    int line = -1;
    for (int i = lo; i <= hi && i < (int)order.size(); ++i) {
        if (line >= 0) out += order[i].first != line ? L"\r\n" : L" ";
        line = order[i].first;
        out += scan_->lines[order[i].first].words[order[i].second].text;
    }
    return out;
}

void MarkupDoc::testSelectAllText() {
    const int n = (int)wordOrder().size();
    textFrom_ = n ? 0 : -1;
    textTo_ = n - 1;
    changed();
}

Color MarkupDoc::sampleBackground(const RectF& box) const {
    // Среднее по рамке вокруг строки
    double sum[3]{};
    int n = 0;
    auto take = [&](int x, int y) {
        if (x < 0 || y < 0 || x >= (int)imgW_ || y >= (int)imgH_) return;
        const uint8_t* p = pixels_.data() + ((size_t)y * imgW_ + x) * 4;
        sum[0] += p[2];
        sum[1] += p[1];
        sum[2] += p[0];
        ++n;
    };
    const int x0 = (int)box.x - 1, x1 = (int)box.right() + 1, y0 = (int)box.y - 1, y1 = (int)box.bottom() + 1;
    for (int x = x0; x <= x1; x += 2) take(x, y0), take(x, y1);
    for (int y = y0; y <= y1; y += 2) take(x0, y), take(x1, y);
    if (!n) return Color{1, 1, 1, 1};
    return Color{(float)(sum[0] / n / 255), (float)(sum[1] / n / 255), (float)(sum[2] / n / 255), 1};
}

} // namespace tahoe
