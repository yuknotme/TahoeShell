#include "ui/Spotlight.h"
#include "core/Log.h"
#include "platform/AppleIcons.h"
#include "platform/Launcher.h"
#include "render/Draw2D.h"

namespace tahoe {

namespace {
D2D1_COLOR_F col(Color c, float a) { return D2D1::ColorF(c.r, c.g, c.b, c.a * a); }
}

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
    // Окно — под самую большую панель; форма стекла внутри него растёт и сжимается
    maxW_ = t.width * (float)mo.expandWidth;
    maxH_ = t.barHeight + t.listPad * 2 + t.maxRows * t.rowHeight;
    const int w = (int)std::ceil(maxW_ * s), h = (int)std::ceil(maxH_ * s);
    const int cx = (monitor.rect.left + monitor.rect.right) / 2;
    const int top = monitor.rect.top + (int)std::round((monitor.rect.bottom - monitor.rect.top) * t.top);
    RECT content{cx - w / 2, top, cx - w / 2 + w, top + h};
    // Как у Mac: Spotlight открывается с прошлым запросом, выделенным целиком, — набор заменяет его, ↵ ищет снова
    const std::wstring last = query_;
    query_.clear();
    quick_.clear();
    files_.clear();
    results_.clear();
    sel_ = 0;
    height_.snap(t.barHeight);
    width_.snap(t.width);
    height_.setEpsilon(0.05);
    width_.setEpsilon(0.05);
    if (search_) search_->refreshApps();
    show(content, monitor, backdrop);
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
    if (edit_.text() != query_) setQuery(edit_.text());
    else invalidate();
}

void Spotlight::filesReady(uint64_t generation) {
    if (!search_ || generation != fileGen_) return;
    files_ = search_->takeFiles(generation);
    std::erase_if(files_, [this](const SearchItem& it) { return !wanted(it); });
    rebuild();
}

void Spotlight::rebuild() {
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
    const bool expanded = !results_.empty();
    const float target = targetHeightPt();
    height_.setTarget(target, target > height_.value() ? mo.expand : mo.collapse);
    width_.setTarget(expanded ? t.width * (float)mo.expandWidth : t.width, expanded ? mo.expand : mo.collapse);
    invalidate();
}

float Spotlight::targetHeightPt() const {
    const auto& t = env_.cfg->theme().spotlight;
    if (results_.empty()) return t.barHeight;
    return t.barHeight + t.listPad * 2 + (float)results_.size() * t.rowHeight;
}

RectF Spotlight::panelRect(float appear) const {
    const float k = (float)env_.cfg->motion().controlCenter.appearScale;
    const float sc = k + (1.0f - k) * appear; // появление — лёгкое «вырастание» от центра капсулы
    const float W = pt((float)width_.value()) * sc, H = pt((float)height_.value());
    const float barH = pt(env_.cfg->theme().spotlight.barHeight);
    const float cx = pt(maxW_) * 0.5f;
    const float top = barH * 0.5f * (1 - sc);
    return RectF{cx - W * 0.5f, top, W, std::max(barH * sc, H - (H - barH) * (1 - sc))};
}

bool Spotlight::tickContent(double dt) {
    bool anim = height_.step(dt);
    anim |= width_.step(dt);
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
}

ID2D1Bitmap* Spotlight::iconFor(const SearchItem& it) {
    if ((it.icon.empty() && it.apple.empty()) || !icons_) return nullptr;
    const int px = (int)std::ceil(pt(env_.cfg->theme().spotlight.rowIcon) * 2);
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
    auto found = iconCache_.find(src);
    if (found != iconCache_.end()) return found->second.bitmap.Get();
    Icon ic;
    ic.request = icons_->request(src, px);
    iconCache_[src] = ic;
    if (iconCache_.size() > 400) iconCache_.clear(); // не копим бесконечно
    return nullptr;
}

bool Spotlight::onIconReady(uint64_t id, IconImage& img) {
    for (auto& [src, ic] : iconCache_) {
        if (ic.request != id) continue;
        if (img.valid())
            env_.dev->d2d->CreateBitmap(D2D1::SizeU(img.width, img.height), img.pixels.data(), img.width * 4,
                                        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                                        &ic.bitmap);
        invalidate();
        return true;
    }
    return false;
}

