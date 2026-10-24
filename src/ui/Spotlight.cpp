#include "ui/Spotlight.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "platform/AppleIcons.h"
#include "platform/Launcher.h"
#include "render/Draw2D.h"

namespace tahoe {

namespace {
D2D1_COLOR_F col(Color c, float a) { return D2D1::ColorF(c.r, c.g, c.b, c.a * a); }
float smoothstep(float e0, float e1, float x) {
    const float t = std::clamp((x - e0) / (e1 - e0), 0.0f, 1.0f);
    return t * t * (3 - 2 * t);
}
// Ключ кэша значков: источник и размер (один значок нужен и строке списка, и сетке)
std::wstring iconKey(const std::wstring& src, int px) { return src + L"@" + std::to_wstring(px); }
} // namespace

void Spotlight::toggle(const MonitorInfo& monitor, Backdrop* backdrop) {
    if (isOpen()) {
        hide(true);
        return;
    }
    const auto& t = env_.cfg->theme().spotlight;
    const auto& mo = env_.cfg->motion().spotlight;
    openSpring = &mo.show;
    closeSpring = &mo.hide;
    const float s = env_.cfg->scaleFor(monitor.scale);
    // Окно — под самую большую панель (раскрытые результаты или панель режима); форма стекла внутри него растёт и сжимается
    maxW_ = t.width * (float)mo.expandWidth;
    maxH_ = std::max(t.barHeight + t.listPad * 2 + t.maxRows * t.rowHeight, t.browseHeight);
    const int w = (int)std::ceil(maxW_ * s), h = (int)std::ceil(maxH_ * s);
    const int cx = (monitor.rect.left + monitor.rect.right) / 2;
    const int top = monitor.rect.top + (int)std::round((monitor.rect.bottom - monitor.rect.top) * t.top);
    RECT content{cx - w / 2, top, cx - w / 2 + w, top + h};
    // Как у Mac: Spotlight открывается с прошлым запросом, выделенным целиком, — набор заменяет его, ↵ ищет снова.
    // Режимы — нет: открывается всегда строка поиска
    const std::wstring last = mode_ == Mode::Search ? query_ : std::wstring();
    mode_ = Mode::Search;
    quickEditCell_ = quickHover_ = -1;
    filter_.clear();
    query_.clear();
    quick_.clear();
    files_.clear();
    results_.clear();
    cells_.clear();
    sections_.clear();
    modeFiles_.clear();
    chip_ = bsel_ = -1;
    sel_ = 0;
    buttons_.snap(0);
    hoverBar_ = false;
    hoverButton_ = pressButton_ = -1;
    appsList_ = t.appsList;
    filesList_ = t.filesList;
    clips_.clear();
    clipThumbs_.clear();
    clipStatus_ = ClipboardHistory::Status::Unknown;
    clipGen_ = 0;
    clipTest_ = false;
    scroll_.jumpTo(0);
    height_.snap(t.barHeight);
    width_.snap(t.width);
    height_.setEpsilon(0.05);
    width_.setEpsilon(0.05);
    buttons_.setEpsilon(0.002);
    if (search_) search_->refreshApps();
    show(content, monitor, backdrop);
    holdHover();
    // Недавние программы и документы — для «Программ» и «Файлов», пока пользователь думает
    if (!recent_ || GetTickCount64() - recentAt_ > 15000) startRecent();
    blink_.start(inputWindow(), kCaretTimer, env_.cfg->motion().caretBlink);
    edit_.set(L"");
    if (!last.empty()) {
        setQuery(last);
        edit_.selectAll();
    }
    updateHitRegion();
}

void Spotlight::testType(const std::wstring& text) {
    for (wchar_t c : text) onKeyMsg(WM_CHAR, c);
}

bool Spotlight::wanted(const SearchItem& it) const {
    // «Системные результаты» из настроек Spotlight
    const auto& r = env_.cfg->theme().spotlightResults;
    switch (it.kind) {
    case SearchItem::Kind::App: return r.apps;
    case SearchItem::Kind::Setting: return r.settings;
    case SearchItem::Kind::Action: return r.actions;
    case SearchItem::Kind::Folder: return r.folders;
    case SearchItem::Kind::File: return r.files;
    case SearchItem::Kind::Calc: return r.calc;
    }
    return true;
}

void Spotlight::setQuery(std::wstring q) {
    query_ = std::move(q);
    if (edit_.text() != query_) edit_.set(query_);
    blink_.restart();
    quick_ = search_ ? search_->quick(query_) : std::vector<SearchItem>{};
    std::erase_if(quick_, [this](const SearchItem& it) { return !wanted(it); });
    files_.clear();
    if (search_) fileGen_ = search_->requestFiles(query_);
    rebuild();
}

void Spotlight::edited(TextEdit::Result r) {
    if (r == TextEdit::Result::Ignored) return;
    blink_.restart(); // пока печатают и водят курсор, он не мигает
    if (mode_ != Mode::Search) {
        // В режиме набранное — фильтр его панели
        if (edit_.text() != filter_) {
            filter_ = edit_.text();
            bsel_ = -1;
            if (mode_ == Mode::Files && search_) {
                modeFiles_.clear();
                modeFilesDone_ = false;
                modeFileGen_ = filter_.empty() ? 0 : search_->requestFiles(filter_);
            }
            rebuildBrowse();
        } else {
            invalidate();
        }
        return;
    }
    if (edit_.text() != query_) setQuery(edit_.text());
    else invalidate();
    // Набрали — кнопки режимов уходят в строку (они — для пустого поля)
    buttons_.setTarget(buttonsTarget(), env_.cfg->motion().spotlight.buttons);
}

void Spotlight::filesReady(uint64_t generation) {
    if (!search_) return;
    if (mode_ == Mode::Files && generation == modeFileGen_) {
        modeFiles_ = search_->takeFiles(generation);
        modeFilesDone_ = true;
        rebuildBrowse(true);
        return;
    }
    if (generation != fileGen_) return;
    files_ = search_->takeFiles(generation);
    std::erase_if(files_, [this](const SearchItem& it) { return !wanted(it); });
    rebuild();
}

void Spotlight::rebuild() {
    if (mode_ != Mode::Search) return;
    const auto& t = env_.cfg->theme().spotlight;
    const auto& mo = env_.cfg->motion().spotlight;
    // Все виды результатов вместе, по релевантности (как в Tahoe); файлы — с небольшой поправкой вниз
    std::vector<SearchItem> all = quick_;
    for (auto f : files_) {
        f.score -= 8;
        all.push_back(f);
    }
    std::stable_sort(all.begin(), all.end(), [](const SearchItem& a, const SearchItem& b) { return a.score > b.score; });
    if ((int)all.size() > t.maxRows) all.resize(t.maxRows);
    // Выделение остаётся на том же пункте, если он ещё в списке
    std::wstring selTarget = sel_ >= 0 && sel_ < (int)results_.size() ? results_[sel_].target : L"";
    results_ = std::move(all);
    sel_ = 0;
    for (size_t i = 0; i < results_.size(); ++i)
        if (!selTarget.empty() && results_[i].target == selTarget) sel_ = (int)i;
    holdHover();
    const bool expanded = !results_.empty();
    const float target = targetHeightPt();
    height_.setTarget(target, target > height_.value() ? mo.expand : mo.collapse);
    width_.setTarget(expanded ? t.width * (float)mo.expandWidth : t.width, expanded ? mo.expand : mo.collapse);
    invalidate();
}

float Spotlight::targetHeightPt() const {
    const auto& t = env_.cfg->theme().spotlight;
    if (mode_ != Mode::Search) return t.browseHeight;
    if (results_.empty()) return t.barHeight;
    return t.barHeight + t.listPad * 2 + (float)results_.size() * t.rowHeight;
}

RectF Spotlight::panelRect(float appear) const {
    const auto& t = env_.cfg->theme().spotlight;
    const float k = (float)env_.cfg->motion().controlCenter.appearScale;
    const float sc = k + (1.0f - k) * appear; // появление — лёгкое «вырастание» от центра капсулы
    const float W = pt((float)width_.value()) * sc, H = pt((float)height_.value());
    const float barH = pt(t.barHeight);
    const float cx = pt(maxW_) * 0.5f;
    const float top = barH * 0.5f * (1 - sc);
    // Кнопки режимов: строка уступает им место справа, левый край остаётся на месте — строка с кнопками той же ширины
    const float b = std::clamp((float)buttons_.value(), 0.0f, 1.2f);
    const float capW = std::max(barH * sc, W - pt(b * 4 * (t.buttonSize + t.buttonGap)) * sc);
    return RectF{cx - W * 0.5f, top, capW, std::max(barH * sc, H - (H - barH) * (1 - sc))};
}

float Spotlight::buttonsTarget() const { return mode_ == Mode::Search && edit_.empty() && hoverBar_ ? 1.0f : 0.0f; }

void Spotlight::setHoverBar(bool on) {
    if (on == hoverBar_) return;
    hoverBar_ = on;
    if (!on) hoverButton_ = -1;
    buttons_.setTarget(buttonsTarget(), env_.cfg->motion().spotlight.buttons);
    updateHitRegion(); // место кнопок — сразу часть окна: курсор, уходящий к ним, не «выходит» из Spotlight
    invalidate();
}

RectF Spotlight::buttonRect(int i, float appear, float* opacity) const {
    const auto& t = env_.cfg->theme().spotlight;
    const auto& mo = env_.cfg->motion().spotlight;
    const float k = (float)env_.cfg->motion().controlCenter.appearScale;
    const float sc = k + (1.0f - k) * appear;
    const RectF r = panelRect(appear);
    // Каждая кнопка выплывает из правого края строки чуть позже предыдущей — каплями, одна за другой; к концу хода
    // все на местах, а перелёт пружины (значение больше 1) — общий для всех
    const float st = (float)mo.buttonsStagger;
    const float b = (float)buttons_.value();
    const float bi = std::clamp((std::min(b, 1.0f) - st * i) / std::max(0.1f, 1.0f - st * 3), 0.0f, 1.0f) + std::clamp(b - 1.0f, 0.0f, 0.2f);
    const float full = pt(t.buttonSize) * sc;
    const float size = full * (0.55f + 0.45f * std::min(bi, 1.0f));
    const float offset = pt(t.buttonGap) * sc + full * 0.5f + i * pt(t.buttonSize + t.buttonGap) * sc;
    const float cx = r.right() - full * 0.5f + bi * (offset + full * 0.5f);
    const float cy = r.y + pt(t.barHeight) * 0.5f;
    if (opacity) *opacity = smoothstep(0.15f, 0.6f, bi);
    return RectF{cx - size * 0.5f, cy - size * 0.5f, size, size};
}

int Spotlight::buttonAt(POINT p) const {
    if (mode_ != Mode::Search || buttons_.value() < 0.5) return -1;
    for (int i = 0; i < 4; ++i) {
        const RectF b = buttonRect(i, 1.0f);
        const float dx = (float)p.x - b.cx(), dy = (float)p.y - b.cy();
        if (dx * dx + dy * dy <= b.w * b.w * 0.25f) return i;
    }
    return -1;
}

std::wstring Spotlight::modeTitle(Mode m) {
    switch (m) {
    case Mode::Apps: return L"Программы";
    case Mode::Files: return L"Файлы";
    case Mode::Actions: return L"Действия";
    case Mode::Clipboard: return L"Буфер обмена";
    default: return L"Поиск Spotlight";
    }
}

void Spotlight::drawModeGlyph(ID2D1DeviceContext* d2d, Mode m, D2D1_POINT_2F c, float em, D2D1_COLOR_F color) {
    brush_->SetColor(color);
    switch (m) {
    case Mode::Apps: drawAppsGlyph(d2d, env_.dev->d2dFactory.Get(), brush_.Get(), c.x, c.y, em); break;
    case Mode::Files: design().drawSymbol(d2d, "folder", c, em, brush_.Get()); break;
    case Mode::Actions: design().drawSymbol(d2d, "square.2.layers.3d", c, em, brush_.Get()); break;
    case Mode::Clipboard: design().drawSymbol(d2d, "doc.on.doc", c, em, brush_.Get()); break;
    default: design().drawSymbol(d2d, "magnifyingglass", c, em, brush_.Get(), DWRITE_FONT_WEIGHT_MEDIUM); break;
    }
}

std::wstring Spotlight::placeholderText() const {
    if (mode_ != Mode::Search) return modeTitle(mode_);
    if (hoverButton_ >= 0) return modeTitle(Mode(hoverButton_ + 1));
    return modeTitle(Mode::Search);
}

bool Spotlight::tickContent(double dt) {
    bool anim = height_.step(dt);
    anim |= width_.step(dt);
    anim |= buttons_.step(dt);
    anim |= scroll_.step(dt);
    if (anim) updateHitRegion();
    if (!isOpen()) blink_.stop();
    return anim;
}

void Spotlight::onTimer(UINT_PTR id) {
    if (!blink_.onTimer(id)) return;
    if (isOpen()) invalidate(); // мигание курсора ввода
    else blink_.stop();
}

void Spotlight::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float a) {
    const auto& t = env_.cfg->theme().spotlight;
    RectF r = panelRect(a);
    // Капсула, пока результатов нет; раскрываясь, радиус плавно доходит до радиуса панели
    const float barH = pt(t.barHeight);
    const float grow = std::clamp((r.h - barH) / std::max(1.0f, pt(t.rowHeight)), 0.0f, 1.0f);
    const float radius = barH * 0.5f + (pt(t.radius) - barH * 0.5f) * grow;
    glassShape(rtv, w, h, bg, env_.cfg->menuGlass(), r, radius, a, a);
    // Кнопки режимов — круги того же стекла
    if (buttons_.value() > 0.002)
        for (int i = 0; i < 4; ++i) {
            float op = 0;
            const RectF b = buttonRect(i, a, &op);
            if (op > 0.003f) glassShape(rtv, w, h, bg, env_.cfg->menuGlass(), b, b.w * 0.5f, a * op, a * op);
        }
}

