#include "ui/ControlGallery.h"
#include "core/Lang.h"
#include "design/Design.h"
#include "render/Draw2D.h"

namespace tahoe {

namespace {

std::wstring lower(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}

D2D1_COLOR_F withAlpha(Color c, float a) { return D2D1::ColorF(c.r, c.g, c.b, c.a * a); }

} // namespace

// ───────────────────────────── открытие и раскладка ─────────────────────────────

void ControlGallery::openOn(const MonitorInfo& monitor, Backdrop* backdrop) {
    const auto& g = env_.cfg->theme().gallery;
    const float s = env_.cfg->scaleFor(monitor.scale);
    const RECT& work = monitor.work;
    const int margin = (int)std::round(g.screenMargin * s);
    const int w = std::min((int)std::ceil(g.width * s), (int)(work.right - work.left) - margin * 2);
    const int h = std::min((int)std::ceil(g.height * s), (int)(work.bottom - work.top) - margin * 2);
    // [M] Mac: по центру по горизонтали, сверху свободного места вчетверо меньше, чем снизу
    const int left = (work.left + work.right) / 2 - w / 2;
    const int top = work.top + (int)std::round((float)(work.bottom - work.top - h) * g.topFraction);
    query_.clear();
    category_ = -1;
    scroll_.jumpTo(0);
    sideScroll_.jumpTo(0);
    hover_ = badgeFor_ = sideHover_ = press_ = -1;
    dragging_ = pressBadge_ = donePressed_ = false;
    scrollDrag_ = 0;
    badgeT_.snap(0);
    badgeT_.setEpsilon(0.002);
    searchFocused_ = true; // [M] поиск сразу в фокусе — курсор ввода мигает в поле
    edit_.reset(L"");
    selectingText_ = false;
    const auto& mo = env_.cfg->motion().controlCenter;
    openSpring = &mo.galleryOpen;
    closeSpring = &mo.galleryClose;
    composedScale = (float)mo.galleryScale;
    show(RECT{left, top, left + w, top + h}, monitor, backdrop);
    updateBlink();
    width_ = (float)w;
    height_ = (float)h;
    // В тёмном оформлении стекло галереи тёмное и над яркими обоями: содержимое плиток белое, как подписи рядом с ними.
    // [M] В светлом над тёмными обоями — тоже белое (rec13), над светлыми — чёрное
    const float lum = backdropLuminance();
    lightTiles_ = env_.cfg->isDark() || lum < 0 || lum < 0.62f;
    layout();
    updateHitRegion();
    invalidate();
}

bool ControlGallery::matches(const ControlInfo& c, const std::wstring& q) const {
    if (q.empty()) return true;
    // Название — как показано (в английском интерфейсе — по-английски) и как есть, по-русски
    for (const wchar_t* t : {c.title, c.tileTitle}) {
        if (!t) continue;
        if (lower(t).find(q) != std::wstring::npos || lower(lang::tr(t)).find(q) != std::wstring::npos) return true;
    }
    return false;
}

void ControlGallery::layout() {
    const auto& g = env_.cfg->theme().gallery;
    const auto& c = env_.cfg->theme().controlCenter;
    auto P = [&](float v) { return pt(v); };
    const float C = P(c.cell), G = P(c.gap), pitch = C + G, slotW = 2 * C + G, slotPitch = 2 * pitch;
    items_.clear();
    sections_.clear();
    side_.clear();
    const std::wstring q = lower(query_);
    const auto& cats = controlCategories();

    struct Sec {
        std::wstring title;
        std::vector<std::pair<ControlId, ControlSize>> items;
        bool suggestions = false;
    };
    std::vector<Sec> secs;
    if (q.empty() && category_ < 0) {
        Sec s{L"Предложения", {}, true};
        for (auto [id, size] : controlSuggestions()) s.items.push_back({id, size});
        secs.push_back(std::move(s));
    }
    std::vector<bool> catHit(cats.size(), false);
    for (size_t ci = 0; ci < cats.size(); ++ci) {
        const bool titleHit = !q.empty() && lower(cats[ci].title).find(q) != std::wstring::npos;
        Sec s{cats[ci].title};
        for (const ControlInfo& info : controlCatalog()) {
            if (std::string_view(info.category) != cats[ci].key) continue;
            if (!titleHit && !matches(info, q)) continue;
            s.items.push_back({info.id, info.gallerySize});
        }
        catHit[ci] = !s.items.empty();
        if (s.items.empty() || (category_ >= 0 && (int)ci != category_)) continue;
        secs.push_back(std::move(s));
    }

    // Боковая панель: «Все элементы управления» (кроме поиска) и разделы, где что-то нашлось
    float sy = P(g.itemTop);
    auto sideAdd = [&](int category) {
        side_.push_back({category, RectF{P(g.itemX), sy, P(g.itemWidth), P(g.itemHeight)}});
        sy += P(g.itemHeight);
    };
    if (q.empty()) sideAdd(-1);
    for (size_t ci = 0; ci < cats.size(); ++ci)
        if (catHit[ci]) sideAdd((int)ci);
    sideH_ = sy + P(10);

    // Содержимое: разделы, в ряду три места по две колонки сетки Пункта управления; круги — посередине места,
    // в «Предложениях» два круга подряд делят одно место (по колонке на каждый). Подписи — под плитками
    const float x0 = P(g.gridX);
    float y = P(g.firstBaseline);
    for (const Sec& s : secs) {
        Section sec{s.title, y};
        float rowTop = y + P(g.headerToTiles);
        float rowBottom = rowTop;
        int slot = 0;
        auto placeOne = [&](ControlId id, ControlSize size, float cellX, float cellW) {
            const ControlInfo* info = controlInfo(id);
            if (!info) return;
            const float w = size == ControlSize::Small ? C : size == ControlSize::Wide ? 4 * C + 3 * G : slotW;
            const float h = size == ControlSize::Large ? 2 * C + G : C;
            Item it{id, size, RectF{cellX + (cellW - w) * 0.5f, rowTop, w, h}};
            it.captionX = cellX + cellW * 0.5f;
            it.captionW = cellW - P(2);
            ControlPainter wrapper(env_.dev->d2d.Get(), brush_.Get(), ControlPainter::Env{env_.dev, env_.cfg, controls_, nullptr}, scale(), true);
            it.caption = wrapper.wrap(info->title, g.captionSize, DWRITE_FONT_WEIGHT_REGULAR, it.captionW, 1.0f, 3);
            const float last = rowTop + h + P(g.captionBaseline) + P(g.captionLine) * (float)(std::max<size_t>(1, it.caption.size()) - 1);
            rowBottom = std::max(rowBottom, last);
            items_.push_back(std::move(it));
        };
        for (size_t k = 0; k < s.items.size(); ++k) {
            const float slotX = x0 + slot * slotPitch;
            const auto [id, size] = s.items[k];
            const bool pair = s.suggestions && size == ControlSize::Small && k + 1 < s.items.size() &&
                              s.items[k + 1].second == ControlSize::Small;
            if (pair) {
                placeOne(id, size, slotX, C);
                placeOne(s.items[k + 1].first, ControlSize::Small, slotX + pitch, C);
                ++k;
            } else {
                placeOne(id, size, slotX, slotW);
            }
            if (++slot == 3 && k + 1 < s.items.size()) {
                rowTop = rowBottom + P(g.captionToDivider);
                slot = 0;
            }
        }
        sec.divider = rowBottom + P(g.captionToDivider);
        y = sec.divider + P(g.dividerToHeader);
        sections_.push_back(std::move(sec));
    }
    contentH_ = sections_.empty() ? 0 : sections_.back().divider;
    if (!sections_.empty()) sections_.back().divider = -1; // под последним разделом линии нет
    clampScroll();
}

void ControlGallery::clampScroll() {
    scroll_.setMax(contentH_ - contentViewBottom());
    sideScroll_.setMax(sideH_ - height_);
}

float ControlGallery::contentViewBottom() const { return std::min(height_, pt(env_.cfg->theme().gallery.barTop)); }

void ControlGallery::forgetItems() {
    // Список элементов сейчас сменится (поиск, раздел): номера «под курсором», «с плюсом» и «нажат» — от прежнего списка.
    // Оставить их — читать за концом нового, более короткого списка (падение при движении мыши после набора в поиске)
    if (dragging_ && press_ >= 0 && press_ < (int)items_.size() && onDrag) onDrag(Drag::Cancel, items_[press_].id, items_[press_].size, POINT{});
    hover_ = badgeFor_ = press_ = -1;
    pressBadge_ = dragging_ = false;
    badgeT_.snap(0);
}

void ControlGallery::setQuery(std::wstring q) {
    forgetItems();
    query_ = std::move(q);
    if (edit_.text() != query_) edit_.set(query_);
    blink_.restart();
    scroll_.jumpTo(0);
    sideScroll_.jumpTo(0);
    if (!query_.empty()) category_ = -1; // поиск — по всем разделам
    layout();
    invalidate();
}

void ControlGallery::edited(TextEdit::Result r) {
    if (r == TextEdit::Result::Ignored) return;
    blink_.restart(); // пока печатают и водят курсор, он не мигает
    if (edit_.text() != query_) setQuery(edit_.text());
    else invalidate();
}

void ControlGallery::updateBlink() {
    if (searchFocused_ && active_ && isOpen()) {
        if (!blink_.running()) blink_.start(inputWindow(), kCaretTimer, env_.cfg->motion().caretBlink);
    } else {
        blink_.stop();
    }
}

void ControlGallery::onTimer(UINT_PTR id) {
    if (!blink_.onTimer(id)) return;
    if (isOpen()) invalidate(); // мигание курсора ввода
    else blink_.stop();
}

LPCWSTR ControlGallery::cursorAt(POINT p) {
    const float fx = (float)p.x, fy = (float)p.y;
    if (!searchRect().contains(fx, fy) || (!query_.empty() && clearRect().contains(fx, fy))) return nullptr;
    return IDC_IBEAM;
}

void ControlGallery::selectCategory(int category) {
    forgetItems();
    category_ = category;
    scroll_.jumpTo(0);
    layout();
    invalidate();
}

int ControlGallery::testSearch(const std::wstring& q) {
    setQuery(q);
    return (int)items_.size();
}

void ControlGallery::testSelectCategory(int index) { selectCategory(index); }

void ControlGallery::testScroll(float v) {
    scroll_.jumpTo(scroll_.target() + pt(v));
    invalidate();
}

void ControlGallery::testWheel(int delta) { wheel(delta, false); }

void ControlGallery::wheel(int delta, bool sidebar) {
    const float page = (sidebar ? height_ : contentViewBottom()) * 0.9f;
    const float step = wheelPixels(delta, pt(env_.cfg->theme().scrollLine), page);
    if ((sidebar ? sideScroll_ : scroll_).scrollBy(step, env_.cfg->motion().scroll)) invalidate();
}

bool ControlGallery::testItemCenter(ControlId id, float& xPt, float& yPt) const {
    for (const Item& it : items_)
        if (it.id == id) {
            const RectF r = itemTile(it);
            if (r.bottom() < 0 || r.y > contentViewBottom()) return false;
            xPt = r.cx() / scale();
            yPt = r.cy() / scale();
            return true;
        }
    return false;
}

// ───────────────────────────── геометрия ─────────────────────────────

RectF ControlGallery::searchRect() const {
    const auto& g = env_.cfg->theme().gallery;
    return RectF{pt(g.searchX), pt(g.searchY), pt(g.searchWidth), pt(g.searchHeight)};
}

RectF ControlGallery::clearRect() const {
    const RectF s = searchRect();
    return RectF{s.right() - s.h, s.y, s.h, s.h};
}

RectF ControlGallery::doneRect() const {
    const auto& g = env_.cfg->theme().gallery;
    const float w = pt(g.doneWidth), h = pt(g.doneHeight);
    return RectF{width_ - pt(g.doneRight) - w, height_ - pt(g.doneBottom) - h, w, h};
}

RectF ControlGallery::itemTile(const Item& it) const { return RectF{it.tile.x, it.tile.y - scroll_.value(), it.tile.w, it.tile.h}; }

RectF ControlGallery::badgeRect(const Item& it) const {
    const auto& g = env_.cfg->theme().gallery;
    const RectF t = itemTile(it);
    const float d = pt(g.badgeSize);
    return RectF{t.x + pt(g.badgeOffset) - d / 2, t.y + pt(g.badgeOffset) - d / 2, d, d};
}

int ControlGallery::itemAt(float x, float y) const {
    if (x < pt(env_.cfg->theme().gallery.sidebarWidth) || y >= contentViewBottom()) return -1;
    for (size_t i = 0; i < items_.size(); ++i)
        if (itemTile(items_[i]).contains(x, y)) return (int)i;
    return -1;
}

int ControlGallery::sideItemAt(float x, float y) const {
    if (x >= pt(env_.cfg->theme().gallery.sidebarWidth) || y < searchRect().bottom() + pt(4)) return -1;
    for (size_t i = 0; i < side_.size(); ++i) {
        RectF r = side_[i].rect;
        r.y -= sideScroll_.value();
        if (r.contains(x, y)) return (int)i;
    }
    return -1;
}

bool ControlGallery::contentScrollbar(RectF& track, RectF& knob) const {
    const auto& g = env_.cfg->theme().gallery;
    const float view = contentViewBottom();
    if (contentH_ <= view + 1) return false;
    const float w = pt(g.scrollbarWidth);
    track = RectF{width_ - pt(g.contentScrollbarRight) - w, pt(g.contentScrollbarTop), w, view - pt(g.contentScrollbarTop) - pt(6)};
    const float len = std::max(w * 2, track.h * view / contentH_);
    const float t = scroll_.value() / std::max(1.0f, contentH_ - view);
    knob = RectF{track.x, track.y + (track.h - len) * t, w, len};
    return true;
}

bool ControlGallery::sidebarScrollbar(RectF& track, RectF& knob) const {
    const auto& g = env_.cfg->theme().gallery;
    if (sideH_ <= height_ + 1) return false;
    const float w = pt(g.scrollbarWidth);
    track = RectF{pt(g.sidebarScrollbarX), pt(g.sidebarScrollbarTop), w, height_ - pt(g.sidebarScrollbarTop) - pt(10)};
    const float len = std::max(w * 2, track.h * height_ / sideH_);
    const float t = sideScroll_.value() / std::max(1.0f, sideH_ - height_);
    knob = RectF{track.x, track.y + (track.h - len) * t, w, len};
    return true;
}

Color ControlGallery::label() const { return env_.cfg->isDark() ? env_.cfg->palette().label : env_.cfg->theme().gallery.label; }

// ───────────────────────────── стекло ─────────────────────────────

void ControlGallery::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float a) {
    const auto& g = env_.cfg->theme().gallery;
    const auto& c = env_.cfg->theme().controlCenter;
    // Само окно — светлое стекло (материал окон Tahoe), без линзы у края
    glassShape(rtv, w, h, bg, env_.cfg->windowGlass(), RectF{0, 0, width_, height_}, pt(g.radius), a, 0.0f);
    // [M] Боковая панель — свой материал (розовее и ровнее по светлоте): та же фигура окна, обрезанная по разделителю
    const float side = pt(g.sidebarWidth);
    const RectF sideClip{0, 0, side, height_};
    glassShape(rtv, w, h, bg, env_.cfg->windowSidebarGlass(), RectF{0, 0, side + pt(g.radius) * 2, height_}, pt(g.radius), a, 0.0f, nullptr,
               &sideClip);
    // [M] Плитки — «стекло на стекле»: светлота почти постоянная, оттенок — от обоев под окном (как у Mac)
    const GlassStyle& gs = env_.cfg->galleryTileGlass();
    const RectF clip{side + 1, 0, width_ - side - 1, contentViewBottom()};
    for (const Item& it : items_) {
        const RectF r = itemTile(it);
        if (r.bottom() < 0 || r.y > clip.bottom()) continue;
        float rad = r.h * 0.5f;
        if (it.size == ControlSize::Small) rad = r.w * 0.5f;
        else if (it.size == ControlSize::Large) rad = pt(c.cell * c.moduleRadius);
        else if (it.size == ControlSize::Wide) rad = pt(c.cell * c.sliderRadius);
        glassShape(rtv, w, h, bg, gs, r, rad, a, a, nullptr, &clip);
    }
}

