#include "ui/SettingsWindow.h"
#include "render/Draw2D.h"

namespace tahoe {

namespace {
// [≈] геометрия окна «Системных настроек» Tahoe; радиус окна 26 pt — [R] (MacRumors, NSConvolutionOverride)
constexpr float kW = 680, kH = 520, kRadius = 26, kSidebarW = 210, kInset = 8, kSidebarRadius = 18;
constexpr float kRowH = 40, kGroupRadius = 12, kTraffic = 12, kTrafficGap = 8;
}

void SettingsWindow::buildPanes() {
    panes_.clear();
    auto sw = [](std::wstring label, std::string path, bool group = false) {
        Row r{RowKind::Switch, std::move(label), std::move(path)};
        r.group = group;
        return r;
    };
    auto sl = [](std::wstring label, std::string path, float mn, float mx, bool group = false) {
        Row r{RowKind::Slider, std::move(label), std::move(path)};
        r.minV = mn;
        r.maxV = mx;
        r.group = group;
        return r;
    };
    auto seg = [](std::wstring label, std::string path, std::vector<std::pair<std::string, std::wstring>> opts, bool group = false) {
        Row r{RowKind::Segmented, std::move(label), std::move(path)};
        r.options = std::move(opts);
        r.group = group;
        return r;
    };
    auto btn = [](std::wstring label, std::function<void()> act, bool group = false) {
        Row r{RowKind::Button, std::move(label), ""};
        r.action = std::move(act);
        r.group = group;
        return r;
    };
    auto info = [](std::wstring label, std::wstring value, bool group = false) {
        Row r{RowKind::Info, std::move(label), ""};
        r.info = std::move(value);
        r.group = group;
        return r;
    };

    panes_.push_back({L"Рабочий стол и Dock", L"", Color{0.15f, 0.15f, 0.17f, 1},
                      {sl(L"Размер", "theme.dock.iconSize", 28, 80, true), sw(L"Увеличение", "theme.dock.magnification"),
                       sl(L"Увеличенный размер", "theme.dock.magnifiedSize", 40, 128),
                       sw(L"Автоматически показывать и скрывать Dock", "motion.dock.autohide.enabled", true),
                       sw(L"Показывать индикаторы открытых приложений", "theme.dock.showDots"),
                       sw(L"Развёрнутые окна не заходят под Dock", "theme.dock.reserveSpace"),
                       seg(L"Значки приложений", "theme.dock.iconStyle", {{"auto", L"Авто"}, {"plate", L"Подложка"}, {"original", L"Как есть"}}, true)}});
    panes_.push_back({L"Строка меню", L"", Color{0.0f, 0.48f, 1.0f, 1},
                      {seg(L"Фон строки меню", "theme.menuBar.background", {{"transparent", L"Прозрачный"}, {"glass", L"Стекло"}}, true),
                       sw(L"Строка меню на всех мониторах", "theme.menuBar.allMonitors"),
                       seg(L"Сочетания клавиш в меню", "theme.menu.shortcutStyle", {{"mac", L"⌘ Mac"}, {"windows", L"Ctrl Windows"}}, true)}});
    panes_.push_back({L"Оформление", L"", Color{0.35f, 0.35f, 0.38f, 1},
                      {seg(L"Оформление", "theme.appearance", {{"auto", L"Авто"}, {"light", L"Светлое"}, {"dark", L"Тёмное"}}, true),
                       info(L"Шрифт", pickFontFamily(env_.dev->dwrite.Get(), env_.cfg->theme().fontFamilies), true)}});
    panes_.push_back({L"Основные", L"", Color{0.55f, 0.55f, 0.58f, 1},
                      {sw(L"Запускать при входе в систему", "autostart", true),
                       btn(L"Открыть папку настроек…", [this] { if (onOpenConfigFolder) onOpenConfigFolder(); }, true),
                       btn(L"Выйти из TahoeShell и вернуть панель задач", [this] { if (onQuit) onQuit(); })}});
    panes_.push_back({L"О TahoeShell", L"", Color{0.2f, 0.6f, 0.35f, 1},
                      {info(L"Версия", L"0.5", true), info(L"Внешний вид", L"macOS Tahoe 26"),
                       info(L"Замеры", L"docs/tahoe-reference.md"), info(L"Конфиг", env_.cfg->dir())}});
}

void SettingsWindow::openCentered(const MonitorInfo& monitor) {
    const float s = monitor.scale * env_.cfg->theme().uiScale;
    int w = (int)std::ceil(kW * s), h = (int)std::ceil(kH * s);
    int cx = (monitor.work.left + monitor.work.right) / 2, cy = (monitor.work.top + monitor.work.bottom) / 2;
    RECT content{cx - w / 2, cy - h / 2, cx - w / 2 + w, cy - h / 2 + h};
    if (isOpen()) {
        SetForegroundWindow(inputWindow());
        return;
    }
    show(content, monitor, nullptr);
    width_ = pt(kW);
    height_ = pt(kH);
    buildPanes();
    layoutPane();
    updateHitRegion();
    invalidate();
}

void SettingsWindow::testSelectPane(int pane) {
    if (pane >= 0 && pane < (int)panes_.size()) pane_ = pane;
    layoutPane();
    invalidate();
}

void SettingsWindow::layoutPane() {
    sidebar_ = RectF{pt(kInset), pt(kInset), pt(kSidebarW), height_ - pt(kInset) * 2};
    if (panes_.empty()) return;
    float x = sidebar_.right() + pt(20), w = width_ - x - pt(20);
    float y = pt(58);
    for (auto& r : panes_[pane_].rows) {
        if (r.group && &r != &panes_[pane_].rows.front()) y += pt(14);
        r.rect = RectF{x, y, w, pt(kRowH)};
        float cw = r.kind == RowKind::Switch ? pt(32) : r.kind == RowKind::Slider ? pt(200) : r.kind == RowKind::Segmented ? pt(80) * r.options.size()
                 : r.kind == RowKind::Button ? pt(0) : pt(0);
        float ch = r.kind == RowKind::Switch ? pt(19) : r.kind == RowKind::Segmented ? pt(24) : pt(20);
        r.control = RectF{r.rect.right() - pt(14) - cw, r.rect.cy() - ch / 2, cw, ch};
        y += pt(kRowH);
    }
}

bool SettingsWindow::switchValue(const Row& r) const {
    if (r.path == "autostart") return autostartGet && autostartGet();
    const auto& t = env_.cfg->theme();
    if (r.path == "theme.dock.magnification") return t.dock.magnification;
    if (r.path == "motion.dock.autohide.enabled") return env_.cfg->motion().dock.autohide;
    if (r.path == "theme.dock.showDots") return t.dock.showDots;
    if (r.path == "theme.dock.reserveSpace") return t.dock.reserveSpace;
    if (r.path == "theme.menuBar.allMonitors") return t.menuBar.allMonitors;
    return false;
}

float SettingsWindow::sliderValue(const Row& r) const {
    const auto& t = env_.cfg->theme();
    if (r.path == "theme.dock.iconSize") return t.dock.iconSize;
    if (r.path == "theme.dock.magnifiedSize") return t.dock.magnifiedSize;
    return r.minV;
}

std::string SettingsWindow::segmentValue(const Row& r) const {
    const auto& t = env_.cfg->theme();
    if (r.path == "theme.dock.iconStyle")
        return t.dock.iconStyle == IconStyle::Plate ? "plate" : t.dock.iconStyle == IconStyle::Original ? "original" : "auto";
    if (r.path == "theme.menuBar.background") return t.menuBar.glassBackground ? "glass" : "transparent";
    if (r.path == "theme.menu.shortcutStyle") return t.menu.macShortcuts ? "mac" : "windows";
    if (r.path == "theme.appearance") return t.appearance;
    return "";
}

void SettingsWindow::ensureFormats() {
    if (text_) return;
    auto* dw = env_.dev->dwrite.Get();
    const auto& fam = env_.cfg->theme().fontFamilies;
    text_ = makeTextFormat(dw, fam, pt(13));
    title_ = makeTextFormat(dw, fam, pt(15), DWRITE_FONT_WEIGHT_BOLD);
    small_ = makeTextFormat(dw, fam, pt(12));
    center_ = makeTextFormat(dw, fam, pt(12), DWRITE_FONT_WEIGHT_MEDIUM);
    glyph_ = makeTextFormat(dw, {L"Segoe Fluent Icons", L"Segoe MDL2 Assets"}, pt(11));
    for (auto* f : {glyph_.Get(), center_.Get()})
        if (f) f->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    if (small_) small_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_TRAILING);
}