ID2D1Bitmap* Spotlight::bitmapFor(const std::wstring& src, int px, bool* framed) {
    if (src.empty() || !icons_) return nullptr;
    const std::wstring key = iconKey(src, px);
    auto found = iconCache_.find(key);
    if (found != iconCache_.end()) {
        if (framed) *framed = found->second.framed;
        return found->second.bitmap.Get();
    }
    if (iconCache_.size() > 800) iconCache_.clear(); // не копим бесконечно (значки нужны только видимым)
    Icon ic;
    ic.request = icons_->request(src, px);
    iconCache_[key] = ic;
    return nullptr;
}

ID2D1Bitmap* Spotlight::iconFor(const SearchItem& it, float sizePt, bool* framed) {
    if ((it.icon.empty() && it.apple.empty()) || !icons_) return nullptr;
    const int px = (int)std::ceil(pt(sizePt) * 2);
    // Раздел настроек, папка, действие — значок Mac из выгрузки (картинка с полями сетки, как значки программ)
    std::wstring src = it.icon;
    if (src.empty()) {
        float canvas = 0;
        src = appleicons::icon(it.apple, appleicons::styleFrom(env_.cfg->theme().iconAppearance, env_.cfg->isDark()),
                               (int)std::lround(px * 0.8047f), &canvas);
        if (src.empty()) return nullptr;
    }
    // Программа с двойником на Mac — значок Apple из выгрузки, как в Dock
    if (it.kind == SearchItem::Kind::App && appleicons::available()) {
        const bool aumid = it.icon.rfind(L"aumid:", 0) == 0;
        const std::wstring apple = appleicons::forWindowsApp(it.title, aumid ? std::wstring() : it.icon, aumid ? it.icon : std::wstring(),
                                                             appleicons::styleFrom(env_.cfg->theme().iconAppearance, env_.cfg->isDark()), px);
        if (!apple.empty()) src = apple;
    }
    return bitmapFor(src, px, framed);
}