// ───────────────────────────── содержимое ─────────────────────────────

void ControlGallery::drawContent(ID2D1DeviceContext* d2d, float a) {
    if (!controls_) return;
    drawItems(d2d, a);
    drawSidebar(d2d, a);
    drawBar(d2d, a);
}

void ControlGallery::drawCategoryIcon(ID2D1DeviceContext* d2d, int category, RectF r, float a) {
    if (category < 0) {
        // «Все элементы управления» — четыре точки цветом текста, без сквиркла
        brush_->SetColor(withAlpha(label(), a));
        design().drawSymbol(d2d, "circle.grid.2x2.fill", D2D1::Point2F(r.cx(), r.cy()), r.h * 0.62f, brush_.Get(), DWRITE_FONT_WEIGHT_MEDIUM);
        return;
    }
    const ControlCategory& cat = controlCategories()[category];
    // Значок Mac из выгрузки (программа, раздел Настроек, системный тип)
    if (cat.apple && drawAppleIcon(d2d, appleIcons_, env_.dev->wic.Get(), widen(cat.apple),
                                   appleicons::styleFrom(env_.cfg->theme().iconAppearance, env_.cfg->isDark()), r, a))
        return;
    // Цветной сквиркл с белым символом — как значки разделов «Системных настроек»
    if (!squircle_) squircle_ = makeSquircle(env_.dev->d2dFactory.Get(), 1.0f);
    D2D1_MATRIX_3X2_F base;
    d2d->GetTransform(&base);
    d2d->SetTransform(D2D1::Matrix3x2F::Scale(r.w, r.h) * D2D1::Matrix3x2F::Translation(r.x, r.y) * base);
    brush_->SetColor(withAlpha(cat.tint, a));
    if (squircle_) d2d->FillGeometry(squircle_.Get(), brush_.Get());
    d2d->SetTransform(base);
    brush_->SetColor(withAlpha(cat.glyph, a));
    design().drawSymbol(d2d, cat.symbol, D2D1::Point2F(r.cx(), r.cy()), r.h * 0.52f, brush_.Get(), DWRITE_FONT_WEIGHT_MEDIUM);
}

