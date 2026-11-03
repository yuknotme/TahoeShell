#include "ui/MarkupWindow.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "design/Design.h"
#include "platform/Launcher.h"
#include "render/Draw2D.h"

#include <shlwapi.h>

namespace tahoe {

namespace {

using Tool = MarkupWindow::Tool;

// Инструменты: символ SF, название, клавиша [≈ Kadr: V A L R O P M G T N B X], группа (капсула в строке инструментов)
struct ToolInfo {
    Tool tool;
    const char* symbol;
    const wchar_t* name;
    wchar_t key;
    int group;
};
const ToolInfo kTools[] = {
    {Tool::Select, "cursorarrow", L"Выбор", 'V', 0},           {Tool::Pen, "scribble.variable", L"Перо", 'P', 1},
    {Tool::Highlighter, "highlighter", L"Маркер", 'M', 1},     {Tool::Line, "line.diagonal", L"Линия", 'L', 2},
    {Tool::Arrow, "arrow.up.right", L"Стрелка", 'A', 2},       {Tool::Rect, "rectangle", L"Рамка", 'R', 2},
    {Tool::Oval, "circle", L"Овал", 'O', 2},                   {Tool::Loupe, "plus.magnifyingglass", L"Лупа", 'G', 3},
    {Tool::Text, "textformat", L"Текст", 'T', 3},              {Tool::Step, "1.circle", L"Нумерация", 'N', 3},
    {Tool::Blur, "aqi.medium", L"Размытие", 'B', 4},           {Tool::Hide, "rectangle.inset.filled", L"Скрыть", 'X', 4},
    {Tool::Eraser, "eraser", L"Ластик", 'E', 5},               {Tool::Crop, "crop", L"Обрезать", 'C', 5},
};

const ToolInfo& toolInfo(Tool t) {
    for (const ToolInfo& i : kTools)
        if (i.tool == t) return i;
    return kTools[0];
}

// Кнопки плашки снизу
enum : int { kBarCopyAll = 1001, kBarQr, kBarOriginal, kBarCopyTranslation, kBarClose };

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

} // namespace

MarkupWindow::MarkupWindow() {
    windowTitle = L"Разметка";
    titleRaw_ = true;
    tag_ = g_nextTag++;
    barShow_.setEpsilon(0.002);
    hoverGlow_.setEpsilon(0.002);
}

// ───────────────────────────── открыть ─────────────────────────────

bool MarkupWindow::open(const std::wstring& path, std::vector<uint8_t> bgra, UINT w, UINT h, const MonitorInfo& monitor) {
    if (bgra.empty() || !w || !h) {
        // Прочитать файл (снимок из «Недавних», полки, Проводника)
        ComPtr<IWICBitmapDecoder> dec;
        ComPtr<IWICBitmapFrameDecode> frame;
        ComPtr<IWICFormatConverter> conv;
        auto* wic = env_.dev->wic.Get();
        if (!wic || FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec)) ||
            FAILED(dec->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&conv)) ||
            FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)) ||
            FAILED(conv->GetSize(&w, &h)) || !w || !h || (uint64_t)w * h > (1ull << 28))
            return false;
        bgra.resize((size_t)w * h * 4);
        if (FAILED(conv->CopyPixels(nullptr, w * 4, (UINT)bgra.size(), bgra.data()))) return false;
    }
    path_ = path;
    tag_ = g_nextTag++; // окно открыли заново — ответы распознавания и перевода прежнего снимка сюда уже не попадут
    pixels_ = std::move(bgra);
    imgW_ = w;
    imgH_ = h;
    shapes_.clear();
    undo_.clear();
    redo_.clear();
    crop_ = D2D1::RectF(0, 0, (float)w, (float)h);
    dirty_ = false;
    selected_ = editing_ = -1;
    tool_ = Tool::Select;
    scan_.reset();
    translation_.reset();
    scanning_ = liveText_ = translating_ = showTranslation_ = translateWanted_ = false;
    privacy_ = privacyPending_ = PrivacyLevel::Off;
    textFrom_ = textTo_ = -1;
    bar_ = Bar::None;
    barShow_.snap(0);
    for (auto& b : blurred_) b.Reset();
    const wchar_t* name = PathFindFileNameW(path_.c_str());
    title_ = name && *name ? name : lang::tr(L"Снимок экрана");
    std::wstring t = title_;
    windowTitle = lang::trf(L"Разметка — {0}", {t});
    windowTitleRaw = true;

    // Размер окна: картинка 1:1 (точка снимка — точка экрана), не больше screenFraction рабочей области
    const auto& m = env_.cfg->theme().markup;
    toolbarPt_ = m.toolbarHeight;
    radiusPt_ = m.windowRadius;
    trafficXPt_ = m.trafficX;
    zoomable_ = true;
    unzoomed_.reset();
    const float s = env_.cfg->scaleFor(monitor.scale);
    const float workW = (float)(monitor.work.right - monitor.work.left) / s, workH = (float)(monitor.work.bottom - monitor.work.top) / s;
    const float chromeH = m.toolbarHeight + m.toolsHeight + 2 * m.canvasPad, chromeW = 2 * m.canvasPad;
    const float iw = (float)w / s, ih = (float)h / s;
    const float k = std::min({1.0f, (workW * m.screenFraction - chromeW) / iw, (workH * m.screenFraction - chromeH) / ih});
    const float ww = std::max(m.minWidth, iw * k + chromeW), wh = std::max(m.minHeight, ih * k + chromeH);
    openWindow(monitor, SIZE{(LONG)std::ceil(ww), (LONG)std::ceil(wh)});
    loadBitmaps();
    layout();
    invalidate();
    TLOG("markup: opened %ux%u", w, h);
    return true;
}

void MarkupWindow::loadBitmaps() {
    image_.Reset();
    for (auto& b : blurred_) b.Reset();
    if (pixels_.empty()) return;
    // D2D — премультиплицированная альфа (прозрачные углы снимка окна)
    std::vector<uint8_t> pm(pixels_);
    for (size_t i = 0; i < pm.size(); i += 4) {
        const uint8_t a = pm[i + 3];
        if (a == 255) continue;
        pm[i] = (uint8_t)(pm[i] * a / 255);
        pm[i + 1] = (uint8_t)(pm[i + 1] * a / 255);
        pm[i + 2] = (uint8_t)(pm[i + 2] * a / 255);
    }
    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    env_.dev->d2d->CreateBitmap(D2D1::SizeU(imgW_, imgH_), pm.data(), imgW_ * 4, &props, &image_);
}

// ───────────────────────────── раскладка ─────────────────────────────

void MarkupWindow::layout() {
    const auto& m = env_.cfg->theme().markup;
    buttons_.clear();
    const float bs = pt(m.button), gap = pt(m.buttonGap), gg = pt(m.groupGap);
    // Верхняя панель справа налево: «Готово», «⋯», «Скопировать», «Закрепить» | «Скрыть личное», «Перевести», «Текст»
    const float cy = titleHeight() / 2;
    float x = width_ - pt(14);
    {
        const Font f = design().font(m.doneText, scale(), DWRITE_FONT_WEIGHT_SEMI_BOLD);
        const float dw = std::ceil(design().measure(f, L"Готово")) + 2 * pt(m.donePad), dh = pt(m.doneHeight);
        buttons_.push_back(Button{kDone, RectF{x - dw, cy - dh / 2, dw, dh}, nullptr, L"Готово"});
        x -= dw + gg;
    }
    const std::pair<int, const char*> top[] = {{kMore, "ellipsis"}, {kCopy, "doc.on.doc"}, {kPin, "pin"},
                                               {kPrivacy, "eye.slash"}, {kTranslate, "character.bubble"}, {kLiveText, "text.viewfinder"}};
    for (size_t i = 0; i < std::size(top); ++i) {
        if (i == 3) x -= gg - gap; // две группы
        buttons_.push_back(Button{top[i].first, RectF{x - bs, cy - bs / 2, bs, bs}, top[i].second});
        x -= bs + gap;
    }
    // Строка инструментов — по центру: группы инструментов, цвет / толщина / настройки инструмента, отмена / повтор
    const float ty = titleHeight() + pt(m.toolsHeight) / 2;
    std::vector<std::pair<int, const char*>> row;
    std::vector<int> groupOf;
    int lastGroup = -1;
    for (const ToolInfo& t : kTools) {
        row.push_back({kToolBase + (int)t.tool, t.symbol});
        groupOf.push_back(t.group);
        lastGroup = t.group;
    }
    row.push_back({kColor, nullptr});
    groupOf.push_back(++lastGroup);
    row.push_back({kWidth, "lineweight"});
    groupOf.push_back(lastGroup);
    const bool options = tool_ == Tool::Blur || tool_ == Tool::Text ||
                         (selected_ >= 0 && selected_ < (int)shapes_.size() && (shapes_[selected_].kind == Tool::Blur || shapes_[selected_].kind == Tool::Text));
    if (options) {
        row.push_back({kOptions, "slider.horizontal.3"});
        groupOf.push_back(lastGroup);
    }
    row.push_back({kUndo, "arrow.uturn.backward"});
    groupOf.push_back(++lastGroup);
    row.push_back({kRedo, "arrow.uturn.forward"});
    groupOf.push_back(lastGroup);
    float total = 0;
    for (size_t i = 0; i < row.size(); ++i) total += bs + (i + 1 < row.size() ? (groupOf[i + 1] != groupOf[i] ? gg : gap) : 0);
    x = std::max(pt(12), (width_ - total) / 2);
    for (size_t i = 0; i < row.size(); ++i) {
        buttons_.push_back(Button{row[i].first, RectF{x, ty - bs / 2, bs, bs}, row[i].second});
        x += bs + (i + 1 < row.size() ? (groupOf[i + 1] != groupOf[i] ? gg : gap) : 0);
    }
    const float top0 = titleHeight() + pt(m.toolsHeight);
    canvas_ = RectF{pt(m.canvasPad), top0 + pt(m.canvasPad), width_ - 2 * pt(m.canvasPad), std::max(pt(40), height_ - top0 - 2 * pt(m.canvasPad))};
    updateView();
}

D2D1_RECT_F MarkupWindow::viewRegion() const {
    return tool_ == Tool::Crop ? D2D1::RectF(0, 0, (float)imgW_, (float)imgH_) : crop_;
}

void MarkupWindow::updateView() {
    const D2D1_RECT_F v = viewRegion();
    const float vw = std::max(1.0f, v.right - v.left), vh = std::max(1.0f, v.bottom - v.top);
    viewScale_ = std::min({1.0f, canvas_.w / vw, canvas_.h / vh});
    viewX_ = std::round(canvas_.cx() - vw * viewScale_ / 2 - v.left * viewScale_);
    viewY_ = std::round(canvas_.cy() - vh * viewScale_ / 2 - v.top * viewScale_);
}