bool Spotlight::onIconReady(uint64_t id, IconImage& img) {
    for (auto& [src, ic] : iconCache_) {
        if (ic.request != id) continue;
        if (img.valid()) {
            env_.dev->d2d->CreateBitmap(D2D1::SizeU(img.width, img.height), img.pixels.data(), img.width * 4,
                                        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                                        &ic.bitmap);
            // Превью-картинка (все углы непрозрачны) — в рамке и с тенью, как превью в Finder; значок — как есть
            auto alphaAt = [&](int x, int y) { return img.pixels[((size_t)y * img.width + x) * 4 + 3]; };
            const int r = img.width - 1, b = img.height - 1;
            ic.framed = alphaAt(0, 0) > 250 && alphaAt(r, 0) > 250 && alphaAt(0, b) > 250 && alphaAt(r, b) > 250;
        }
        invalidate();
        return true;
    }
    return false;
}

float Spotlight::textAt(ID2D1DeviceContext* d2d, const std::wstring& s, float size, DWRITE_FONT_WEIGHT w, float x, float baseline, float maxW,
                        D2D1_COLOR_F c, TextAlign align, bool raw) {
    if (s.empty()) return 0.0f;
    Font f = design().font(size, scale(), w, align);
    auto lay = raw ? design().layoutRaw(f, s, std::max(1.0f, maxW), f.lineHeight * 2) : design().layout(f, s, std::max(1.0f, maxW), f.lineHeight * 2);
    if (!lay) return 0.0f;
    ComPtr<IDWriteInlineObject> dots;
    env_.dev->dwrite->CreateEllipsisTrimmingSign(f.format.Get(), &dots);
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    lay->SetTrimming(&trim, dots.Get());
    lay->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
    DWRITE_LINE_METRICS lm{};
    UINT32 n = 0;
    lay->GetLineMetrics(&lm, 1, &n);
    DWRITE_TEXT_METRICS tm{};
    lay->GetMetrics(&tm);
    brush_->SetColor(c);
    d2d->DrawTextLayout(D2D1::Point2F(x, baseline - (tm.top + lm.baseline)), lay.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
    return std::min(tm.widthIncludingTrailingWhitespace - f.tracking, maxW);
}

float Spotlight::textMid(ID2D1DeviceContext* d2d, const std::wstring& s, float size, DWRITE_FONT_WEIGHT w, float x, float centerY, float maxW,
                         D2D1_COLOR_F c, TextAlign align, bool raw) {
    // Середина заглавных SF Pro — на 0.3525 кегля над базовой линией (высота заглавных 0.705)
    return textAt(d2d, s, size, w, x, centerY + pt(size) * 0.3525f, maxW, c, align, raw);
}

void Spotlight::drawField(ID2D1DeviceContext* d2d, const RectF& r, float a) {
    const auto& t = env_.cfg->theme().spotlight;
    const Palette& pal = env_.cfg->palette();
    const float barH = pt(t.barHeight);
    Font big = design().font(t.fontSize, scale());
    const float capY = r.y + design().capCenter(big, barH);
    // Значок слева: лупа — у строки поиска, значок режима — у панели режима
    if (mode_ == Mode::Search) drawModeGlyph(d2d, Mode::Search, D2D1::Point2F(r.x + pt(t.iconX), capY), pt(t.iconSize), col(pal.secondaryLabel, a));
    else drawModeGlyph(d2d, mode_, D2D1::Point2F(r.x + pt(t.modeIconX), capY), pt(t.modeIconSize), col(pal.secondaryLabel, a));
    const float tx = r.x + pt(t.textX);
    float baseline = r.y + barH * 0.5f;
    {
        auto lay = design().layout(big, L"Hg", 1000, barH);
        DWRITE_LINE_METRICS lm{};
        UINT32 n = 0;
        if (lay) {
            lay->GetLineMetrics(&lm, 1, &n);
            DWRITE_TEXT_METRICS tm{};
            lay->GetMetrics(&tm);
            baseline = r.y + tm.top + lm.baseline;
        }
    }
    float right = r.right() - pt(20);
    // Кнопка под курсором — справа в строке её сочетание клавишами-плашками («⌘ 1» или «Ctrl 1» — как сочетания в меню)
    if (mode_ == Mode::Search && hoverButton_ >= 0 && edit_.empty()) {
        const bool mac = env_.cfg->theme().menu.macShortcuts;
        const std::wstring keys[2] = {mac ? L"⌘" : L"Ctrl", std::to_wstring(hoverButton_ + 1)};
        Font kf = design().font(t.keycapSize, scale(), DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Center);
        float x = r.right() - pt(t.keycapRight);
        const float box = pt(t.keycapBox), rad = pt(t.keycapRadius);
        for (int k = 1; k >= 0; --k) {
            const float w = std::max(box, design().measureRaw(kf, keys[k]) + pt(8));
            const D2D1_RECT_F kr = D2D1::RectF(x - w, capY - box * 0.5f, x, capY + box * 0.5f);
            Color fill = pal.label;
            fill.a = t.keycapAlpha;
            brush_->SetColor(col(fill, a));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(kr, rad, rad), brush_.Get());
            brush_->SetColor(col(pal.secondaryLabel, a));
            design().drawTextRaw(d2d, kf, keys[k], kr, brush_.Get(), false);
            x -= w + pt(t.keycapGap);
        }
        right = x - pt(8);
    }
    // «···» панели режима (у «Действий» её нет — как у Mac)
    if (mode_ == Mode::Apps || mode_ == Mode::Files || mode_ == Mode::Clipboard) {
        const D2D1_POINT_2F c = D2D1::Point2F(r.right() - pt(t.menuButtonRight), capY);
        brush_->SetColor(col(pressMenu_ || hoverMenu_ ? pal.label : pal.secondaryLabel, a));
        design().drawSymbol(d2d, "ellipsis.circle", c, pt(t.menuButton), brush_.Get());
        right = c.x - pt(t.menuButton) * 0.5f - pt(10);
    }
    const float maxText = right - tx;
    if (edit_.empty()) {
        // Подсказка: «Поиск Spotlight» — бледная; имя режима (кнопка под курсором или открытый режим) — темнее [≈ MacStories]
        const bool modeName = mode_ != Mode::Search || hoverButton_ >= 0;
        textAt(d2d, placeholderText(), t.fontSize, DWRITE_FONT_WEIGHT_REGULAR, tx, baseline, maxText,
               col(modeName ? pal.secondaryLabel : pal.tertiaryLabel, a));
    }
    // Набранное: курсор где угодно, выделение, длинный запрос прокручивается за курсором (ui/TextEdit.h)
    TextEdit::Style st;
    st.text = col(pal.label, a);
    st.selection = col(pal.textSelection, a);
    st.caret = col(pal.tint, a); // курсор ввода — цветом акцента, как у Mac
    st.caretWidth = std::max(1.0f, pt(2));
    const float ch = pt(t.fontSize) * 0.95f;
    st.caretTop = capY - ch * 0.5f;
    st.caretBottom = capY + ch * 0.5f;
    st.emptyCaretDx = -pt(2); // пустое поле — курсор перед подсказкой, чтобы не наезжать на первую букву
    st.endPad = pt(3);
    st.focused = isOpen() && quickEditCell_ < 0; // набирают быстрые клавиши — курсор там
    st.caretOn = blink_.on();
    edit_.draw(d2d, brush_.Get(), big, RectF{tx, r.y, maxText, barH}, st);
}