void ControlGallery::drawSidebar(ID2D1DeviceContext* d2d, float a) {
    const auto& g = env_.cfg->theme().gallery;
    const Palette& pal = env_.cfg->palette();
    const bool dark = env_.cfg->isDark();
    auto P = [&](float v) { return pt(v); };
    const float side = P(g.sidebarWidth);
    const Color text = label();

    // Разделы: значок 26 pt и название; выбранный — серая плашка (окно в фокусе поиска — «неактивное» выделение)
    const RectF sr = searchRect();
    d2d->PushAxisAlignedClip(D2D1::RectF(0, sr.bottom() + P(4), side - P(1), height_), D2D1_ANTIALIAS_MODE_ALIASED);
    Font f = design().font(g.itemTextSize, scale());
    for (size_t i = 0; i < side_.size(); ++i) {
        const SideItem& it = side_[i];
        RectF r = it.rect;
        r.y -= sideScroll_.value();
        if (r.bottom() < sr.bottom() || r.y > height_) continue;
        const bool sel = it.category == category_ && query_.empty();
        if (sel || (int)i == sideHover_) {
            Color fill = g.selection;
            if (!sel) fill.a *= 0.4f;
            brush_->SetColor(withAlpha(fill, a));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(r), P(g.itemRadius), P(g.itemRadius)), brush_.Get());
        }
        const float ic = P(g.itemIcon);
        drawCategoryIcon(d2d, it.category, RectF{r.x + P(g.itemIconX) - ic / 2, r.cy() - ic / 2, ic, ic}, a);
        const std::wstring title = it.category < 0 ? L"Все элементы управления" : controlCategories()[it.category].title;
        // Длинное название — в две строки, как у Mac («Быстрое переключение / пользователей»)
        const float tx = r.x + P(g.itemTextX), tw = r.right() - tx - P(4);
        ControlPainter wrapper(d2d, brush_.Get(), ControlPainter::Env{env_.dev, env_.cfg, controls_, nullptr}, scale(), true);
        const std::vector<std::wstring> lines = wrapper.wrap(title, g.itemTextSize, DWRITE_FONT_WEIGHT_REGULAR, tw, 1.0f, 2);
        const float lh = f.lineHeight;
        float top = r.cy() - lh * (float)lines.size() * 0.5f;
        brush_->SetColor(withAlpha(text, a));
        for (const std::wstring& line : lines) {
            design().drawText(d2d, f, line, D2D1::RectF(tx, top, tx + tw, top + lh), brush_.Get());
            top += lh;
        }
    }
    if (side_.empty()) {
        Font fc = design().font(g.itemTextSize, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
        brush_->SetColor(withAlpha(Color{text.r, text.g, text.b, text.a * 0.6f}, a));
        design().drawText(d2d, fc, L"Ничего не найдено", D2D1::RectF(0, P(g.itemTop), side, P(g.itemTop + g.itemHeight)), brush_.Get());
    }
    d2d->PopAxisAlignedClip();

    // Поиск: белая капсула, лупа, подсказка или текст, курсор ввода; в фокусе — кольцо цвета акцента снаружи
    const float rad = sr.h / 2;
    brush_->SetColor(withAlpha(dark ? Color{1, 1, 1, 0.14f} : Color{1, 1, 1, 1}, a));
    d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(sr), rad, rad), brush_.Get());
    if (searchFocused_ && active_) {
        const float e = P(g.focusRing) * 0.5f;
        const RectF fr{sr.x - e, sr.y - e, sr.w + e * 2, sr.h + e * 2};
        brush_->SetColor(withAlpha(Color{pal.accent.r, pal.accent.g, pal.accent.b, 0.85f}, a));
        d2d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(fr), fr.h / 2, fr.h / 2), brush_.Get(), P(g.focusRing));
    }
    const Color hintC = dark ? pal.secondaryLabel : Color{0, 0, 0, 0.42f};
    brush_->SetColor(withAlpha(hintC, a));
    design().drawSymbol(d2d, "magnifyingglass", D2D1::Point2F(sr.x + P(g.searchIconX), sr.cy()), P(13), brush_.Get(), DWRITE_FONT_WEIGHT_MEDIUM);
    Font body = design().font(TextStyle::Body, scale());
    const float tx = sr.x + P(g.searchTextX), tr = sr.right() - P(24);
    if (edit_.empty()) {
        design().drawText(d2d, body, L"Поиск", D2D1::RectF(tx, sr.y, tr, sr.bottom()), brush_.Get());
    } else {
        const RectF cr = clearRect();
        brush_->SetColor(withAlpha(dark ? pal.tertiaryLabel : Color{0, 0, 0, 0.5f}, a));
        design().drawSymbol(d2d, "xmark.circle.fill", D2D1::Point2F(cr.cx(), cr.cy()), P(13), brush_.Get());
    }
    {
        // Набранное: курсор где угодно, выделение, длинный запрос прокручивается за курсором (ui/TextEdit.h)
        TextEdit::Style st;
        st.text = withAlpha(dark ? pal.label : Color{0, 0, 0, 0.85f}, a);
        st.selection = withAlpha(active_ ? pal.textSelection : pal.textSelectionInactive, a);
        st.caret = withAlpha(pal.accent, a);
        st.caretWidth = std::max(1.0f, P(1.5f));
        st.caretTop = sr.cy() - P(15) / 2;
        st.caretBottom = sr.cy() + P(15) / 2;
        st.emptyCaretDx = std::max(1.0f, P(1.5f)) * 0.5f;
        st.endPad = P(2);
        st.focused = searchFocused_;
        st.caretOn = active_ && blink_.on();
        edit_.draw(d2d, brush_.Get(), body, RectF{tx, sr.y, tr - tx, sr.h}, st);
    }

    // Линия между боковой панелью и содержимым
    brush_->SetColor(withAlpha(g.separator, a));
    d2d->FillRectangle(D2D1::RectF(side - std::max(1.0f, P(1)), 0, side, height_), brush_.Get());

    RectF track, knob;
    if (sidebarScrollbar(track, knob)) {
        brush_->SetColor(withAlpha(g.scrollKnob, a * 0.85f));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(knob), knob.w / 2, knob.w / 2), brush_.Get());
    }
}