D2D1_POINT_2F MarkupWindow::toDoc(POINT p) const { return pt2(((float)p.x - viewX_) / viewScale_, ((float)p.y - viewY_) / viewScale_); }
D2D1_POINT_2F MarkupWindow::toView(D2D1_POINT_2F d) const { return pt2(d.x * viewScale_ + viewX_, d.y * viewScale_ + viewY_); }

const MarkupWindow::Button* MarkupWindow::buttonAt(POINT p) const {
    for (const Button& b : buttons_)
        if (b.r.contains((float)p.x, (float)p.y)) return &b;
    return nullptr;
}

POINT MarkupWindow::testButton(int id) const {
    const RECT c = contentRect();
    for (const Button& b : buttons_)
        if (b.id == id) return POINT{c.left + (LONG)b.r.cx(), c.top + (LONG)b.r.cy()};
    for (const Button& b : barButtons())
        if (b.id == id) return POINT{c.left + (LONG)b.r.cx(), c.top + (LONG)b.r.cy()};
    return POINT{-1, -1};
}

// ───────────────────────────── плашка снизу ─────────────────────────────

RectF MarkupWindow::barRect() const {
    const auto& m = env_.cfg->theme().markup;
    const Font f = design().font(m.barText, scale(), DWRITE_FONT_WEIGHT_MEDIUM);
    float w = 0;
    if (!barText_.empty()) w += std::ceil(design().measureRaw(f, barText_) + f.tracking) + pt(4) + pt(28);
    // Кнопки — та же раскладка, что у barButtons (ширины по надписям)
    for (const Button& b : barButtonsAt(RectF{0, 0, 0, pt(m.barHeight)})) w += b.r.w + pt(4);
    if (bar_ == Bar::LiveText || bar_ == Bar::Translation) w += pt(8);
    const float h = pt(m.barHeight);
    w = std::min(w, canvas_.w);
    return RectF{canvas_.cx() - w / 2, canvas_.bottom() - pt(m.barBottom) - h, w, h};
}

std::vector<MarkupWindow::Button> MarkupWindow::barButtons() const { return barButtonsAt(barRect()); }

std::vector<MarkupWindow::Button> MarkupWindow::barButtonsAt(const RectF& r) const {
    std::vector<Button> out;
    if (bar_ != Bar::LiveText && bar_ != Bar::Translation) return out;
    const auto& m = env_.cfg->theme().markup;
    const Font bf = design().font(m.barText, scale(), DWRITE_FONT_WEIGHT_SEMI_BOLD);
    const float h = r.h - pt(8), y = r.y + pt(4);
    float x = r.right() - pt(4);
    auto add = [&](int id, const std::wstring& label) {
        const float w = label.empty() ? h : std::ceil(design().measure(bf, label) + bf.tracking) + pt(24);
        out.push_back(Button{id, RectF{x - w, y, w, h}, label.empty() ? "xmark" : nullptr, label});
        x -= w + pt(4);
    };
    if (bar_ == Bar::LiveText) {
        if (scan_ && !scan_->codes.empty()) {
            const std::wstring& t = scan_->codes.front().text;
            const bool link = t.rfind(L"http://", 0) == 0 || t.rfind(L"https://", 0) == 0;
            add(kBarQr, link ? L"Открыть ссылку" : L"Скопировать QR-код");
        }
        // Текста нет — нечего и копировать (плашка «Текст не найден» без кнопок)
        if (scan_ && !scan_->lines.empty()) add(kBarCopyAll, textFrom_ >= 0 ? L"Скопировать" : L"Скопировать весь текст");
    } else {
        add(kBarClose, L"");
        add(kBarCopyTranslation, L"Скопировать перевод");
        add(kBarOriginal, showTranslation_ ? L"Оригинал" : L"Перевод");
    }
    return out;
}

void MarkupWindow::restoreBar() {
    if (liveText_ && !scanning_) {
        bar_ = Bar::LiveText;
        barText_ = scan_ && scan_->empty() ? lang::tr(L"Текст не найден") : std::wstring();
        barShow_.setTarget(1, env_.cfg->motion().markup.bar);
    } else if (translation_ && showTranslation_) {
        bar_ = Bar::Translation;
        barText_ = languageName(translation_->from) + L" → " + languageName(translation_->to);
        barShow_.setTarget(1, env_.cfg->motion().markup.bar);
    } else {
        barShow_.setTarget(0, env_.cfg->motion().markup.bar);
    }
    invalidate();
}

void MarkupWindow::showToast(const std::wstring& text) {
    bar_ = Bar::Toast;
    barText_ = text;
    toastLeft_ = env_.cfg->motion().markup.toastHold;
    barShow_.setTarget(1, env_.cfg->motion().markup.bar);
    invalidate();
}

// ───────────────────────────── документ ─────────────────────────────

void MarkupWindow::pushUndo() {
    undo_.push_back(State{shapes_, crop_});
    if (undo_.size() > 200) undo_.erase(undo_.begin());
    redo_.clear();
    dirty_ = true;
}

void MarkupWindow::undo(bool redo) {
    finishText();
    auto& from = redo ? redo_ : undo_;
    auto& to = redo ? undo_ : redo_;
    if (from.empty()) return;
    to.push_back(State{shapes_, crop_});
    shapes_ = std::move(from.back().shapes);
    crop_ = from.back().crop;
    from.pop_back();
    selected_ = -1;
    dirty_ = true;
    privacy_ = std::any_of(shapes_.begin(), shapes_.end(), [](const Shape& s) { return s.automatic; }) ? privacy_ : PrivacyLevel::Off;
    prepareBlurs();
    layout();
    invalidate();
}

void MarkupWindow::setTool(Tool t) {
    finishText();
    if (tool_ == Tool::Crop && t != Tool::Crop) {
        // Обрезка применяется, когда уходят с инструмента (Return, другой инструмент)
        tool_ = t;
        layout();
    }
    tool_ = t;
    if (t != Tool::Select) selected_ = -1;
    if (liveText_ && t != Tool::Select) toggleLiveText();
    layout();
    invalidate();
}

void MarkupWindow::setColor(Color c) {
    color_ = c;
    if (selected_ >= 0 && selected_ < (int)shapes_.size()) {
        pushUndo();
        shapes_[selected_].color = c;
    }
    invalidate();
}

float MarkupWindow::widthFor(int i) const {
    const auto& m = env_.cfg->theme().markup;
    const float w[4] = {m.width1, m.width2, m.width3, m.width4};
    return w[std::clamp(i, 0, 3)];
}

void MarkupWindow::setWidth(float w) {
    if (selected_ >= 0 && selected_ < (int)shapes_.size() && shapes_[selected_].kind != Tool::Text && shapes_[selected_].kind != Tool::Step) {
        pushUndo();
        shapes_[selected_].width = w;
    }
    invalidate();
}

float MarkupWindow::blurSigma(int strength) const {
    const auto& m = env_.cfg->theme().markup;
    return strength <= 0 ? m.blurWeak : strength == 1 ? m.blurMedium : m.blurStrong;
}

ID2D1Bitmap1* MarkupWindow::blurred(int strength) {
    strength = std::clamp(strength, 0, 2);
    if (blurred_[strength] || !image_) return blurred_[strength].Get();
    // Размытая копия всей картинки — один раз на силу; фигуры размытия — её куски по своей форме
    auto* d2d = env_.dev->d2d.Get();
    ComPtr<ID2D1Effect> fx;
    ComPtr<ID2D1Bitmap1> out;
    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(d2d->CreateEffect(CLSID_D2D1GaussianBlur, &fx)) || FAILED(d2d->CreateBitmap(D2D1::SizeU(imgW_, imgH_), nullptr, 0, &props, &out))) return nullptr;
    fx->SetInput(0, image_.Get());
    fx->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, blurSigma(strength));
    fx->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
    fx->SetValue(D2D1_GAUSSIANBLUR_PROP_OPTIMIZATION, D2D1_GAUSSIANBLUR_OPTIMIZATION_QUALITY);
    // Только вне кадра (мышь, клавиши, экспорт): своё BeginDraw, обрезки и слои чужого кадра сюда не попадают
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

void MarkupWindow::prepareBlurs() {
    for (const Shape& s : shapes_)
        if (s.kind == Tool::Blur) blurred(s.strength);
}