void Spotlight::drawContent(ID2D1DeviceContext* d2d, float a) {
    const auto& t = env_.cfg->theme().spotlight;
    const Palette& pal = env_.cfg->palette();
    const RectF r = panelRect(a);
    const float barH = pt(t.barHeight);
    drawField(d2d, r, a);

    // Кнопки режимов: значок; под курсором — круг цвета акцента с белым значком
    if (mode_ == Mode::Search && buttons_.value() > 0.002)
        for (int i = 0; i < 4; ++i) {
            float op = 0;
            const RectF b = buttonRect(i, a, &op);
            if (op <= 0.003f) continue;
            const bool hot = i == hoverButton_ || i == pressButton_;
            if (hot) {
                brush_->SetColor(col(pal.tint, a * op));
                d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(b.cx(), b.cy()), b.w * 0.5f, b.h * 0.5f), brush_.Get());
            }
            const float em = pt(t.buttonIcon) * (b.w / std::max(1.0f, pt(t.buttonSize)));
            drawModeGlyph(d2d, Mode(i + 1), D2D1::Point2F(b.cx(), b.cy()), em,
                          hot ? D2D1::ColorF(1, 1, 1, a * op) : col(pal.secondaryLabel, a * op));
        }

    if (mode_ != Mode::Search) {
        drawBrowse(d2d, r, a);
        return;
    }

    // Результаты — проявляются по мере раскрытия панели
    const float listH = r.h - barH;
    if (listH <= 1 || results_.empty()) return;
    const float reveal = std::clamp(listH / std::max(1.0f, pt(targetHeightPt() - t.barHeight)), 0.0f, 1.0f) * a;
    d2d->PushAxisAlignedClip(D2D1::RectF(r.x, r.y + barH, r.right(), r.bottom()), D2D1_ANTIALIAS_MODE_ALIASED);
    brush_->SetColor(col(pal.quaternaryLabel, reveal));
    d2d->FillRectangle(D2D1::RectF(r.x + pt(t.separatorInset), r.y + barH - std::max(1.0f, scale()) * 0.5f, r.right() - pt(t.separatorInset),
                                   r.y + barH + std::max(1.0f, scale()) * 0.5f),
                       brush_.Get());
    float y = r.y + barH + pt(t.listPad);
    for (size_t i = 0; i < results_.size(); ++i, y += pt(t.rowHeight)) {
        const SearchItem& it = results_[i];
        const float rh = pt(t.rowHeight);
        if ((int)i == sel_) {
            Color sc = pal.label;
            sc.a = t.selectionAlpha;
            brush_->SetColor(col(sc, reveal));
            float rad = pt(t.selectionRadius);
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.x + pt(t.selectionInset), y, r.right() - pt(t.selectionInset), y + rh),
                                                        rad, rad),
                                      brush_.Get());
        }
        // Значок: иконка приложения/файла или символ SF в круге
        const float icx = r.x + pt(t.rowIconX), icy = y + rh * 0.5f, isz = pt(t.rowIcon);
        if (ID2D1Bitmap* bmp = iconFor(it, t.rowIcon)) {
            d2d->DrawBitmap(bmp, D2D1::RectF(icx - isz * 0.5f, icy - isz * 0.5f, icx + isz * 0.5f, icy + isz * 0.5f), reveal,
                            D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        } else if (!it.symbol.empty()) {
            Color circle = it.kind == SearchItem::Kind::Action ? pal.gray : it.kind == SearchItem::Kind::Folder ? pal.blue : pal.gray;
            if (it.kind == SearchItem::Kind::Calc) circle = pal.orange;
            brush_->SetColor(col(circle, reveal));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(icx - isz * 0.45f, icy - isz * 0.45f, icx + isz * 0.45f, icy + isz * 0.45f),
                                                        isz * 0.22f, isz * 0.22f),
                                      brush_.Get());
            brush_->SetColor(D2D1::ColorF(1, 1, 1, reveal));
            design().drawSymbol(d2d, it.symbol, D2D1::Point2F(icx, icy), isz * 0.5f, brush_.Get(), DWRITE_FONT_WEIGHT_MEDIUM);
        }
        const float textX = r.x + pt(t.rowTextX);
        const float detailW = it.detail.empty() ? 0 : pt(110);
        const float titleW = r.right() - pt(20) - detailW - textX;
        if (!it.detail.empty())
            textAt(d2d, it.detail, t.detailSize, DWRITE_FONT_WEIGHT_REGULAR, r.right() - pt(20) - detailW, y + pt(t.singleBaseline), detailW,
                   col(pal.tertiaryLabel, reveal), TextAlign::Trailing);
        // Названия программ Windows, имена и пути файлов — как есть (не через таблицу перевода)
        if (it.subtitle.empty()) {
            textAt(d2d, it.title, t.titleSize, DWRITE_FONT_WEIGHT_REGULAR, textX, y + pt(t.singleBaseline), titleW, col(pal.label, reveal),
                   TextAlign::Leading, it.system);
        } else {
            textAt(d2d, it.title, t.titleSize, DWRITE_FONT_WEIGHT_REGULAR, textX, y + pt(t.titleBaseline), titleW, col(pal.label, reveal),
                   TextAlign::Leading, it.system);
            textAt(d2d, it.subtitle, t.subtitleSize, DWRITE_FONT_WEIGHT_REGULAR, textX, y + pt(t.subtitleBaseline), titleW,
                   col(pal.secondaryLabel, reveal), TextAlign::Leading, it.system);
        }
    }
    d2d->PopAxisAlignedClip();
}