void SettingsWindow::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float a) {
    // Окно: сплошной фон, скругление 26 pt, мягкая тень (стекло с непрозрачным тинтом — тот же шейдер)
    GlassStyle s = env_.cfg->controlGlass();
    s.tint = env_.cfg->palette().windowBackground;
    s.tint.a = 1;
    s.refraction = 0;
    s.rim = 0.06f;
    s.specular = 0.05f;
    s.shadowRadius = 34;
    s.shadowOpacity = env_.cfg->isDark() ? 0.45f : 0.22f;
    s.shadowOffsetY = 10;
    glassShape(rtv, w, h, bg, s, RectF{0, 0, width_, height_}, pt(kRadius), a, 0);
}

void SettingsWindow::drawContent(ID2D1DeviceContext* d2d, float a) {
    if (panes_.empty()) return;
    ensureFormats();
    const Palette& pal = env_.cfg->palette();
    auto col = [&](Color c, float mul = 1) {
        c.a *= a * mul;
        brush_->SetColor(toD2D(c));
        return brush_.Get();
    };
    // Боковая панель — «плавающее стекло» над фоном окна
    d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(sidebar_), pt(kSidebarRadius), pt(kSidebarRadius)), col(pal.sidebar));
    d2d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(sidebar_), pt(kSidebarRadius), pt(kSidebarRadius)), col(Color{1, 1, 1, 0.07f}), 1);
    // Светофор
    const Color lights[3] = {{1.0f, 0.37f, 0.34f, 1}, {1.0f, 0.74f, 0.18f, 1}, {0.16f, 0.78f, 0.25f, 1}};
    for (int i = 0; i < 3; ++i) {
        float cx = sidebar_.x + pt(16) + i * pt(kTraffic + kTrafficGap) + pt(kTraffic) / 2, cy = sidebar_.y + pt(18);
        d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), pt(kTraffic) / 2, pt(kTraffic) / 2), col(lights[i]));
    }
    // Разделы
    float y = sidebar_.y + pt(44);
    for (size_t i = 0; i < panes_.size(); ++i) {
        RectF item{sidebar_.x + pt(8), y, sidebar_.w - pt(16), pt(30)};
        bool sel = (int)i == pane_;
        if (sel) d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(item), pt(8), pt(8)), col(pal.accent));
        // Цветной квадратик-значок, как в «Системных настройках»
        RectF ic{item.x + pt(8), item.cy() - pt(10), pt(20), pt(20)};
        d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(ic), pt(5), pt(5)), col(panes_[i].tint));
        brush_->SetColor(D2D1::ColorF(1, 1, 1, a));
        d2d->DrawTextW(panes_[i].glyph, 1, glyph_.Get(), toD2D(ic), brush_.Get());
        d2d->DrawTextW(panes_[i].title.c_str(), (UINT32)panes_[i].title.size(), text_.Get(),
                       D2D1::RectF(ic.right() + pt(9), item.y, item.right() - pt(4), item.bottom()), col(sel ? pal.accentText : pal.menuText));
        y += pt(32);
    }
    // Заголовок раздела
    const Pane& p = panes_[pane_];
    float cx = sidebar_.right() + pt(20);
    d2d->DrawTextW(p.title.c_str(), (UINT32)p.title.size(), title_.Get(), D2D1::RectF(cx, pt(12), width_ - pt(20), pt(44)), col(pal.menuText));
    // Группы строк
    for (size_t i = 0; i < p.rows.size(); ++i) {
        const Row& r = p.rows[i];
        bool first = i == 0 || r.group, last = i + 1 == p.rows.size() || p.rows[i + 1].group;
        float rad = pt(kGroupRadius);
        D2D1_RECT_F rr = toD2D(r.rect);
        // Скругляем только края группы
        if (first && last) d2d->FillRoundedRectangle(D2D1::RoundedRect(rr, rad, rad), col(pal.group));
        else {
            d2d->FillRoundedRectangle(D2D1::RoundedRect(rr, first || last ? rad : 0, first || last ? rad : 0), col(pal.group));
            if (first) d2d->FillRectangle(D2D1::RectF(rr.left, rr.bottom - rad, rr.right, rr.bottom), col(pal.group));
            if (last) d2d->FillRectangle(D2D1::RectF(rr.left, rr.top, rr.right, rr.top + rad), col(pal.group));
            if (!first && !last) d2d->FillRectangle(rr, col(pal.group));
        }
        if (!first) d2d->FillRectangle(D2D1::RectF(rr.left + pt(14), rr.top, rr.right - pt(14), rr.top + 1), col(pal.menuSeparator));
        D2D1_COLOR_F labelColor = r.kind == RowKind::Button ? toD2D(pal.accent) : toD2D(pal.menuText);
        labelColor.a *= a;
        brush_->SetColor(labelColor);
        d2d->DrawTextW(r.label.c_str(), (UINT32)r.label.size(), text_.Get(), D2D1::RectF(rr.left + pt(14), rr.top, r.control.x - pt(10), rr.bottom),
                       brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
        const RectF& c = r.control;
        switch (r.kind) {
        case RowKind::Switch: {
            bool on = switchValue(r);
            d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(c), c.h / 2, c.h / 2), col(on ? pal.accent : pal.control));
            float k = c.h - pt(4);
            float kx = on ? c.right() - pt(2) - k : c.x + pt(2);
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx + k / 2, c.cy()), k / 2, k / 2), col(Color{1, 1, 1, 1}));
            break;
        }
        case RowKind::Slider: {
            float v = (int)i == dragRow_ ? dragValue_ : sliderValue(r);
            float t = std::clamp((v - r.minV) / std::max(1.0f, r.maxV - r.minV), 0.0f, 1.0f);
            float th = pt(4);
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.x, c.cy() - th / 2, c.right(), c.cy() + th / 2), th / 2, th / 2), col(pal.control));
            float kx = c.x + c.w * t;
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.x, c.cy() - th / 2, kx, c.cy() + th / 2), th / 2, th / 2), col(pal.accent));
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, c.cy()), pt(9), pt(9)), col(Color{0, 0, 0, 0.18f}));
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(kx, c.cy()), pt(8), pt(8)), col(Color{1, 1, 1, 1}));
            break;
        }
        case RowKind::Segmented: {
            d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(c), c.h / 2, c.h / 2), col(pal.control, 0.6f));
            std::string cur = segmentValue(r);
            float sw = c.w / std::max<size_t>(1, r.options.size());
            for (size_t k = 0; k < r.options.size(); ++k) {
                RectF s{c.x + sw * k, c.y, sw, c.h};
                if (r.options[k].first == cur) {
                    RectF inner{s.x + pt(2), s.y + pt(2), s.w - pt(4), s.h - pt(4)};
                    d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(inner), inner.h / 2, inner.h / 2),
                                              col(env_.cfg->isDark() ? Color{0.45f, 0.45f, 0.48f, 1} : Color{1, 1, 1, 1}));
                }
                const auto& lbl = r.options[k].second;
                d2d->DrawTextW(lbl.c_str(), (UINT32)lbl.size(), center_.Get(), toD2D(s), col(pal.menuText));
            }
            break;
        }
        case RowKind::Info:
            d2d->DrawTextW(r.info.c_str(), (UINT32)r.info.size(), small_.Get(), D2D1::RectF(rr.left + pt(180), rr.top, rr.right - pt(14), rr.bottom),
                           col(pal.menuSecondary), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            break;
        case RowKind::Button:
            break;
        }
    }
}