void ControlGallery::drawItems(ID2D1DeviceContext* d2d, float a) {
    const auto& g = env_.cfg->theme().gallery;
    auto P = [&](float v) { return pt(v); };
    const float side = P(g.sidebarWidth);
    const float viewBottom = contentViewBottom();
    const Color text = label();
    d2d->PushAxisAlignedClip(D2D1::RectF(side, 0, width_, viewBottom), D2D1_ANTIALIAS_MODE_ALIASED);

    // Заголовки разделов (13 pt полужирным) и линии между разделами
    Font head = design().font(g.headerSize, scale(), DWRITE_FONT_WEIGHT_BOLD);
    for (const Section& s : sections_) {
        const float base = s.baseline - scroll_.value();
        if (base > -P(20) && base < viewBottom + P(20)) {
            auto lay = design().layout(head, s.title, width_ - P(g.headerX) - P(g.dividerRight), head.lineHeight * 2);
            if (lay) {
                DWRITE_LINE_METRICS lm{};
                UINT32 n = 0;
                lay->GetLineMetrics(&lm, 1, &n);
                DWRITE_TEXT_METRICS tm{};
                lay->GetMetrics(&tm);
                brush_->SetColor(withAlpha(text, a));
                d2d->DrawTextLayout(D2D1::Point2F(P(g.headerX), base - (tm.top + lm.baseline)), lay.Get(), brush_.Get());
            }
        }
        if (s.divider >= 0) {
            const float y = s.divider - scroll_.value();
            const float th = std::max(1.0f, std::round(P(1)));
            brush_->SetColor(withAlpha(g.separator, a));
            d2d->FillRectangle(D2D1::RectF(P(g.headerX) + P(1), y - th * 0.5f, width_ - P(g.dividerRight), y + th * 0.5f), brush_.Get());
        }
    }

    // Плитки — то же содержимое, что в Пункте управления (живое: «Wi-Fi Выкл.», «100 %»), подписи — под ними
    ID2D1Bitmap* art = artwork ? artwork() : nullptr;
    ControlPainter painter(d2d, brush_.Get(), ControlPainter::Env{env_.dev, env_.cfg, controls_, art}, scale(), lightTiles_);
    Font cap = design().font(g.captionSize, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
    const float capLine = P(g.captionLine);
    for (size_t i = 0; i < items_.size(); ++i) {
        const Item& it = items_[i];
        const RectF r = itemTile(it);
        if (r.y > viewBottom || r.bottom() + P(60) < 0) continue;
        ControlPainter::View v;
        v.id = it.id;
        v.size = it.size;
        v.on = controls_->isOn(it.id) ? 1.0f : 0.0f;
        painter.module(v, r, a);
        // Подпись: по центру под плиткой, до трёх строк; базовая линия первой — в captionBaseline pt под плиткой
        brush_->SetColor(withAlpha(text, a));
        float base = r.bottom() + P(g.captionBaseline);
        for (const std::wstring& line : it.caption) {
            auto lay = design().layout(cap, line, it.captionW, cap.lineHeight * 2);
            if (lay) {
                DWRITE_LINE_METRICS lm{};
                UINT32 n = 0;
                lay->GetLineMetrics(&lm, 1, &n);
                DWRITE_TEXT_METRICS tm{};
                lay->GetMetrics(&tm);
                d2d->DrawTextLayout(D2D1::Point2F(it.captionX - it.captionW / 2, base - (tm.top + lm.baseline)), lay.Get(), brush_.Get());
            }
            base += capLine;
        }
    }
    // [M] rec14: у элемента под курсором — зелёный кружок «+» у левого верхнего угла
    const float bt = (float)std::clamp(badgeT_.value(), 0.0, 1.0);
    if (badgeFor_ >= 0 && badgeFor_ < (int)items_.size() && bt > 0.002f) {
        const RectF b = badgeRect(items_[badgeFor_]);
        brush_->SetColor(withAlpha(g.addBadge, a * bt));
        d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(b.cx(), b.cy()), b.w / 2, b.h / 2), brush_.Get());
        const float arm = b.w * 0.27f, th = std::max(1.0f, P(1.6f));
        brush_->SetColor(D2D1::ColorF(1, 1, 1, a * bt));
        d2d->FillRectangle(D2D1::RectF(b.cx() - arm, b.cy() - th / 2, b.cx() + arm, b.cy() + th / 2), brush_.Get());
        d2d->FillRectangle(D2D1::RectF(b.cx() - th / 2, b.cy() - arm, b.cx() + th / 2, b.cy() + arm), brush_.Get());
    }
    if (items_.empty() && !query_.empty()) {
        // [M] rec13: ничего не нашлось — и боковая панель, и содержимое пустые (без надписи)
    }
    d2d->PopAxisAlignedClip();

    // Полоса прокрутки содержимого: светлая дорожка и серый бегунок (мышь подключена — полосы видны всегда)
    RectF track, knob;
    if (contentScrollbar(track, knob)) {
        brush_->SetColor(withAlpha(g.scrollTrack, a));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(track), track.w / 2, track.w / 2), brush_.Get());
        brush_->SetColor(withAlpha(g.scrollKnob, a));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(knob), knob.w / 2, knob.w / 2), brush_.Get());
    }
}