std::vector<RECT> Spotlight::hitRects() {
    const auto& t = env_.cfg->theme().spotlight;
    RectF r = panelRect(1.0f);
    std::vector<RECT> out{RECT{(LONG)std::floor(r.x), (LONG)std::floor(r.y), (LONG)std::ceil(r.right()), (LONG)std::ceil(r.bottom())}};
    // Кнопки режимов (и промежутки между ними) — часть окна, пока они видны или выплывают: курсор между кнопками не
    // «уходит» из Spotlight, и они не прячутся
    if (mode_ == Mode::Search && (buttonsTarget() > 0 || buttons_.value() > 0.01)) {
        const float right = pt(maxW_) * 0.5f + pt((float)width_.value()) * 0.5f;
        out.push_back(RECT{(LONG)std::floor(r.x), (LONG)std::floor(r.y), (LONG)std::ceil(right), (LONG)std::ceil(r.y + pt(t.barHeight))});
    }
    return out;
}

int Spotlight::rowAt(POINT p) const {
    const auto& t = env_.cfg->theme().spotlight;
    RectF r = panelRect(1.0f);
    float y0 = r.y + pt(t.barHeight) + pt(t.listPad);
    if (p.x < r.x || p.x > r.right() || p.y < y0) return -1;
    int i = (int)((p.y - y0) / pt(t.rowHeight));
    return i >= 0 && i < (int)results_.size() ? i : -1;
}