std::vector<RECT> SettingsWindow::hitRects() { return {RECT{0, 0, (LONG)std::ceil(width_), (LONG)std::ceil(height_)}}; }

void SettingsWindow::onMouse(UINT msg, POINT p) {
    if (panes_.empty()) return;
    auto& rows = panes_[pane_].rows;
    const float fx = (float)p.x, fy = (float)p.y;
    switch (msg) {
    case WM_KEYDOWN:
        if (p.x == VK_ESCAPE) hide(false);
        return;
    case WM_LBUTTONDOWN: {
        // Светофор
        for (int i = 0; i < 3; ++i) {
            float cx = sidebar_.x + pt(16) + i * pt(kTraffic + kTrafficGap) + pt(kTraffic) / 2, cy = sidebar_.y + pt(18);
            if (std::hypot(fx - cx, fy - cy) <= pt(kTraffic)) {
                if (i == 0) hide(false);
                else if (i == 1) ShowWindow(inputWindow(), SW_MINIMIZE);
                return;
            }
        }
        // Разделы
        float y = sidebar_.y + pt(44);
        for (size_t i = 0; i < panes_.size(); ++i) {
            if (sidebar_.contains(fx, fy) && fy >= y && fy < y + pt(32)) {
                pane_ = (int)i;
                layoutPane();
                invalidate();
                return;
            }
            y += pt(32);
        }
        // Строки
        for (size_t i = 0; i < rows.size(); ++i) {
            Row& r = rows[i];
            if (!r.rect.contains(fx, fy)) continue;
            if (r.kind == RowKind::Slider && fx >= r.control.x - pt(10)) {
                dragRow_ = (int)i;
                dragValue_ = r.minV + std::clamp((fx - r.control.x) / r.control.w, 0.0f, 1.0f) * (r.maxV - r.minV);
                invalidate();
            }
            return;
        }
        // Перетаскивание окна за пустое место (как за заголовок)
        movingWindow_ = true;
        GetCursorPos(&moveStart_);
        return;
    }
    case WM_MOUSEMOVE:
        if (dragRow_ >= 0) {
            Row& r = rows[dragRow_];
            dragValue_ = r.minV + std::clamp((fx - r.control.x) / r.control.w, 0.0f, 1.0f) * (r.maxV - r.minV);
            invalidate();
        } else if (movingWindow_) {
            POINT now;
            GetCursorPos(&now);
            moveBy(now.x - moveStart_.x, now.y - moveStart_.y);
            moveStart_ = now;
        }
        return;
    case WM_LBUTTONUP: {
        if (movingWindow_) {
            movingWindow_ = false;
            return;
        }
        if (dragRow_ >= 0) {
            Row& r = rows[dragRow_];
            if (onChange) onChange(r.path, Json((double)std::round(dragValue_)));
            dragRow_ = -1;
            invalidate();
            return;
        }
        for (auto& r : rows) {
            if (!r.rect.contains(fx, fy)) continue;
            if (r.kind == RowKind::Switch) {
                bool v = !switchValue(r);
                if (r.path == "autostart") {
                    if (autostartSet) autostartSet(v);
                } else if (onChange) {
                    onChange(r.path, Json(v));
                }
            } else if (r.kind == RowKind::Segmented && r.control.contains(fx, fy)) {
                size_t k = (size_t)((fx - r.control.x) / (r.control.w / r.options.size()));
                if (k < r.options.size() && onChange) onChange(r.path, Json(r.options[k].first));
            } else if (r.kind == RowKind::Button && r.action) {
                r.action();
            }
            invalidate();
            return;
        }
        return;
    }
    }
}

} // namespace tahoe