void ControlGallery::drawBar(ID2D1DeviceContext* d2d, float a) {
    const auto& g = env_.cfg->theme().gallery;
    const Palette& pal = env_.cfg->palette();
    auto P = [&](float v) { return pt(v); };
    const float top = contentViewBottom();
    const float th = std::max(1.0f, std::round(P(1)));
    brush_->SetColor(withAlpha(g.separator, a));
    d2d->FillRectangle(D2D1::RectF(P(g.hintX), top - th * 0.5f, width_ - P(g.dividerRight), top + th * 0.5f), brush_.Get());
    // Подсказка (две строки) и «Готово» — синяя капсула с белым текстом
    const RectF done = doneRect();
    Font hint = design().font(g.hintSize, scale());
    const std::wstring lines[2] = {L"Перетяните элемент управления на нужное место", L"в Пункте управления или строке меню…"};
    float base = top + P(g.hintBaseline);
    brush_->SetColor(withAlpha(label(), a));
    for (const std::wstring& line : lines) {
        auto lay = design().layout(hint, line, std::max(1.0f, done.x - P(g.hintX) - P(12)), hint.lineHeight * 2);
        if (lay) {
            DWRITE_LINE_METRICS lm{};
            UINT32 n = 0;
            lay->GetLineMetrics(&lm, 1, &n);
            DWRITE_TEXT_METRICS tm{};
            lay->GetMetrics(&tm);
            d2d->DrawTextLayout(D2D1::Point2F(P(g.hintX), base - (tm.top + lm.baseline)), lay.Get(), brush_.Get());
        }
        base += P(g.hintLine);
    }
    Color fill = g.doneColor;
    if (donePressed_) fill = Color{fill.r * 0.82f, fill.g * 0.82f, fill.b * 0.82f, fill.a};
    brush_->SetColor(withAlpha(fill, a));
    d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(done), done.h / 2, done.h / 2), brush_.Get());
    Font df = design().font(g.doneTextSize, scale(), DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Center);
    brush_->SetColor(withAlpha(pal.accentText, a));
    design().drawText(d2d, df, L"Готово", toD2D(done), brush_.Get());
}