LPCWSTR Spotlight::cursorAt(POINT p) {
    const auto& t = env_.cfg->theme().spotlight;
    const RectF r = panelRect(1.0f);
    float right = r.right();
    if (mode_ == Mode::Apps || mode_ == Mode::Files || mode_ == Mode::Clipboard) right -= pt(t.menuButtonRight) + pt(t.menuButton) * 0.5f;
    return p.x >= r.x + pt(t.textX) && p.x <= right && p.y >= r.y && p.y < r.y + pt(t.barHeight) ? IDC_IBEAM : nullptr;
}

void Spotlight::holdHover() {
    POINT c{};
    if (GetCursorPos(&c)) stillCursor_ = c;
}

void Spotlight::onMouse(UINT msg, POINT p) {
    // Самопроверка: настоящая мышь не вмешивается (курсор пользователя может стоять над панелью)
    if (testMode() && !testEvent()) return;
    // Содержимое появилось или сменилось под неподвижным курсором — Windows шлёт WM_MOUSEMOVE и без движения: выделение
    // и кнопки режимов отзываются, только когда мышь и правда сдвинулась (как у Mac)
    if (msg == WM_MOUSEMOVE && !testEvent()) {
        POINT c{};
        if (GetCursorPos(&c) && c.x == stillCursor_.x && c.y == stillCursor_.y) return;
        stillCursor_ = POINT{LONG_MIN, LONG_MIN};
    }
    if (msg == WM_MOUSELEAVE) {
        // Курсор ушёл из Spotlight: кнопки режимов уходят в строку, подсветка гаснет
        setHoverBar(false);
        hoverButton_ = -1;
        if (mode_ != Mode::Search) browseMouse(msg, p);
        invalidate();
        return;
    }
    // Строка поиска: щелчок ставит курсор, двойной — выделяет слово, тройной — всё, протягивание — выделение
    if (msg == WM_LBUTTONDOWN && cursorAt(p)) {
        selectingText_ = true;
        edited(edit_.mouseDown((float)p.x, GetKeyState(VK_SHIFT) < 0));
        return;
    }
    if (selectingText_) {
        if (msg == WM_MOUSEMOVE) edited(edit_.mouseDrag((float)p.x));
        if (msg == WM_LBUTTONUP) selectingText_ = false;
        return;
    }
    if (mode_ != Mode::Search) {
        browseMouse(msg, p);
        return;
    }
    const auto& t = env_.cfg->theme().spotlight;
    if (msg == WM_MOUSEMOVE) {
        // Курсор над строкой (и кнопками) — кнопки режимов выплывают, как у Mac
        const RectF r = panelRect(1.0f);
        const float groupRight = pt(maxW_) * 0.5f + pt((float)width_.value()) * 0.5f;
        setHoverBar((float)p.y >= r.y && (float)p.y < r.y + pt(t.barHeight) && (float)p.x >= r.x && (float)p.x < groupRight);
        const int b = buttonAt(p);
        if (b != hoverButton_) {
            hoverButton_ = b;
            invalidate();
        }
    }
    if (msg == WM_LBUTTONDOWN) {
        pressButton_ = buttonAt(p);
        if (pressButton_ >= 0) {
            invalidate();
            return;
        }
    }
    if (msg == WM_LBUTTONUP && pressButton_ >= 0) {
        const int was = pressButton_;
        pressButton_ = -1;
        if (buttonAt(p) == was) setMode(Mode(was + 1));
        invalidate();
        return;
    }
    int i = rowAt(p);
    if (msg == WM_MOUSEMOVE && i >= 0 && i != sel_) {
        sel_ = i;
        invalidate();
    } else if (msg == WM_LBUTTONUP && i >= 0) {
        launch(i);
    }
}