D2D1_RECT_F MarkupWindow::bounds(const Shape& s) const {
    switch (s.kind) {
    case Tool::Pen:
    case Tool::Highlighter:
    case Tool::Line:
    case Tool::Arrow: {
        if (s.pts.empty()) return D2D1::RectF();
        D2D1_RECT_F r = D2D1::RectF(s.pts[0].x, s.pts[0].y, s.pts[0].x, s.pts[0].y);
        for (const auto& p : s.pts) r = D2D1::RectF(std::min(r.left, p.x), std::min(r.top, p.y), std::max(r.right, p.x), std::max(r.bottom, p.y));
        const float pad = s.width * (s.kind == Tool::Highlighter ? env_.cfg->theme().markup.highlighterWidth : 1.0f) / 2;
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

std::vector<D2D1_POINT_2F> MarkupWindow::handles(const Shape& s) const {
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

int MarkupWindow::hitHandle(D2D1_POINT_2F d) const {
    if (selected_ < 0 || selected_ >= (int)shapes_.size()) return -1;
    const auto hs = handles(shapes_[selected_]);
    const float r = pt(env_.cfg->theme().markup.handle + 4) / viewScale_;
    for (int i = 0; i < (int)hs.size(); ++i)
        if (dist(hs[i], d) <= r) return i;
    return -1;
}

int MarkupWindow::hitShape(D2D1_POINT_2F d) const {
    const float slop = pt(env_.cfg->theme().markup.hitSlop) / viewScale_;
    for (int i = (int)shapes_.size() - 1; i >= 0; --i) {
        const Shape& s = shapes_[i];
        const float hw = s.width / 2 + slop;
        switch (s.kind) {
        case Tool::Pen:
        case Tool::Highlighter: {
            const float w = (s.kind == Tool::Highlighter ? s.width * env_.cfg->theme().markup.highlighterWidth : s.width) / 2 + slop;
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

void MarkupWindow::moveShape(Shape& s, float dx, float dy) {
    for (auto& p : s.pts) p = pt2(p.x + dx, p.y + dy);
    s.rect = D2D1::RectF(s.rect.left + dx, s.rect.top + dy, s.rect.right + dx, s.rect.bottom + dy);
}

int MarkupWindow::testBlurShapes() const {
    return (int)std::count_if(shapes_.begin(), shapes_.end(), [](const Shape& s) { return s.kind == Tool::Blur; });
}

// ───────────────────────────── текст на картинке ─────────────────────────────

ComPtr<IDWriteTextLayout> MarkupWindow::textLayout(const Shape& s) const {
    const Font f = design().font(s.fontSize, 1.0f, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    ComPtr<IDWriteTextLayout> l;
    const std::wstring& t = s.text.empty() ? std::wstring(L" ") : s.text;
    if (!f.format || FAILED(env_.dev->dwrite->CreateTextLayout(t.c_str(), (UINT32)t.size(), f.format.Get(), 20000, 20000, &l))) return nullptr;
    l->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    l->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    l->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    return l;
}

void MarkupWindow::beginText(D2D1_POINT_2F at) {
    // По уже написанному тексту — править его; иначе новый
    for (int i = (int)shapes_.size() - 1; i >= 0; --i)
        if (shapes_[i].kind == Tool::Text && inRect(at, bounds(shapes_[i]))) {
            pushUndo();
            editing_ = selected_ = i;
            invalidate();
            return;
        }
    const auto& m = env_.cfg->theme().markup;
    pushUndo();
    Shape s;
    s.kind = Tool::Text;
    s.color = color_;
    s.textStyle = textStyle_;
    s.fontSize = textSize_ <= 0 ? m.textSmall : textSize_ == 1 ? m.textMedium : m.textLarge;
    s.rect = D2D1::RectF(at.x, at.y - s.fontSize * 0.6f, at.x, at.y);
    shapes_.push_back(s);
    editing_ = selected_ = (int)shapes_.size() - 1;
    invalidate();
}

void MarkupWindow::finishText() {
    if (editing_ < 0) return;
    if (editing_ < (int)shapes_.size() && shapes_[editing_].text.empty()) {
        shapes_.erase(shapes_.begin() + editing_);
        if (!undo_.empty()) undo_.pop_back(); // пустой текст — как не было
        selected_ = -1;
    }
    editing_ = -1;
    invalidate();
}

// ───────────────────────────── рисование фигур ─────────────────────────────

void MarkupWindow::drawShapes(ID2D1DeviceContext* d2d, bool exporting) {
    for (const Shape& s : shapes_) drawShape(d2d, s, exporting);
}

void MarkupWindow::drawShape(ID2D1DeviceContext* d2d, const Shape& s, bool exporting) {
    const auto& m = env_.cfg->theme().markup;
    auto* f = env_.dev->d2dFactory.Get();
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
        const float head = std::min(len * 0.6f, s.width * m.arrowHead + 6), hw = head * 0.55f;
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
            bb->SetTransform(D2D1::Matrix3x2F::Translation(-c.x, -c.y) * D2D1::Matrix3x2F::Scale(m.loupeZoom, m.loupeZoom) *
                             D2D1::Matrix3x2F::Translation(c.x, c.y));
            d2d->FillEllipse(e, bb.Get());
        }
        d2d->DrawEllipse(e, brush.Get(), std::max(2.0f, s.width));
        break;
    }
    case Tool::Hide: d2d->FillRectangle(norm(s.rect), brush.Get()); break;
    case Tool::Blur: {
        auto bb = bitmapBrush(blurred_[std::clamp(s.strength, 0, 2)].Get()); // готовится заранее (prepareBlurs): в кадре цель не меняем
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
                // Пока окно открыто — рамка того, что оставили (её можно взять и сдвинуть)
                brush->SetColor(D2D1::ColorF(1, 1, 1, 0.7f));
                d2d->DrawRectangle(r, brush.Get(), std::max(1.0f, 1.0f / viewScale_));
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

bool MarkupWindow::renderDocument(std::vector<uint8_t>& bgra, UINT& w, UINT& h) {
    finishText();
    if (!image_) return false;
    auto* d2d = env_.dev->d2d.Get();
    const D2D1_RECT_F c = norm(crop_);
    const LONG x0 = std::clamp((LONG)std::floor(c.left), 0L, (LONG)imgW_ - 1), y0 = std::clamp((LONG)std::floor(c.top), 0L, (LONG)imgH_ - 1);
    const LONG x1 = std::clamp((LONG)std::ceil(c.right), x0 + 1, (LONG)imgW_), y1 = std::clamp((LONG)std::ceil(c.bottom), y0 + 1, (LONG)imgH_);
    w = (UINT)(x1 - x0);
    h = (UINT)(y1 - y0);
    prepareBlurs(); // размытые копии — до своего кадра (их готовят на том же контексте)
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
    d2d->DrawBitmap(image_.Get(), D2D1::RectF(0, 0, (float)imgW_, (float)imgH_), 1.0f, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    drawShapes(d2d, true);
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
    // Обратно к обычной альфе (PNG, CF_DIB): цвет под прозрачными углами снимка окна — из исходника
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

// ───────────────────────────── кадр ─────────────────────────────

void MarkupWindow::drawBody(ID2D1DeviceContext* d2d, float a) {
    auto* f = env_.dev->d2dFactory.Get();
    const auto& m = env_.cfg->theme().markup;
    const Palette& pal = env_.cfg->palette();
    const bool dark = env_.cfg->isDark();
    D2D1_MATRIX_3X2_F base;
    d2d->GetTransform(&base);

    // Поле картинки (во всю ширину под панелью) и линия под панелью
    const float top0 = titleHeight() + pt(m.toolsHeight);
    if (auto shape = makeContinuousRect(f, D2D1::RectF(0, 0, width_, height_), windowRadius(), env_.cfg->theme().cornerExponent)) {
        // Поле — только внутри формы окна: квадратные нижние углы выходили за скругление окна и его кромку
        d2d->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), shape.Get()), nullptr);
        d2d->FillRectangle(D2D1::RectF(0, top0, width_, height_), col(pal.markupCanvas, a));
        d2d->PopLayer();
    }
    d2d->FillRectangle(D2D1::RectF(0, top0 - std::max(1.0f, std::round(pt(0.5f))), width_, top0), col(pal.groupSeparator, a));

    // Имя снимка и размер — справа от светофора [≈ заголовок панели инструментов Tahoe]
    {
        const auto& d = env_.cfg->theme().desktopWindows;
        const float x = trafficX() + 2 * pt(d.trafficPitch) + pt(d.traffic) / 2 + pt(18);
        float right = width_;
        for (const Button& b : buttons_)
            if (b.r.y < titleHeight()) right = std::min(right, b.r.x);
        const float cy = titleHeight() / 2;
        const Font tf = design().font(m.titleSize, scale(), DWRITE_FONT_WEIGHT_SEMI_BOLD);
        const Font sf = design().font(m.subtitleSize, scale());
        design().drawTextRaw(d2d, tf, title_, D2D1::RectF(x, cy - pt(17), right - pt(12), cy + pt(1)), col(active_ ? pal.label : pal.secondaryLabel, a));
        const D2D1_RECT_F cr = norm(crop_);
        const std::wstring size = std::to_wstring((int)std::lround(cr.right - cr.left)) + L" × " + std::to_wstring((int)std::lround(cr.bottom - cr.top));
        design().drawTextRaw(d2d, sf, size, D2D1::RectF(x, cy + pt(1), right - pt(12), cy + pt(16)), col(pal.secondaryLabel, a));
    }

    // Кнопки: капсулы групп [≈ панели инструментов Tahoe], выбранный инструмент — плашка и акцент
    {
        // Капсула за соседними кнопками одного ряда без больших промежутков
        const float gg = pt(m.groupGap), pad = pt(2);
        std::vector<RectF> caps;
        std::vector<Button> sorted(buttons_);
        std::sort(sorted.begin(), sorted.end(), [](const Button& x, const Button& y) { return x.r.y != y.r.y ? x.r.y < y.r.y : x.r.x < y.r.x; });
        for (const Button& b : sorted) {
            if (b.id == kDone) continue;
            if (!caps.empty() && std::abs(caps.back().cy() - b.r.cy()) < 1 && b.r.x - caps.back().right() < gg * 0.75f &&
                b.r.x - caps.back().right() > -pad * 3) {
                caps.back().w = b.r.right() + pad - caps.back().x;
            } else {
                caps.push_back(RectF{b.r.x - pad, b.r.y - pad, b.r.w + 2 * pad, b.r.h + 2 * pad});
            }
        }
        for (const RectF& c : caps) {
            d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(c), c.h / 2, c.h / 2), col(pal.toolbarButton, a));
            // [≈ Tahoe] кромка капсулы: в светлом оформлении белая капсула на белой панели иначе не видна
            const float lw = std::max(1.0f, std::round(pt(0.5f)));
            d2d->DrawRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.x + lw / 2, c.y + lw / 2, c.right() - lw / 2, c.bottom() - lw / 2), c.h / 2 - lw / 2,
                                                        c.h / 2 - lw / 2),
                                      col(pal.groupSeparator, a), lw);
        }
    }
    const Tool shownTool = tool_;
    for (const Button& b : buttons_) {
        const bool hot = hover_ == b.id, down = pressed_ == b.id;
        if (b.id == kDone) {
            const Color fill = active_ ? pal.accent : pal.button;
            d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(b.r), b.r.h / 2, b.r.h / 2), col(fill, a * (down ? 0.8f : 1.0f)));
            const Font fnt = design().font(m.doneText, scale(), DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Center);
            design().drawText(d2d, fnt, b.label, toD2D(b.r), col(active_ ? pal.accentText : pal.label, a), false);
            continue;
        }
        const bool on = (b.id >= kToolBase && b.id - kToolBase == (int)shownTool) || (b.id == kLiveText && liveText_) ||
                        (b.id == kTranslate && translation_ && showTranslation_) || (b.id == kPrivacy && privacy_ != PrivacyLevel::Off);
        const bool disabled = (b.id == kUndo && undo_.empty()) || (b.id == kRedo && redo_.empty());
        if (on || (hot && !disabled) || down) {
            const float inset = pt(2);
            const RectF r{b.r.x + inset, b.r.y + inset, b.r.w - 2 * inset, b.r.h - 2 * inset};
            d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(r), pt(m.buttonRadius), pt(m.buttonRadius)),
                                      col(on || down ? pal.markupToolOn : pal.markupHover, a));
        }
        Color ic = disabled ? pal.tertiaryLabel : (on ? pal.accent : pal.label);
        if (b.id == kColor) {
            // Цвет — кружок выбранного цвета с кольцом
            const float r = pt(m.buttonIcon) * 0.55f;
            d2d->FillEllipse(D2D1::Ellipse(pt2(b.r.cx(), b.r.cy()), r, r), col(color_, a));
            d2d->DrawEllipse(D2D1::Ellipse(pt2(b.r.cx(), b.r.cy()), r + pt(1.5f), r + pt(1.5f)), col(pal.secondaryLabel, a), std::max(1.0f, pt(1)));
            continue;
        }
        const char* sym = b.symbol;
        if (b.id == kPrivacy && privacy_ != PrivacyLevel::Off) sym = "eye.slash.fill";
        if (b.id == kPin) sym = "pin";
        if (b.id == kOptions && tool_ == Tool::Text) sym = "textformat.size";
        if (sym) design().drawSymbol(d2d, sym, pt2(b.r.cx(), b.r.cy()), pt(m.buttonIcon), col(ic, a));
    }
    // Справа в строке инструментов — название инструмента и клавиша [≈ Kadr «Стрелка · A»]
    {
        const ToolInfo& ti = toolInfo(hover_ >= kToolBase && hover_ < kToolBase + 100 ? (Tool)(hover_ - kToolBase) : tool_);
        float right = width_;
        for (const Button& b : buttons_)
            if (b.r.y > titleHeight()) right = std::max(right == width_ ? 0.0f : right, b.r.right());
        const float lx = right + pt(14), ty = titleHeight() + pt(m.toolsHeight) / 2;
        if (width_ - pt(12) - lx > pt(60)) {
            const Font sf = design().font(m.subtitleSize, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Trailing);
            const std::wstring hint = lang::tr(ti.name) + L" · " + std::wstring(1, ti.key);
            design().drawTextRaw(d2d, sf, hint, D2D1::RectF(lx, ty - pt(8), width_ - pt(14), ty + pt(8)), col(pal.secondaryLabel, a));
        }
    }

    // Картинка и фигуры — в координатах картинки
    d2d->PushAxisAlignedClip(toD2D(canvas_), D2D1_ANTIALIAS_MODE_ALIASED);
    d2d->SetTransform(D2D1::Matrix3x2F::Scale(viewScale_, viewScale_) * D2D1::Matrix3x2F::Translation(viewX_, viewY_) * base);
    const D2D1_RECT_F region = viewRegion();
    const D2D1_RECT_F crop = norm(crop_);
    if (image_) {
        // Тень под картинкой — как у снимка в Quick Look
        d2d->PushAxisAlignedClip(region, D2D1_ANTIALIAS_MODE_ALIASED);
        d2d->DrawBitmap(image_.Get(), D2D1::RectF(0, 0, (float)imgW_, (float)imgH_), a,
                        viewScale_ >= 0.999f ? D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR : D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        drawShapes(d2d, false);
        // Live Text: всё вокруг строк темнее, выделенные слова — цветом выделения
        if (liveText_ && scan_) {
            ComPtr<ID2D1SolidColorBrush> dim;
            d2d->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, m.textOverlay * a), &dim);
            ComPtr<ID2D1RectangleGeometry> all;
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
            // Строк нет (на картинке нет текста) — темнее вся. [M 02.11] Группа геометрий из пустого списка роняла оболочку:
            // D2DFactory::CreateGeometryGroup читает массив по нулевому указателю (vector::data() пустого — nullptr), дамп
            // crash.dmp пользователя — исключение c0000005 в CreateGeometryGroup+0x92 из MarkupWindow::drawBody
            ComPtr<ID2D1GeometryGroup> lines;
            ComPtr<ID2D1PathGeometry> rest;
            ComPtr<ID2D1GeometrySink> sink;
            if (parts.empty()) {
                d2d->FillRectangle(region, dim.Get());
            } else if (SUCCEEDED(f->CreateRectangleGeometry(region, &all)) &&
                       SUCCEEDED(f->CreateGeometryGroup(D2D1_FILL_MODE_WINDING, parts.data(), (UINT32)parts.size(), &lines)) &&
                       SUCCEEDED(f->CreatePathGeometry(&rest)) && SUCCEEDED(rest->Open(&sink)) &&
                       SUCCEEDED(all->CombineWithGeometry(lines.Get(), D2D1_COMBINE_MODE_EXCLUDE, nullptr, sink.Get())) && SUCCEEDED(sink->Close())) {
                d2d->FillGeometry(rest.Get(), dim.Get());
            }
            if (textFrom_ >= 0 && textTo_ >= 0) {
                const auto order = wordOrder();
                const int lo = std::min(textFrom_, textTo_), hi = std::max(textFrom_, textTo_);
                Color sc = pal.accent;
                sc.a = 0.38f;
                for (int i = lo; i <= hi && i < (int)order.size(); ++i) {
                    const RectF& wb = scan_->lines[order[i].first].words[order[i].second].box;
                    d2d->FillRectangle(D2D1::RectF(wb.x - 1, wb.y - 1, wb.right() + 1, wb.bottom() + 1), col(sc, a));
                }
            }
        }
        // Перевод поверх строк [≈ Kadr: фон строки — цвет вокруг неё, текст — контрастный]
        if (translation_ && showTranslation_ && scan_) {
            for (size_t i = 0; i < scan_->lines.size() && i < translation_->lines.size(); ++i) {
                const TextLine& l = scan_->lines[i];
                const RectF box{l.box.x - 2, l.box.y - 2, l.box.w + 4, l.box.h + 4};
                const Color bg = sampleBackground(box);
                d2d->FillRectangle(toD2D(box), col(bg, a));
                float size = std::max(6.0f, l.box.h * 0.82f);
                Font fnt = design().font(size, 1.0f, DWRITE_FONT_WEIGHT_REGULAR);
                const float tw = design().measureRaw(fnt, translation_->lines[i]);
                if (tw > box.w && tw > 0) {
                    size = std::max(size * 0.6f, size * box.w / tw);
                    fnt = design().font(size, 1.0f, DWRITE_FONT_WEIGHT_REGULAR);
                }
                design().drawTextRaw(d2d, fnt, translation_->lines[i], D2D1::RectF(box.x + 1, box.y, box.x + std::max(box.w, tw) + 4, box.bottom()),
                                     col(onColor(bg), a), false);
            }
        }
        d2d->PopAxisAlignedClip();
        // Обрезка: вне рамки темнее, рамка с ручками
        if (tool_ == Tool::Crop) {
            ComPtr<ID2D1SolidColorBrush> dim;
            d2d->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0.5f * a), &dim);
            d2d->FillRectangle(D2D1::RectF(0, 0, (float)imgW_, crop.top), dim.Get());
            d2d->FillRectangle(D2D1::RectF(0, crop.bottom, (float)imgW_, (float)imgH_), dim.Get());
            d2d->FillRectangle(D2D1::RectF(0, crop.top, crop.left, crop.bottom), dim.Get());
            d2d->FillRectangle(D2D1::RectF(crop.right, crop.top, (float)imgW_, crop.bottom), dim.Get());
            const float lw = std::max(1.0f, pt(1.5f)) / viewScale_;
            d2d->DrawRectangle(crop, col(Color{1, 1, 1, 0.95f}, a), lw);
            const float hl = pt(14) / viewScale_, ht = pt(4) / viewScale_;
            const D2D1_POINT_2F cs[4] = {pt2(crop.left, crop.top), pt2(crop.right, crop.top), pt2(crop.left, crop.bottom), pt2(crop.right, crop.bottom)};
            for (int i = 0; i < 4; ++i) {
                const float sx = i % 2 ? -1.0f : 1.0f, sy = i / 2 ? -1.0f : 1.0f;
                d2d->FillRectangle(norm(D2D1::RectF(cs[i].x, cs[i].y, cs[i].x + sx * hl, cs[i].y + sy * ht)), col(Color{1, 1, 1, 1}, a));
                d2d->FillRectangle(norm(D2D1::RectF(cs[i].x, cs[i].y, cs[i].x + sx * ht, cs[i].y + sy * hl)), col(Color{1, 1, 1, 1}, a));
            }
        }
        // Выбранная фигура: рамка и ручки (у набираемого текста — курсор)
        if (selected_ >= 0 && selected_ < (int)shapes_.size() && tool_ != Tool::Crop) {
            const Shape& s = shapes_[selected_];
            const float lw = std::max(1.0f, pt(1)) / viewScale_;
            const D2D1_RECT_F bb = bounds(s);
            ComPtr<ID2D1StrokeStyle> dash;
            const float dashes[] = {4, 3};
            f->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_CAP_STYLE_FLAT, D2D1_LINE_JOIN_MITER, 10,
                                                             D2D1_DASH_STYLE_CUSTOM),
                                 dashes, 2, &dash);
            if (s.kind != Tool::Line && s.kind != Tool::Arrow)
                d2d->DrawRectangle(D2D1::RectF(bb.left - 2 / viewScale_, bb.top - 2 / viewScale_, bb.right + 2 / viewScale_, bb.bottom + 2 / viewScale_),
                                   col(pal.accent, a), lw, dash.Get());
            const float hr = pt(m.handle) / viewScale_;
            for (const auto& h : handles(s)) {
                d2d->FillEllipse(D2D1::Ellipse(h, hr + lw, hr + lw), col(pal.accent, a));
                d2d->FillEllipse(D2D1::Ellipse(h, hr, hr), col(Color{1, 1, 1, 1}, a));
            }
            if (editing_ == selected_ && s.kind == Tool::Text) {
                // Курсор ввода — в конце текста
                if (auto l = textLayout(s)) {
                    DWRITE_HIT_TEST_METRICS hm{};
                    float cx = 0, cy = 0;
                    l->HitTestTextPosition((UINT32)s.text.size(), FALSE, &cx, &cy, &hm);
                    if (s.text.empty()) cx = 0;
                    const float ch = hm.height > 0 ? hm.height : s.fontSize * 1.2f;
                    d2d->FillRectangle(D2D1::RectF(s.rect.left + cx, s.rect.top + cy, s.rect.left + cx + std::max(1.5f, s.fontSize * 0.07f), s.rect.top + cy + ch),
                                       col(pal.accent, a));
                }
            }
        }
    }
    d2d->SetTransform(base);
    d2d->PopAxisAlignedClip();

    // Плашка снизу: «Скопировано», «Распознаю текст…», Live Text, перевод
    const float bs = (float)barShow_.value();
    if (bs > 0.01f && bar_ != Bar::None) {
        const RectF r = barRect();
        const float k = 0.9f + 0.1f * bs, oy = (1 - bs) * pt(8);
        D2D1_MATRIX_3X2_F was;
        d2d->GetTransform(&was);
        d2d->SetTransform(D2D1::Matrix3x2F::Scale(k, k, pt2(r.cx(), r.cy())) * D2D1::Matrix3x2F::Translation(0, oy) * was);
        d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(r), pt(m.barRadius), pt(m.barRadius)), col(pal.markupBar, a * bs));
        d2d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(r), pt(m.barRadius), pt(m.barRadius)), col(pal.groupSeparator, a * bs), std::max(1.0f, pt(0.5f)));
        const auto bb = barButtons();
        float textRight = r.right() - pt(14);
        for (const Button& b : bb) textRight = std::min(textRight, b.r.x - pt(6));
        if (!barText_.empty()) {
            const Font fnt = design().font(m.barText, scale(), DWRITE_FONT_WEIGHT_MEDIUM, bb.empty() ? TextAlign::Center : TextAlign::Leading);
            design().drawTextRaw(d2d, fnt, barText_, D2D1::RectF(r.x + pt(14), r.y, bb.empty() ? r.right() - pt(14) : textRight, r.bottom()),
                                 col(dark ? Color{1, 1, 1, 0.9f} : pal.label, a * bs), false);
        }
        for (const Button& b : bb) {
            const bool hot = hover_ == b.id;
            d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(b.r), b.r.h / 2, b.r.h / 2), col(hot ? pal.markupToolOn : pal.markupHover, a * bs));
            if (b.symbol) {
                design().drawSymbol(d2d, b.symbol, pt2(b.r.cx(), b.r.cy()), pt(m.barText), col(pal.label, a * bs));
            } else {
                const Font fnt = design().font(m.barText, scale(), DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Center);
                design().drawText(d2d, fnt, b.label, toD2D(b.r), col(pal.label, a * bs), false);
            }
        }
        d2d->SetTransform(was);
    }
}