std::vector<RECT> ControlGallery::hitRects() { return {RECT{0, 0, (LONG)std::ceil(width_), (LONG)std::ceil(height_)}}; }

// ───────────────────────────── ввод ─────────────────────────────

void ControlGallery::onMouse(UINT msg, POINT p) {
    const auto& g = env_.cfg->theme().gallery;
    const auto& mo = env_.cfg->motion().controlCenter;
    const float fx = (float)p.x, fy = (float)p.y;
    auto toScreen = [&](float x, float y) {
        const RECT& cr = contentRect();
        return POINT{cr.left + (LONG)std::round(x), cr.top + (LONG)std::round(y)};
    };
    switch (msg) {
    case WM_MOUSELEAVE:
        if (hover_ >= 0 || sideHover_ >= 0) {
            hover_ = sideHover_ = -1;
            badgeT_.setTarget(0.0, mo.hoverOut);
            invalidate();
        }
        return;
    case WM_MOUSEWHEEL: {
        // Колесо — над той частью окна, где курсор (боковая панель или содержимое); движение плавное
        POINT c;
        GetCursorPos(&c);
        wheel(p.x, (float)(c.x - contentRect().left) < pt(g.sidebarWidth));
        return;
    }
    case WM_MOUSEMOVE: {
        if (selectingText_) {
            edited(edit_.mouseDrag(fx));
            return;
        }
        if (scrollDrag_) {
            RectF track, knob;
            const bool ok = scrollDrag_ == 1 ? contentScrollbar(track, knob) : sidebarScrollbar(track, knob);
            if (ok) {
                // Бегунок двигает содержимое сразу, без пружины
                const float t = std::clamp((fy - scrollGrab_ - track.y) / std::max(1.0f, track.h - knob.h), 0.0f, 1.0f);
                if (scrollDrag_ == 1) scroll_.jumpTo(t * (contentH_ - contentViewBottom()));
                else sideScroll_.jumpTo(t * (sideH_ - height_));
                invalidate();
            }
            return;
        }
        if (press_ >= 0 && !dragging_ && !pressBadge_ &&
            std::hypot(fx - pressAt_.x, fy - pressAt_.y) > pt((float)mo.dragThreshold)) {
            dragging_ = true;
            badgeT_.setTarget(0.0, mo.hoverOut);
            if (onDrag) onDrag(Drag::Begin, items_[press_].id, items_[press_].size, toScreen(fx, fy));
        }
        if (dragging_) {
            if (onDrag) onDrag(Drag::Move, items_[press_].id, items_[press_].size, toScreen(fx, fy));
            return;
        }
        // «+» остаётся у элемента, пока курсор на нём или на самом «+»
        int h = itemAt(fx, fy);
        if (h < 0 && badgeFor_ >= 0 && badgeT_.target() > 0.5 && badgeRect(items_[badgeFor_]).contains(fx, fy)) h = badgeFor_;
        if (h != hover_) {
            hover_ = h;
            if (h >= 0) {
                badgeFor_ = h;
                badgeT_.setTarget(1.0, mo.hoverIn);
            } else {
                badgeT_.setTarget(0.0, mo.hoverOut);
            }
            invalidate();
        }
        const int sh = sideItemAt(fx, fy);
        if (sh != sideHover_) {
            sideHover_ = sh;
            invalidate();
        }
        return;
    }
    case WM_LBUTTONDOWN: {
        const RectF sr = searchRect();
        if (sr.contains(fx, fy)) {
            searchFocused_ = true;
            if (!query_.empty() && clearRect().contains(fx, fy)) {
                setQuery(L"");
            } else {
                // Щелчок ставит курсор, двойной — выделяет слово, тройной — всё, протягивание — выделение
                selectingText_ = true;
                edited(edit_.mouseDown(fx, GetKeyState(VK_SHIFT) < 0));
            }
            updateBlink();
            invalidate();
            return;
        }
        if (doneRect().contains(fx, fy)) {
            donePressed_ = true;
            invalidate();
            return;
        }
        RectF track, knob;
        if (contentScrollbar(track, knob) && RectF{track.x - pt(3), track.y, track.w + pt(6), track.h}.contains(fx, fy)) {
            scrollDrag_ = 1;
            scrollGrab_ = knob.contains(fx, fy) ? fy - knob.y : knob.h / 2;
            onMouse(WM_MOUSEMOVE, p);
            return;
        }
        if (sidebarScrollbar(track, knob) && RectF{track.x - pt(3), track.y, track.w + pt(6), track.h}.contains(fx, fy)) {
            scrollDrag_ = 2;
            scrollGrab_ = knob.contains(fx, fy) ? fy - knob.y : knob.h / 2;
            onMouse(WM_MOUSEMOVE, p);
            return;
        }
        if (badgeFor_ >= 0 && badgeT_.value() > 0.3 && badgeRect(items_[badgeFor_]).contains(fx, fy)) {
            press_ = badgeFor_;
            pressBadge_ = true;
            return;
        }
        if (int i = itemAt(fx, fy); i >= 0) {
            press_ = i;
            pressBadge_ = false;
            pressAt_ = p;
            return;
        }
        if (int s = sideItemAt(fx, fy); s >= 0) {
            selectCategory(side_[s].category);
            return;
        }
        // [M] rec15/16: окно галереи не двигается — оно всегда по центру экрана
        return;
    }
    case WM_LBUTTONUP: {
        scrollDrag_ = 0;
        if (selectingText_) {
            selectingText_ = false;
            return;
        }
        if (donePressed_) {
            donePressed_ = false;
            invalidate();
            if (doneRect().contains(fx, fy) && onDone) onDone();
            return;
        }
        if (press_ < 0) return;
        const Item it = items_[press_];
        const bool wasBadge = pressBadge_, wasDrag = dragging_;
        press_ = -1;
        pressBadge_ = dragging_ = false;
        if (wasDrag) {
            if (onDrag) onDrag(Drag::Drop, it.id, it.size, toScreen(fx, fy));
            return;
        }
        if (wasBadge) {
            // Меню — под «+», от его левого края
            const RectF b = badgeRect(it);
            if (b.contains(fx, fy) && onAddMenu) onAddMenu(it.id, it.size, toScreen(b.x, b.bottom() + pt(4)));
        }
        return;
    }
    }
}