bool Spotlight::keyDown(WPARAM vk, int mods) {
    // Набирают быстрые клавиши действия — все клавиши в их поле (↩ и Esc — в WM_CHAR)
    if (quickEditCell_ >= 0) {
        if (vk != VK_TAB && quickEdit_.keyDown(vk, mods) != TextEdit::Result::Ignored) {
            blink_.restart();
            invalidate();
        }
        return true;
    }
    // Ctrl+1…4 — режимы (⌘1…⌘4 у Mac)
    if ((mods & TextEdit::kCtrl) && !(mods & TextEdit::kShift) && vk >= '1' && vk <= '4') {
        setMode(Mode(vk - '0'));
        return true;
    }
    if (mode_ != Mode::Search) {
        // Панель режима: ↑ ↓ — по строкам (в сетке — на ряд), ← → в сетке — по значкам, пока поле пустое (с набранным
        // они двигают курсор ввода)
        const bool grid = gridLayout();
        switch (vk) {
        case VK_DOWN: moveSelection(0, 1); return true;
        case VK_UP: moveSelection(0, -1); return true;
        case VK_LEFT:
        case VK_RIGHT:
            if (grid && edit_.empty() && !mods) {
                moveSelection(vk == VK_RIGHT ? 1 : -1, 0);
                return true;
            }
            break;
        }
    } else {
        switch (vk) {
        case VK_DOWN:
            if (!results_.empty()) sel_ = (sel_ + 1) % (int)results_.size();
            invalidate();
            return true;
        case VK_UP:
            if (!results_.empty()) sel_ = (sel_ + (int)results_.size() - 1) % (int)results_.size();
            invalidate();
            return true;
        }
    }
    // Поле поиска: ← →, Home/End, Delete, Ctrl+A/C/X/V/Z
    const TextEdit::Result r = edit_.keyDown(vk, mods);
    edited(r);
    return r != TextEdit::Result::Ignored;
}