bool MarkupWindow::bodyTick(double dt) {
    bool anim = false;
    if (bar_ == Bar::Toast && toastLeft_ > 0) {
        toastLeft_ -= dt;
        if (toastLeft_ <= 0) restoreBar();
        anim = true;
    }
    if (!barShow_.resting()) {
        barShow_.step(dt);
        anim = true;
        if (barShow_.resting() && barShow_.target() == 0 && bar_ == Bar::Toast) bar_ = Bar::None;
    }
    return anim;
}

// ───────────────────────────── мышь ─────────────────────────────

void MarkupWindow::resizeTo(POINT now) {
    // Новый прямоугольник окна от того, что было при нажатии, — не меньше 0.75 от minWidth × minHeight
    const auto& mk = env_.cfg->theme().markup;
    const LONG dx = now.x - sizeFrom_.x, dy = now.y - sizeFrom_.y;
    RECT r = sizeRect_;
    const LONG minW = (LONG)std::ceil(pt(mk.minWidth) * 0.75f), minH = (LONG)std::ceil(pt(mk.minHeight) * 0.75f);
    if (sizing_ & 1) r.left = std::min(r.left + dx, r.right - minW);
    if (sizing_ & 4) r.right = std::max(r.right + dx, r.left + minW);
    if (sizing_ & 2) r.top = std::min(r.top + dy, r.bottom - minH);
    if (sizing_ & 8) r.bottom = std::max(r.bottom + dy, r.top + minH);
    const RECT cur = contentRect();
    if (EqualRect(&r, &cur)) return;
    reshow(r);
    width_ = (float)(r.right - r.left);
    height_ = (float)(r.bottom - r.top);
    updateHitRegion();
    unzoomed_.reset();
    layout();
    invalidate();
}