void Spotlight::drawContent(ID2D1DeviceContext* d2d, float a) {
    const auto& t = env_.cfg->theme().spotlight;
    const Palette& pal = env_.cfg->palette();
    const RectF r = panelRect(a);
    const float barH = pt(t.barHeight);
    // raw — набранное пользователем: не переводится (core/Lang.h)
    auto text = [&](const std::wstring& s, float size, DWRITE_FONT_WEIGHT w, float x, float baseline, float maxW, D2D1_COLOR_F c,
                    TextAlign align = TextAlign::Leading, bool raw = false) {
        if (s.empty()) return 0.0f;
        Font f = design().font(size, scale(), w, align);
        auto lay = raw ? design().layoutRaw(f, s, std::max(1.0f, maxW), f.lineHeight * 2)
                       : design().layout(f, s, std::max(1.0f, maxW), f.lineHeight * 2);
        if (!lay) return 0.0f;
        ComPtr<IDWriteInlineObject> dots;
        env_.dev->dwrite->CreateEllipsisTrimmingSign(f.format.Get(), &dots);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        lay->SetTrimming(&trim, dots.Get());
        DWRITE_LINE_METRICS lm{};
        UINT32 n = 0;
        lay->GetLineMetrics(&lm, 1, &n);
        DWRITE_TEXT_METRICS tm{};
        lay->GetMetrics(&tm);
        brush_->SetColor(c);
        d2d->DrawTextLayout(D2D1::Point2F(x, baseline - (tm.top + lm.baseline)), lay.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        return std::min(tm.widthIncludingTrailingWhitespace - f.tracking, maxW);
    };

    // Строка поиска: лупа, текст или подсказка, курсор
    Font big = design().font(t.fontSize, scale());
    const float capY = r.y + design().capCenter(big, barH);
    brush_->SetColor(col(pal.secondaryLabel, a));
    design().drawSymbol(d2d, "magnifyingglass", D2D1::Point2F(r.x + pt(t.iconX), capY), pt(t.iconSize), brush_.Get(),
                        DWRITE_FONT_WEIGHT_MEDIUM);
    const float tx = r.x + pt(t.textX);
    Font probe = design().font(t.fontSize, scale());
    float baseline = r.y + barH * 0.5f;
    {
        auto lay = design().layout(probe, L"Hg", 1000, barH);
        DWRITE_LINE_METRICS lm{};
        UINT32 n = 0;
        if (lay) {
            lay->GetLineMetrics(&lm, 1, &n);
            DWRITE_TEXT_METRICS tm{};
            lay->GetMetrics(&tm);
            baseline = r.y + tm.top + lm.baseline;
        }
    }
    const float maxText = r.right() - pt(20) - tx;
    if (edit_.empty()) text(L"Поиск Spotlight", t.fontSize, DWRITE_FONT_WEIGHT_REGULAR, tx, baseline, maxText, col(pal.tertiaryLabel, a));
    {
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
        st.focused = isOpen();
        st.caretOn = blink_.on();
        edit_.draw(d2d, brush_.Get(), probe, RectF{tx, r.y, maxText, barH}, st);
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
        if (ID2D1Bitmap* bmp = iconFor(it)) {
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
            text(it.detail, t.detailSize, DWRITE_FONT_WEIGHT_REGULAR, r.right() - pt(20) - detailW, y + pt(t.singleBaseline), detailW,
                 col(pal.tertiaryLabel, reveal), TextAlign::Trailing);
        if (it.subtitle.empty()) {
            text(it.title, t.titleSize, DWRITE_FONT_WEIGHT_REGULAR, textX, y + pt(t.singleBaseline), titleW, col(pal.label, reveal));
        } else {
            text(it.title, t.titleSize, DWRITE_FONT_WEIGHT_REGULAR, textX, y + pt(t.titleBaseline), titleW, col(pal.label, reveal));
            text(it.subtitle, t.subtitleSize, DWRITE_FONT_WEIGHT_REGULAR, textX, y + pt(t.subtitleBaseline), titleW,
                 col(pal.secondaryLabel, reveal));
        }
    }
    d2d->PopAxisAlignedClip();
}

std::vector<RECT> Spotlight::hitRects() {
    RectF r = panelRect(1.0f);
    return {RECT{(LONG)std::floor(r.x), (LONG)std::floor(r.y), (LONG)std::ceil(r.right()), (LONG)std::ceil(r.bottom())}};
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
    return p.x >= r.x + pt(t.textX) && p.x <= r.right() && p.y >= r.y && p.y < r.y + pt(t.barHeight) ? IDC_IBEAM : nullptr;
}

void Spotlight::onMouse(UINT msg, POINT p) {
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
    int i = rowAt(p);
    if (msg == WM_MOUSEMOVE && i >= 0 && i != sel_) {
        sel_ = i;
        invalidate();
    } else if (msg == WM_LBUTTONUP && i >= 0) {
        launch(i);
    }
}

bool Spotlight::onKeyMsg(UINT msg, WPARAM wp) {
    if (msg == WM_KEYDOWN) {
        switch (wp) {
        case VK_DOWN:
            if (!results_.empty()) sel_ = (sel_ + 1) % (int)results_.size();
            invalidate();
            return true;
        case VK_UP:
            if (!results_.empty()) sel_ = (sel_ + (int)results_.size() - 1) % (int)results_.size();
            invalidate();
            return true;
        }
        // Поле поиска: ← →, Home/End, Delete, Ctrl+A/C/X/V/Z
        const TextEdit::Result r = edit_.keyDown(wp);
        edited(r);
        return r != TextEdit::Result::Ignored;
    }
    if (msg != WM_CHAR) return false;
    const wchar_t c = (wchar_t)wp;
    switch (c) {
    case 27: // Esc: сначала очистить, потом закрыть — как в macOS
        if (!query_.empty()) setQuery(L"");
        else hide(true);
        return true;
    case 13:
        launch(sel_);
        return true;
    case 10: // Ctrl+Enter — ⌘↩ у Mac: показать файл, папку или программу в Проводнике (в Finder)
        reveal(sel_);
        return true;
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

} // namespace tahoe