bool Spotlight::onKeyMsg(UINT msg, WPARAM wp) {
    if (msg == WM_KEYDOWN) {
        int mods = 0;
        if (GetKeyState(VK_SHIFT) < 0) mods |= TextEdit::kShift;
        if (GetKeyState(VK_CONTROL) < 0) mods |= TextEdit::kCtrl;
        return keyDown(wp, mods);
    }
    if (msg != WM_CHAR) return false;
    const wchar_t c = (wchar_t)wp;
    if (quickEditCell_ >= 0) {
        // Поле быстрых клавиш: ↩ — сохранить, Esc — отменить; не длиннее quickKeysMax
        const auto& t = env_.cfg->theme().spotlight;
        if (c == 13) endQuickEdit(true);
        else if (c == 27) endQuickEdit(false);
        else if (c >= 0x20 && !quickEdit_.hasSelection() && (int)quickEdit_.text().size() >= t.quickKeysMax) {
        } else if (quickEdit_.character(c) != TextEdit::Result::Ignored) {
            blink_.restart();
            invalidate();
        }
        return true;
    }
    switch (c) {
    case 27: // Esc: сначала очистить, потом выйти из режима, потом закрыть — как в macOS
        if (!edit_.empty()) {
            edit_.set(L"");
            edited(TextEdit::Result::Changed);
        } else if (mode_ != Mode::Search) {
            setMode(Mode::Search);
        } else {
            hide(true);
        }
        return true;
    case 13:
        if (mode_ == Mode::Search) launch(sel_);
        else openCell(bsel_);
        return true;
    case 10: // Ctrl+Enter — ⌘↩ у Mac: показать файл, папку или программу в Проводнике (в Finder)
        if (mode_ == Mode::Search) reveal(sel_);
        else revealCell(bsel_);
        return true;
    case 8: // Backspace в пустом поле режима — назад к строке поиска (как стереть «метку» режима)
        if (mode_ != Mode::Search && edit_.empty()) {
            setMode(Mode::Search);
            return true;
        }
        break;
    }
    edited(edit_.character(c)); // буквы, Backspace (Ctrl+Backspace — слово)
    return true;
}

void Spotlight::reveal(int index) {
    if (index < 0 || index >= (int)results_.size()) return;
    const SearchItem it = results_[index];
    // Только то, что лежит на диске (файл, папка, ярлык или программа); у действий и разделов настроек места нет
    const std::wstring& p = it.target;
    const bool onDisk = p.size() > 2 && ((p[1] == L':' && (p[2] == L'\\' || p[2] == L'/')) || (p[0] == L'\\' && p[1] == L'\\'));
    if (!onDisk) return;
    hide(true);
    if (search_) search_->noteLaunch(it);
    revealInExplorer(p);
}

void Spotlight::launch(int index) {
    if (index < 0 || index >= (int)results_.size()) return;
    const SearchItem it = results_[index];
    hide(true);
    open(it);
}

void Spotlight::open(const SearchItem& it) {
    if (search_) search_->noteLaunch(it); // открытое чаще — выше в следующий раз
    // Раздел «Системных настроек» (и сами настройки — «pane:» без раздела)
    if (it.target.rfind(L"pane:", 0) == 0) {
        openSettingsApp(it.target.substr(5));
        return;
    }
    switch (it.kind) {
    case SearchItem::Kind::App: launchApp(it.target); break;
    case SearchItem::Kind::Action:
        if (onAction) onAction(narrow(it.target));
        break;
    case SearchItem::Kind::Calc:
        // Результат — в буфер обмена (Enter в калькуляторе Spotlight делает так же)
        if (OpenClipboard(nullptr)) {
            EmptyClipboard();
            size_t bytes = (it.target.size() + 1) * sizeof(wchar_t);
            if (HGLOBAL g = GlobalAlloc(GMEM_MOVEABLE, bytes)) {
                memcpy(GlobalLock(g), it.target.c_str(), bytes);
                GlobalUnlock(g);
                SetClipboardData(CF_UNICODETEXT, g);
            }
            CloseClipboard();
        }
        break;
    default: openShellPath(it.target); break;
    }
}

POINT Spotlight::testButtonPoint(int i) const {
    const RectF b = buttonRect(i, 1.0f);
    return POINT{(LONG)std::lround(b.cx() / scale()), (LONG)std::lround(b.cy() / scale())};
}

POINT Spotlight::testBarPoint() const {
    const auto& t = env_.cfg->theme().spotlight;
    const RectF r = panelRect(1.0f);
    return POINT{(LONG)std::lround((r.x + pt(t.textX) + pt(40)) / scale()), (LONG)std::lround((r.y + pt(t.barHeight) * 0.5f) / scale())};
}

POINT Spotlight::testMenuButtonPoint() const {
    const auto& t = env_.cfg->theme().spotlight;
    const RectF r = panelRect(1.0f);
    return POINT{(LONG)std::lround((r.right() - pt(t.menuButtonRight)) / scale()), (LONG)std::lround((r.y + pt(t.barHeight) * 0.5f) / scale())};
}

} // namespace tahoe