void MarkupWindow::testResize(int dx, int dy) {
    sizing_ = 4 | 8;
    sizeRect_ = contentRect();
    sizeFrom_ = POINT{0, 0};
    resizeTo(POINT{dx, dy});
    sizing_ = 0;
}

unsigned MarkupWindow::edgeAt(POINT p) const {
    // Полоса у края окна (как рамка изменения размера у окон Mac — снаружи её нет: окно без поля ввода за краем)
    const float band = pt(5), x = (float)p.x, y = (float)p.y;
    unsigned e = 0;
    if (x < band) e |= 1;
    if (x >= width_ - band) e |= 4;
    if (y < band) e |= 2;
    if (y >= height_ - band) e |= 8;
    return e;
}

LPCWSTR MarkupWindow::cursorAt(POINT p) {
    if (const unsigned e = sizing_ ? sizing_ : edgeAt(p)) {
        if ((e & 1 && e & 2) || (e & 4 && e & 8)) return IDC_SIZENWSE;
        if ((e & 4 && e & 2) || (e & 1 && e & 8)) return IDC_SIZENESW;
        return e & 5 ? IDC_SIZEWE : IDC_SIZENS;
    }
    if (buttonAt(p)) return nullptr;
    for (const Button& b : barButtons())
        if (b.r.contains((float)p.x, (float)p.y)) return nullptr;
    if (!canvas_.contains((float)p.x, (float)p.y)) return nullptr;
    const D2D1_POINT_2F d = toDoc(p);
    if (liveText_) return wordAt(d) >= 0 ? IDC_IBEAM : nullptr;
    switch (tool_) {
    case Tool::Select:
        if (hitHandle(d) >= 0) return IDC_SIZEALL;
        return hitShape(d) >= 0 ? IDC_SIZEALL : nullptr;
    case Tool::Text: return IDC_IBEAM;
    case Tool::Eraser: return IDC_HAND;
    case Tool::Crop: return IDC_CROSS;
    default: return IDC_CROSS;
    }
}