bool ControlGallery::onKeyMsg(UINT msg, WPARAM wp) {
    const bool ctrl = GetKeyState(VK_CONTROL) < 0;
    if (msg == WM_KEYDOWN) {
        if (wp == VK_ESCAPE) {
            if (dragging_ && press_ >= 0) {
                if (onDrag) onDrag(Drag::Cancel, items_[press_].id, items_[press_].size, POINT{});
                dragging_ = false;
                press_ = -1;
            } else if (!query_.empty()) {
                setQuery(L"");
            } else if (onDone) {
                onDone();
            }
            return true;
        }
        if (ctrl && wp == 'F') {
            searchFocused_ = true;
            edit_.selectAll(); // ⌘F у Mac выделяет набранное — новый поиск заменяет его
            updateBlink();
            invalidate();
            return true;
        }
        if (!searchFocused_) return false;
        // Поле поиска: ← →, Home/End, Delete, Ctrl+A/C/X/V/Z (Backspace и буквы — в WM_CHAR)
        const TextEdit::Result r = edit_.keyDown(wp);
        edited(r);
        return r != TextEdit::Result::Ignored;
    }
    if (msg == WM_CHAR) {
        if (!searchFocused_) return false;
        const wchar_t c = (wchar_t)wp;
        if (c == 13 || c == 27 || c == 9) return true; // Enter, Esc, Tab — не текст
        edited(edit_.character(c));
        return true;
    }
    return false;
}

bool ControlGallery::tickContent(double dt) {
    bool anim = badgeT_.step(dt);
    if (scroll_.step(dt) | sideScroll_.step(dt)) {
        anim = true;
        // Под неподвижным курсором проехал другой элемент — «+» переходит к нему
        POINT c;
        const RECT& cr = contentRect();
        if (!dragging_ && press_ < 0 && GetCursorPos(&c) && PtInRect(&cr, c)) {
            const int h = itemAt((float)(c.x - cr.left), (float)(c.y - cr.top));
            if (h != hover_) {
                hover_ = h;
                if (h >= 0) badgeFor_ = h;
                badgeT_.setTarget(h >= 0 ? 1.0 : 0.0, h >= 0 ? env_.cfg->motion().controlCenter.hoverIn : env_.cfg->motion().controlCenter.hoverOut);
            }
        }
    }
    if (badgeT_.value() < 0.002 && badgeT_.resting() && hover_ < 0) badgeFor_ = -1;
    if (!isOpen()) blink_.stop();
    return anim;
}

void ControlGallery::onActivated(bool active) {
    if (active_ == active) return;
    active_ = active;
    updateBlink();
    invalidate();
}

} // namespace tahoe