bool MarkupWindow::bodyMouse(UINT msg, POINT p) {
    mouse_ = p;
    const D2D1_POINT_2F d = toDoc(p);
    switch (msg) {
    case WM_MOUSELEAVE:
        if (hover_) {
            hover_ = 0;
            invalidate();
        }
        return false;
    case WM_MOUSEMOVE: {
        if (sizing_) {
            POINT now;
            GetCursorPos(&now);
            resizeTo(now);
            return true;
        }
        int h = 0;
        if (const Button* b = buttonAt(p)) h = b->id;
        for (const Button& b : barButtons())
            if (b.r.contains((float)p.x, (float)p.y)) h = b.id;
        if (h != hover_) {
            hover_ = h;
            invalidate();
        }
        if (grab_ == Grab::None) return false;
        const float dx = d.x - grabLast_.x, dy = d.y - grabLast_.y;
        if (std::abs(d.x - grabFrom_.x) + std::abs(d.y - grabFrom_.y) > 1.5f / viewScale_) grabMoved_ = true;
        const bool shift = GetKeyState(VK_SHIFT) < 0;
        switch (grab_) {
        case Grab::Draw: {
            if (shapes_.empty()) break;
            Shape& s = shapes_.back();
            if (s.kind == Tool::Pen || s.kind == Tool::Highlighter || (s.kind == Tool::Blur && s.blur == BlurKind::Brush)) {
                if (s.pts.empty() || dist(s.pts.back(), d) > 1.0f / viewScale_) s.pts.push_back(d);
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
                    D2D1_RECT_F r = norm(s.rect);
                    if (grabHandle_ % 2 == 0) r.left = d.x;
                    else r.right = d.x;
                    if (grabHandle_ < 2) r.top = d.y;
                    else r.bottom = d.y;
                    s.rect = r;
                }
            }
            break;
        case Grab::Crop: {
            D2D1_RECT_F r = cropFrom_;
            const float W = (float)imgW_, H = (float)imgH_;
            const D2D1_POINT_2F c = pt2(std::clamp(d.x, 0.0f, W), std::clamp(d.y, 0.0f, H));
            if (grabHandle_ == 4) { // сдвинуть
                const float w = r.right - r.left, h = r.bottom - r.top;
                const float x = std::clamp(r.left + (d.x - grabFrom_.x), 0.0f, W - w), y = std::clamp(r.top + (d.y - grabFrom_.y), 0.0f, H - h);
                r = D2D1::RectF(x, y, x + w, y + h);
            } else if (grabHandle_ == 5) { // новая рамка
                r = D2D1::RectF(std::clamp(grabFrom_.x, 0.0f, W), std::clamp(grabFrom_.y, 0.0f, H), c.x, c.y);
            } else {
                if (grabHandle_ % 2 == 0) r.left = c.x;
                else r.right = c.x;
                if (grabHandle_ < 2) r.top = c.y;
                else r.bottom = c.y;
            }
            crop_ = norm(r);
            break;
        }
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
        invalidate();
        return true;
    }
    case WM_LBUTTONDOWN: {
        if (const unsigned e = edgeAt(p)) {
            sizing_ = e;
            GetCursorPos(&sizeFrom_);
            sizeRect_ = contentRect();
            return true;
        }
        if (const Button* b = buttonAt(p)) {
            pressed_ = b->id;
            invalidate();
            return true;
        }
        for (const Button& b : barButtons())
            if (b.r.contains((float)p.x, (float)p.y)) {
                pressed_ = b.id;
                return true;
            }
        if (!canvas_.contains((float)p.x, (float)p.y)) return false; // пустое место панели — окно тянется
        grabFrom_ = grabLast_ = d;
        grabMoved_ = false;
        grabDirty_ = dirty_;
        if (liveText_) {
            textFrom_ = textTo_ = wordAt(d);
            grab_ = Grab::TextSelect;
            invalidate();
            return true;
        }
        if (editing_ >= 0) {
            const bool inside = editing_ < (int)shapes_.size() && inRect(d, bounds(shapes_[editing_]));
            finishText();
            if (inside) return true;
            if (tool_ == Tool::Text) return true; // щелчок мимо набираемого текста — только закончить его
        }
        switch (tool_) {
        case Tool::Select: {
            if (const int h = hitHandle(d); h >= 0) {
                pushUndo();
                grab_ = Grab::Handle;
                grabHandle_ = h;
            } else if (const int i = hitShape(d); i >= 0) {
                pushUndo();
                selected_ = i;
                grab_ = Grab::Move;
                if (shapes_[i].kind != Tool::Blur) color_ = shapes_[i].color; // кнопка цвета — цвет выбранной фигуры
                layout();
            } else {
                selected_ = -1;
                layout();
            }
            break;
        }
        case Tool::Eraser:
            pushUndo();
            grab_ = Grab::Erase;
            for (int i = hitShape(d); i >= 0; i = hitShape(d)) shapes_.erase(shapes_.begin() + i);
            selected_ = -1;
            break;
        case Tool::Crop: {
            pushUndo();
            cropFrom_ = norm(crop_);
            grab_ = Grab::Crop;
            const D2D1_POINT_2F cs[4] = {pt2(cropFrom_.left, cropFrom_.top), pt2(cropFrom_.right, cropFrom_.top), pt2(cropFrom_.left, cropFrom_.bottom),
                                         pt2(cropFrom_.right, cropFrom_.bottom)};
            grabHandle_ = -1;
            const float r = pt(14) / viewScale_;
            for (int i = 0; i < 4 && grabHandle_ < 0; ++i)
                if (dist(cs[i], d) <= r) grabHandle_ = i;
            if (grabHandle_ < 0) grabHandle_ = inRect(d, cropFrom_) ? 4 : 5;
            break;
        }
        case Tool::Text: beginText(d); break;
        case Tool::Step: {
            pushUndo();
            Shape s;
            s.kind = Tool::Step;
            s.color = color_;
            s.width = env_.cfg->theme().markup.stepRadius * std::sqrt(widthFor(widthIndex_) / widthFor(1));
            s.rect = D2D1::RectF(d.x, d.y, d.x, d.y);
            int n = 0;
            for (const Shape& o : shapes_)
                if (o.kind == Tool::Step) n = std::max(n, o.number);
            s.number = n + 1;
            shapes_.push_back(s);
            selected_ = (int)shapes_.size() - 1;
            break;
        }
        default: {
            pushUndo();
            Shape s;
            s.kind = tool_;
            s.color = tool_ == Tool::Hide && sameColor(color_, env_.cfg->palette().red) ? Color{0, 0, 0, 1} : color_;
            s.width = widthFor(widthIndex_);
            s.blur = blurKind_;
            s.strength = blurStrength_;
            if (tool_ == Tool::Pen || tool_ == Tool::Highlighter || (tool_ == Tool::Blur && blurKind_ == BlurKind::Brush)) s.pts = {d};
            else if (tool_ == Tool::Line || tool_ == Tool::Arrow) s.pts = {d, d};
            else s.rect = D2D1::RectF(d.x, d.y, d.x, d.y);
            shapes_.push_back(s);
            selected_ = -1;
            grab_ = Grab::Draw;
            break;
        }
        }
        if (tool_ == Tool::Step || tool_ == Tool::Text) grab_ = Grab::None;
        prepareBlurs();
        invalidate();
        return true;
    }
    case WM_LBUTTONUP: {
        if (sizing_) {
            sizing_ = 0;
            return true;
        }
        if (pressed_) {
            const int id = pressed_;
            pressed_ = 0;
            invalidate();
            const Button* b = buttonAt(p);
            bool inBar = false;
            for (const Button& bb : barButtons())
                if (bb.id == id && bb.r.contains((float)p.x, (float)p.y)) inBar = true;
            if ((b && b->id == id) || inBar) {
                const RECT c = contentRect();
                RectF r = b ? b->r : RectF{};
                press(id, POINT{c.left + (LONG)r.x, c.top + (LONG)(r.bottom() + pt(4))});
            }
            return true;
        }
        if (grab_ == Grab::None) return false;
        const Grab was = grab_;
        grab_ = Grab::None;
        if (was == Grab::Draw && !shapes_.empty()) {
            // Случайный щелчок без протяжки — фигуры нет
            const Shape& s = shapes_.back();
            const D2D1_RECT_F bb = bounds(s);
            const bool tiny = (s.kind == Tool::Line || s.kind == Tool::Arrow) ? dist(s.pts[0], s.pts[1]) < 3
                              : (s.kind == Tool::Pen || s.kind == Tool::Highlighter || (s.kind == Tool::Blur && s.blur == BlurKind::Brush))
                                  ? false
                                  : (bb.right - bb.left < 3 || bb.bottom - bb.top < 3);
            if (tiny) {
                shapes_.pop_back();
                if (!undo_.empty()) undo_.pop_back();
                dirty_ = grabDirty_;
            } else {
                shapes_.back().rect = norm(shapes_.back().rect);
                if (s.kind != Tool::Pen && s.kind != Tool::Highlighter) selected_ = (int)shapes_.size() - 1;
            }
        } else if ((was == Grab::Move || was == Grab::Handle) && !grabMoved_ && !undo_.empty()) {
            undo_.pop_back(); // только выбрали — правки не было
            dirty_ = grabDirty_;
        } else if (was == Grab::Crop) {
            D2D1_RECT_F c = norm(crop_);
            if (c.right - c.left < 4 || c.bottom - c.top < 4) crop_ = cropFrom_;
            else crop_ = D2D1::RectF(std::round(c.left), std::round(c.top), std::round(c.right), std::round(c.bottom));
            if (!grabMoved_ && !undo_.empty()) {
                undo_.pop_back();
                dirty_ = grabDirty_;
            }
        } else if (was == Grab::Erase && !undo_.empty() && undo_.back().shapes.size() == shapes_.size()) {
            undo_.pop_back(); // ничего не стёрли
            dirty_ = grabDirty_;
        } else if (was == Grab::TextSelect) {
            restoreBar(); // кнопка плашки: «Скопировать» выделенное или весь текст
        }
        if (was == Grab::Move || was == Grab::Handle) {
            if (selected_ >= 0 && selected_ < (int)shapes_.size()) shapes_[selected_].rect = shapes_[selected_].kind == Tool::Step || shapes_[selected_].kind == Tool::Text
                                                                                                ? shapes_[selected_].rect
                                                                                                : norm(shapes_[selected_].rect);
        }
        layout();
        invalidate();
        return true;
    }
    default: return false;
    }
}

// ───────────────────────────── клавиатура ─────────────────────────────

bool MarkupWindow::bodyKey(UINT msg, WPARAM wp) {
    const bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    if (editing_ >= 0 && editing_ < (int)shapes_.size()) {
        Shape& s = shapes_[editing_];
        if (msg == WM_CHAR) {
            if (wp == 8) {
                if (!s.text.empty()) s.text.pop_back();
            } else if (wp == 13) {
                s.text += L'\n';
            } else if (wp == 22) { // Ctrl+V
                if (OpenClipboard(inputWindow())) {
                    if (HANDLE h = GetClipboardData(CF_UNICODETEXT))
                        if (const auto* t = (const wchar_t*)GlobalLock(h)) {
                            std::wstring add = t;
                            add.erase(std::remove(add.begin(), add.end(), L'\r'), add.end());
                            s.text += add.substr(0, 2000);
                            GlobalUnlock(h);
                        }
                    CloseClipboard();
                }
            } else if (wp >= 32 && wp != 127) {
                s.text += (wchar_t)wp;
            }
            dirty_ = true;
            invalidate();
            return true;
        }
        if (msg == WM_KEYDOWN && wp == VK_ESCAPE) {
            finishText();
            return true;
        }
        return msg == WM_KEYDOWN && !(ctrl && (wp == 'Z' || wp == 'Y'));
    }
    if (msg == WM_CHAR) return true;
    if (msg != WM_KEYDOWN) return false;
    if (ctrl) {
        switch (wp) {
        case 'Z': undo(shift); return true;
        case 'Y': undo(true); return true;
        case 'C':
            if (liveText_ && textFrom_ >= 0) {
                if (onCopyText) onCopyText(selectedText());
                showToast(lang::tr(L"Текст скопирован"));
            } else {
                copyImage();
            }
            return true;
        case 'S':
            if (shift) saveAs();
            else saveNow();
            return true;
        case 'D': press(kPin, POINT{}); return true;
        case 'A':
            if (liveText_) testSelectAllText();
            return true;
        default: return false;
        }
    }
    switch (wp) {
    case VK_DELETE:
    case VK_BACK:
        if (selected_ >= 0 && selected_ < (int)shapes_.size()) {
            pushUndo();
            shapes_.erase(shapes_.begin() + selected_);
            selected_ = -1;
            invalidate();
        }
        return true;
    case VK_RETURN:
        if (tool_ == Tool::Crop) setTool(Tool::Select);
        else done();
        return true;
    case VK_OEM_4: // [ и ] — тоньше и толще [≈ Kadr]
    case VK_OEM_6:
        widthIndex_ = std::clamp(widthIndex_ + (wp == VK_OEM_6 ? 1 : -1), 0, 3);
        setWidth(widthFor(widthIndex_));
        showToast(lang::tr(widthIndex_ == 0 ? L"Тонкая" : widthIndex_ == 1 ? L"Средняя" : widthIndex_ == 2 ? L"Толстая" : L"Очень толстая"));
        return true;
    case VK_ESCAPE:
        // Сначала — снять выбор, режим текста, инструмент; потом уже закрыть окно
        if (liveText_) {
            toggleLiveText();
            return true;
        }
        if (bar_ == Bar::Translation) {
            press(kBarClose, POINT{});
            return true;
        }
        if (selected_ >= 0 || tool_ != Tool::Select) {
            selected_ = -1;
            setTool(Tool::Select);
            return true;
        }
        return false;
    default: break;
    }
    for (const ToolInfo& t : kTools)
        if ((WPARAM)t.key == wp) {
            setTool(t.tool);
            return true;
        }
    return false;
}

// ───────────────────────────── действия ─────────────────────────────

void MarkupWindow::press(int id, POINT anchor) {
    const Palette& pal = env_.cfg->palette();
    auto item = [](const wchar_t* title, bool checked, std::function<void()> fn, const char* icon = nullptr) {
        MenuItem m;
        m.title = lang::tr(title);
        m.raw = true;
        m.checked = checked;
        if (icon) m.icon = icon;
        m.action = std::move(fn);
        return m;
    };
    if (id >= kToolBase && id < kToolBase + 100) {
        const Tool t = (Tool)(id - kToolBase);
        // Второе нажатие на размытие или текст — их настройки (как у Mac: у фигур — меню стиля)
        if (t == tool_ && (t == Tool::Blur || t == Tool::Text)) press(kOptions, anchor);
        else setTool(t);
        return;
    }
    switch (id) {
    case kUndo: undo(false); return;
    case kRedo: undo(true); return;
    case kColor: {
        std::vector<MenuItem> items;
        const std::pair<const wchar_t*, Color> colors[] = {{L"Красный", pal.red},     {L"Оранжевый", pal.orange}, {L"Жёлтый", pal.yellow},
                                                           {L"Зелёный", pal.green},   {L"Синий", pal.blue},       {L"Фиолетовый", pal.purple},
                                                           {L"Чёрный", Color{0, 0, 0, 1}}, {L"Белый", Color{1, 1, 1, 1}}};
        for (const auto& [name, c] : colors) {
            MenuItem m = item(name, sameColor(c, color_), [this, c = c] { setColor(c); });
            m.dotColor = c;
            items.push_back(m);
        }
        if (onPopupMenu) onPopupMenu(std::move(items), anchor);
        return;
    }
    case kWidth: {
        std::vector<MenuItem> items;
        const wchar_t* names[4] = {L"Тонкая", L"Средняя", L"Толстая", L"Очень толстая"};
        const float cur = selected_ >= 0 && selected_ < (int)shapes_.size() ? shapes_[selected_].width : widthFor(widthIndex_);
        for (int i = 0; i < 4; ++i)
            items.push_back(item(names[i], std::abs(widthFor(i) - cur) < 0.01f, [this, i] {
                widthIndex_ = i;
                setWidth(widthFor(i));
            }));
        if (onPopupMenu) onPopupMenu(std::move(items), anchor);
        return;
    }
    case kOptions: {
        std::vector<MenuItem> items;
        Shape* sel = selected_ >= 0 && selected_ < (int)shapes_.size() ? &shapes_[selected_] : nullptr;
        const Tool kind = sel ? sel->kind : tool_;
        if (kind == Tool::Blur) {
            items.push_back(MenuItem::section(L"Размытие"));
            const std::pair<const wchar_t*, BlurKind> kinds[] = {
                {L"Прямоугольник", BlurKind::Rect}, {L"Овал", BlurKind::Oval}, {L"Кисть", BlurKind::Brush}, {L"Всё вокруг рамки", BlurKind::Outside}};
            for (const auto& [name, k] : kinds)
                items.push_back(item(name, (sel ? sel->blur : blurKind_) == k, [this, k = k] { blurKind_ = k; }));
            items.push_back(MenuItem::sep());
            items.push_back(MenuItem::section(L"Сила"));
            const wchar_t* strengths[3] = {L"Слабое", L"Среднее", L"Сильное"};
            for (int i = 0; i < 3; ++i)
                items.push_back(item(strengths[i], (sel ? sel->strength : blurStrength_) == i, [this, i] {
                    blurStrength_ = i;
                    if (selected_ >= 0 && selected_ < (int)shapes_.size() && shapes_[selected_].kind == Tool::Blur) {
                        pushUndo();
                        shapes_[selected_].strength = i;
                    }
                    prepareBlurs();
                    invalidate();
                }));
        } else if (kind == Tool::Text) {
            items.push_back(MenuItem::section(L"Стиль"));
            const std::pair<const wchar_t*, TextStyle> styles[] = {
                {L"Без фона", TextStyle::Plain}, {L"С фоном", TextStyle::Filled}, {L"Обводка", TextStyle::Outline}, {L"Выноска", TextStyle::Callout}};
            for (const auto& [name, st] : styles)
                items.push_back(item(name, (sel ? sel->textStyle : textStyle_) == st, [this, st = st] {
                    textStyle_ = st;
                    if (selected_ >= 0 && selected_ < (int)shapes_.size() && shapes_[selected_].kind == Tool::Text) {
                        pushUndo();
                        shapes_[selected_].textStyle = st;
                    }
                    invalidate();
                }));
            items.push_back(MenuItem::sep());
            items.push_back(MenuItem::section(L"Размер"));
            const wchar_t* sizes[3] = {L"Маленький", L"Средний", L"Большой"};
            for (int i = 0; i < 3; ++i)
                items.push_back(item(sizes[i], textSize_ == i, [this, i] {
                    textSize_ = i;
                    const auto& m = env_.cfg->theme().markup;
                    if (selected_ >= 0 && selected_ < (int)shapes_.size() && shapes_[selected_].kind == Tool::Text) {
                        pushUndo();
                        shapes_[selected_].fontSize = i == 0 ? m.textSmall : i == 1 ? m.textMedium : m.textLarge;
                    }
                    invalidate();
                }));
        }
        if (!items.empty() && onPopupMenu) onPopupMenu(std::move(items), anchor);
        return;
    }
    case kLiveText: toggleLiveText(); return;
    case kTranslate:
        if (translation_) {
            showTranslation_ = !showTranslation_;
            bar_ = Bar::Translation;
            barShow_.setTarget(showTranslation_ ? 1 : 0, env_.cfg->motion().markup.bar);
            if (!showTranslation_) bar_ = Bar::None;
            invalidate();
        } else {
            startTranslate();
        }
        return;
    case kPrivacy: {
        std::vector<MenuItem> items;
        items.push_back(MenuItem::section(L"Скрыть личное"));
        items.push_back(item(L"Почты, телефоны и карты", privacy_ == PrivacyLevel::Basic, [this] { applyPrivacy(PrivacyLevel::Basic); }));
        items.push_back(item(L"Ещё имена, адреса, коды и пароли", privacy_ == PrivacyLevel::Strict, [this] { applyPrivacy(PrivacyLevel::Strict); }));
        items.push_back(item(L"Весь текст", privacy_ == PrivacyLevel::All, [this] { applyPrivacy(PrivacyLevel::All); }));
        items.push_back(MenuItem::sep());
        MenuItem off = item(L"Не скрывать", privacy_ == PrivacyLevel::Off, [this] { applyPrivacy(PrivacyLevel::Off); });
        off.enabled = privacy_ != PrivacyLevel::Off;
        items.push_back(off);
        if (onPopupMenu) onPopupMenu(std::move(items), anchor);
        return;
    }
    case kPin: {
        std::vector<uint8_t> px;
        UINT w = 0, h = 0;
        if (renderDocument(px, w, h) && onPin) onPin(std::move(px), w, h);
        return;
    }
    case kCopy: copyImage(); return;
    case kMore: {
        std::vector<MenuItem> items;
        items.push_back(item(L"Сохранить как…", false, [this] { saveAs(); }, "square.and.arrow.down"));
        items.back().shortcut = L"Ctrl+Shift+S";
        items.push_back(item(L"Показать в Проводнике", false, [this] {
            if (PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(path_.c_str())) {
                SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
                ILFree(pidl);
            }
        }, "folder"));
        items.push_back(MenuItem::sep());
        MenuItem revert = item(L"Вернуть исходный снимок", false, [this] {
            pushUndo();
            shapes_.clear();
            crop_ = D2D1::RectF(0, 0, (float)imgW_, (float)imgH_);
            privacy_ = PrivacyLevel::Off;
            selected_ = -1;
            layout();
            invalidate();
        }, "arrow.counterclockwise");
        revert.enabled = !shapes_.empty() || norm(crop_).right - norm(crop_).left < imgW_ || norm(crop_).bottom - norm(crop_).top < imgH_;
        items.push_back(revert);
        if (onPopupMenu) onPopupMenu(std::move(items), anchor);
        return;
    }
    case kDone: done(); return;
    case kBarCopyAll:
        if (scan_ && onCopyText) {
            onCopyText(textFrom_ >= 0 ? selectedText() : scan_->all());
            showToast(lang::tr(L"Текст скопирован"));
        }
        return;
    case kBarQr:
        if (scan_ && !scan_->codes.empty()) {
            const std::wstring& t = scan_->codes.front().text;
            if (t.rfind(L"http://", 0) == 0 || t.rfind(L"https://", 0) == 0) {
                if (!testMode()) ShellExecuteW(nullptr, L"open", t.c_str(), nullptr, nullptr, SW_SHOWNORMAL);
            } else if (onCopyText) {
                onCopyText(t);
                showToast(lang::tr(L"QR-код скопирован"));
            }
        }
        return;
    case kBarOriginal:
        showTranslation_ = !showTranslation_;
        invalidate();
        return;
    case kBarCopyTranslation:
        if (translation_ && onCopyText) {
            std::wstring all;
            for (const std::wstring& l : translation_->lines) all += (all.empty() ? L"" : L"\r\n") + l;
            onCopyText(all);
            showToast(lang::tr(L"Перевод скопирован"));
        }
        return;
    case kBarClose:
        showTranslation_ = false;
        bar_ = Bar::None;
        barShow_.setTarget(0, env_.cfg->motion().markup.bar);
        invalidate();
        return;
    default: return;
    }
}

void MarkupWindow::copyImage() {
    std::vector<uint8_t> px;
    UINT w = 0, h = 0;
    if (!renderDocument(px, w, h)) return;
    if (onExport) onExport(std::move(px), w, h, std::wstring(), true);
    showToast(lang::tr(L"Скопировано"));
}

void MarkupWindow::done() {
    // [≈ Mac «Готово»] правки — в файл; картинка — в буфер обмена (Kadr: главное действие — «Копировать»)
    std::vector<uint8_t> px;
    UINT w = 0, h = 0;
    finishText();
    if (renderDocument(px, w, h) && onExport) onExport(std::move(px), w, h, dirty_ ? path_ : std::wstring(), true);
    dirty_ = false;
    hide(true);
}

void MarkupWindow::onActivated(bool active) {
    TahoeWindow::onActivated(active);
    if (active && onActive) onActive();
}

std::vector<MenuTitle> MarkupWindow::menuTitles() {
    auto item = [](std::wstring title, const wchar_t* shortcut, std::function<void()> fn, bool enabled = true, bool checked = false) {
        MenuItem m;
        m.title = std::move(title);
        m.raw = true;
        if (shortcut) m.shortcut = shortcut;
        m.action = std::move(fn);
        m.enabled = enabled;
        m.checked = checked;
        return m;
    };
    std::vector<MenuTitle> out;
    MenuTitle app;
    app.title = lang::tr(L"Разметка");
    app.bold = true;
    app.build = [this, item] {
        return std::vector<MenuItem>{item(lang::tr(L"Закрыть «Разметку»"), nullptr, [this] { hide(true); })};
    };
    out.push_back(std::move(app));
    MenuTitle file;
    file.title = lang::tr(L"Файл");
    file.build = [this, item] {
        std::vector<MenuItem> v;
        v.push_back(item(lang::tr(L"Сохранить"), L"Ctrl+S", [this] { saveNow(); }));
        v.push_back(item(lang::tr(L"Сохранить как…"), L"Ctrl+Shift+S", [this] { saveAs(); }));
        v.push_back(MenuItem::sep());
        v.push_back(item(lang::tr(L"Показать в Проводнике"), nullptr, [this] {
            if (PIDLIST_ABSOLUTE pidl = ILCreateFromPathW(path_.c_str())) {
                SHOpenFolderAndSelectItems(pidl, 0, nullptr, 0);
                ILFree(pidl);
            }
        }, !path_.empty()));
        v.push_back(item(lang::tr(L"Закрепить поверх окон"), L"Ctrl+D", [this] { press(kPin, POINT{}); }));
        v.push_back(MenuItem::sep());
        v.push_back(item(lang::tr(L"Готово"), L"Enter", [this] { done(); }));
        v.push_back(item(lang::tr(L"Закрыть"), L"Ctrl+W", [this] { hide(true); }));
        return v;
    };
    out.push_back(std::move(file));
    MenuTitle edit;
    edit.title = lang::tr(L"Правка");
    edit.build = [this, item] {
        std::vector<MenuItem> v;
        v.push_back(item(lang::trc(L"меню", L"Отменить"), L"Ctrl+Z", [this] { undo(false); }, !undo_.empty()));
        v.push_back(item(lang::tr(L"Повторить"), L"Ctrl+Shift+Z", [this] { undo(true); }, !redo_.empty()));
        v.push_back(MenuItem::sep());
        v.push_back(item(lang::tr(L"Скопировать"), L"Ctrl+C", [this] { copyImage(); }));
        v.push_back(item(lang::tr(L"Удалить"), L"Delete", [this] {
            if (selected_ >= 0 && selected_ < (int)shapes_.size()) {
                pushUndo();
                shapes_.erase(shapes_.begin() + selected_);
                selected_ = -1;
                invalidate();
            }
        }, selected_ >= 0));
        v.push_back(MenuItem::sep());
        v.push_back(item(lang::tr(L"Текст на снимке"), nullptr, [this] { toggleLiveText(); }, true, liveText_));
        v.push_back(item(lang::tr(L"Перевести"), nullptr, [this] { press(kTranslate, POINT{}); }));
        MenuItem hide = item(lang::tr(L"Скрыть личное"), nullptr, nullptr);
        hide.children.push_back(item(lang::tr(L"Почты, телефоны и карты"), nullptr, [this] { applyPrivacy(PrivacyLevel::Basic); }, true,
                                     privacy_ == PrivacyLevel::Basic));
        hide.children.push_back(item(lang::tr(L"Ещё имена, адреса, коды и пароли"), nullptr, [this] { applyPrivacy(PrivacyLevel::Strict); }, true,
                                     privacy_ == PrivacyLevel::Strict));
        hide.children.push_back(item(lang::tr(L"Весь текст"), nullptr, [this] { applyPrivacy(PrivacyLevel::All); }, true, privacy_ == PrivacyLevel::All));
        hide.children.push_back(MenuItem::sep());
        hide.children.push_back(item(lang::tr(L"Не скрывать"), nullptr, [this] { applyPrivacy(PrivacyLevel::Off); }, privacy_ != PrivacyLevel::Off));
        v.push_back(hide);
        v.push_back(MenuItem::sep());
        v.push_back(item(lang::tr(L"Вернуть исходный снимок"), nullptr, [this] {
            pushUndo();
            shapes_.clear();
            crop_ = D2D1::RectF(0, 0, (float)imgW_, (float)imgH_);
            privacy_ = PrivacyLevel::Off;
            selected_ = -1;
            layout();
            invalidate();
        }, !shapes_.empty()));
        return v;
    };
    out.push_back(std::move(edit));
    MenuTitle tools;
    tools.title = lang::tr(L"Инструменты");
    tools.build = [this, item] {
        std::vector<MenuItem> v;
        int group = 0;
        for (const ToolInfo& t : kTools) {
            if (t.group != group) {
                v.push_back(MenuItem::sep());
                group = t.group;
            }
            const std::wstring key(1, t.key);
            MenuItem m = item(lang::tr(t.name), nullptr, [this, tool = t.tool] { setTool(tool); }, true, t.tool == tool_);
            m.shortcut = key;
            m.icon = t.symbol;
            v.push_back(m);
        }
        return v;
    };
    out.push_back(std::move(tools));
    MenuTitle win;
    win.title = lang::tr(L"Окно");
    win.build = [this, item] {
        return std::vector<MenuItem>{item(lang::tr(L"Свернуть"), nullptr, [this] { minimizeWindow(inputWindow()); }),
                                     item(lang::tr(unzoomed_ ? L"Вернуть размер" : L"Во весь экран"), nullptr, [this] { onZoom(); })};
    };
    out.push_back(std::move(win));
    return out;
}

void MarkupWindow::onZoom() {
    // [A] зелёная: окно на всю рабочую область монитора, ещё раз — как было
    const RECT cur = contentRect();
    RECT next = monitor_.work;
    if (unzoomed_) {
        next = *unzoomed_;
        unzoomed_.reset();
    } else {
        unzoomed_ = cur;
    }
    reshow(next);
    width_ = (float)(next.right - next.left);
    height_ = (float)(next.bottom - next.top);
    updateHitRegion();
    layout();
    invalidate();
}

void MarkupWindow::saveNow() {
    if (path_.empty()) { // снимок без файла (из закреплённого) — «Сохранить как…»
        saveAs();
        return;
    }
    std::vector<uint8_t> px;
    UINT w = 0, h = 0;
    if (renderDocument(px, w, h) && onExport) onExport(std::move(px), w, h, path_, false);
    dirty_ = false;
    showToast(lang::tr(L"Сохранено"));
}

void MarkupWindow::onHide() {
    // Закрыли с правками — они в файле (у Mac окно разметки тоже сохраняет сразу)
    finishText();
    if (!dirty_ || path_.empty()) return; // снимок без файла (из закреплённого) — сохранять некуда
    std::vector<uint8_t> px;
    UINT w = 0, h = 0;
    if (renderDocument(px, w, h) && onExport) onExport(std::move(px), w, h, path_, false);
    dirty_ = false;
}

void MarkupWindow::saveAs() {
    if (testMode()) return;
    ComPtr<IFileSaveDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileSaveDialog, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&dlg)))) return;
    const std::wstring png = lang::tr(L"Картинка PNG"), jpg = lang::tr(L"Картинка JPEG");
    const COMDLG_FILTERSPEC types[] = {{png.c_str(), L"*.png"}, {jpg.c_str(), L"*.jpg;*.jpeg"}};
    dlg->SetFileTypes(2, types);
    dlg->SetDefaultExtension(L"png");
    dlg->SetFileName(PathFindFileNameW(path_.c_str()));
    if (FAILED(dlg->Show(inputWindow()))) return;
    ComPtr<IShellItem> item;
    PWSTR chosen = nullptr;
    if (FAILED(dlg->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &chosen))) return;
    const std::wstring target = chosen;
    CoTaskMemFree(chosen);
    std::vector<uint8_t> px;
    UINT w = 0, h = 0;
    if (renderDocument(px, w, h) && onExport) onExport(std::move(px), w, h, target, false);
    showToast(lang::tr(L"Сохранено"));
}

// ───────────────────────────── Live Text, перевод, «Скрыть личное» ─────────────────────────────

void MarkupWindow::ensureScan() {
    if (scan_ || scanning_ || !onRecognize) return;
    scanning_ = true;
    onRecognize(pixels_, imgW_, imgH_, tag_);
}

void MarkupWindow::toggleLiveText() {
    liveText_ = !liveText_;
    textFrom_ = textTo_ = -1;
    if (liveText_) {
        finishText();
        selected_ = -1;
        ensureScan();
        if (scanning_) {
            bar_ = Bar::Busy;
            barText_ = lang::tr(L"Распознаю текст…");
        } else {
            bar_ = Bar::LiveText;
            barText_ = scan_ && scan_->empty() ? lang::tr(L"Текст не найден") : std::wstring();
        }
        barShow_.setTarget(1, env_.cfg->motion().markup.bar);
    } else if (bar_ == Bar::LiveText || bar_ == Bar::Busy) {
        barShow_.setTarget(0, env_.cfg->motion().markup.bar);
    }
    invalidate();
}

void MarkupWindow::textFound(TextScan scan) {
    scanning_ = false;
    scan_ = std::move(scan);
    if (liveText_) {
        bar_ = Bar::LiveText;
        barText_ = scan_->empty() ? lang::tr(scan_->ok ? L"Текст не найден" : L"В Windows нет распознавания текста") : std::wstring();
        barShow_.setTarget(1, env_.cfg->motion().markup.bar);
    } else if (bar_ == Bar::Busy) {
        barShow_.setTarget(0, env_.cfg->motion().markup.bar);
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
    invalidate();
}

void MarkupWindow::applyPrivacy(PrivacyLevel level) {
    if (level != PrivacyLevel::Off && !scan_) {
        privacyPending_ = level;
        ensureScan();
        bar_ = Bar::Busy;
        barText_ = lang::tr(L"Ищу личные данные…");
        barShow_.setTarget(1, env_.cfg->motion().markup.bar);
        invalidate();
        return;
    }
    pushUndo();
    shapes_.erase(std::remove_if(shapes_.begin(), shapes_.end(), [](const Shape& s) { return s.automatic; }), shapes_.end());
    selected_ = -1;
    privacy_ = level;
    if (level == PrivacyLevel::Off) {
        showToast(lang::tr(L"Скрытие убрано"));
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
            showToast(lang::tr(L"Личных данных не нашлось"));
        } else {
            showToast(lang::trf(L"Скрыто: {0}", {std::to_wstring(rects.size())}));
        }
    }
    prepareBlurs();
    layout();
    invalidate();
}

void MarkupWindow::startTranslate() {
    if (!scan_) {
        translateWanted_ = true;
        ensureScan();
        bar_ = Bar::Busy;
        barText_ = lang::tr(L"Распознаю текст…");
        barShow_.setTarget(1, env_.cfg->motion().markup.bar);
        invalidate();
        return;
    }
    if (scan_->lines.empty()) {
        showToast(lang::tr(L"Переводить нечего"));
        return;
    }
    std::vector<std::wstring> lines;
    for (const TextLine& l : scan_->lines) lines.push_back(l.text);
    translating_ = true;
    bar_ = Bar::Busy;
    barText_ = lang::tr(L"Перевожу через Google…");
    barShow_.setTarget(1, env_.cfg->motion().markup.bar);
    if (onTranslate) onTranslate(std::move(lines), tag_);
    invalidate();
}

void MarkupWindow::translated(Translation t) {
    translating_ = false;
    if (!t.ok) {
        showToast(t.error.empty() ? lang::tr(L"Перевод не удался") : t.error);
        return;
    }
    translation_ = std::move(t);
    showTranslation_ = true;
    if (liveText_) {
        liveText_ = false;
        textFrom_ = textTo_ = -1;
    }
    bar_ = Bar::Translation;
    barText_ = languageName(translation_->from) + L" → " + languageName(translation_->to);
    barShow_.setTarget(1, env_.cfg->motion().markup.bar);
    invalidate();
}

std::vector<std::pair<int, int>> MarkupWindow::wordOrder() const {
    std::vector<std::pair<int, int>> out;
    if (!scan_) return out;
    for (int l = 0; l < (int)scan_->lines.size(); ++l)
        for (int w = 0; w < (int)scan_->lines[l].words.size(); ++w) out.push_back({l, w});
    return out;
}

int MarkupWindow::wordAt(D2D1_POINT_2F d) const {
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

std::wstring MarkupWindow::selectedText() const {
    if (!scan_ || textFrom_ < 0 || textTo_ < 0) return {};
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

void MarkupWindow::testSelectAllText() {
    const int n = (int)wordOrder().size();
    textFrom_ = n ? 0 : -1;
    textTo_ = n - 1;
    invalidate();
}

Color MarkupWindow::sampleBackground(const RectF& box) const {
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

// ───────────────────────────── самопроверка ─────────────────────────────

void MarkupWindow::testDrag(D2D1_POINT_2F from, D2D1_POINT_2F to) {
    auto view = [&](D2D1_POINT_2F d) {
        const D2D1_POINT_2F v = toView(d);
        return POINT{(LONG)std::lround(v.x), (LONG)std::lround(v.y)};
    };
    bodyMouse(WM_MOUSEMOVE, view(from));
    bodyMouse(WM_LBUTTONDOWN, view(from));
    for (int i = 1; i <= 4; ++i)
        bodyMouse(WM_MOUSEMOVE, view(pt2(from.x + (to.x - from.x) * i / 4, from.y + (to.y - from.y) * i / 4)));
    bodyMouse(WM_LBUTTONUP, view(to));
}

void MarkupWindow::testClick(D2D1_POINT_2F at) { testDrag(at, at); }

float MarkupWindow::testBarTextRoom() const {
    const auto& m = env_.cfg->theme().markup;
    const RectF r = barRect();
    float right = r.right() - pt(14);
    for (const Button& b : barButtons()) right = std::min(right, b.r.x - pt(6));
    const Font f = design().font(m.barText, scale(), DWRITE_FONT_WEIGHT_MEDIUM);
    auto lay = design().layoutRaw(f, barText_, 100000, f.lineHeight);
    DWRITE_TEXT_METRICS tm{};
    if (lay) lay->GetMetrics(&tm);
    return (right - (r.x + pt(14))) - tm.widthIncludingTrailingWhitespace;
}

void MarkupWindow::testType(const std::wstring& text) {
    for (wchar_t c : text) bodyKey(WM_CHAR, c);
}

void MarkupWindow::testKey(WPARAM vk) { bodyKey(WM_KEYDOWN, vk); }

} // namespace tahoe
