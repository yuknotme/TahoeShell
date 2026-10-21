#include "ui/SettingsWindow.h"
#include "design/Design.h"
#include "render/Draw2D.h"

namespace tahoe {

namespace {

std::wstring lower(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}

Color withA(Color c, float k) {
    c.a *= k;
    return c;
}

Color mix(Color a, Color b, float t) {
    return Color{a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}

// Строка с базовой линией в точке (x, baseline) — как подписи Пункта управления
void drawAtBaseline(ID2D1DeviceContext* d2d, const Font& f, const std::wstring& s, float x, float baseline, float maxW, ID2D1Brush* b) {
    if (s.empty()) return;
    auto lay = design().layout(f, s, std::max(1.0f, maxW), f.lineHeight * 2);
    if (!lay) return;
    DWRITE_LINE_METRICS lm{};
    UINT32 n = 0;
    lay->GetLineMetrics(&lm, 1, &n);
    DWRITE_TEXT_METRICS tm{};
    lay->GetMetrics(&tm);
    d2d->DrawTextLayout(D2D1::Point2F(x, baseline - (tm.top + lm.baseline)), lay.Get(), b);
}

// Модули Пункта управления в порядке Tahoe — тот же список, что theme.controlCenter.modules по умолчанию
struct CcModule {
    const char* id;
    const wchar_t* title;
    const char* icon;
    Color tint;
};
const CcModule kCcModules[] = {
    {"wifi", L"Wi-Fi", "wifi", {0.0f, 0.48f, 1.0f, 1}},
    {"nowPlaying", L"Сейчас играет", "play.fill", {1.0f, 0.18f, 0.33f, 1}},
    {"bluetooth", L"Bluetooth", "bluetooth", {0.0f, 0.48f, 1.0f, 1}},
    {"appearance", L"Тема", "circle.lefthalf.filled", {0.12f, 0.12f, 0.13f, 1}},
    {"overview", L"Все окна", "rectangle.3.group", {0.38f, 0.33f, 0.96f, 1}},
    {"project", L"Повтор экрана", "rectangle.on.rectangle", {0.0f, 0.75f, 0.91f, 1}},
    {"calculator", L"Калькулятор", "plus.forwardslash.minus", {1.0f, 0.55f, 0.16f, 1}},
    {"screenshot", L"Снимок экрана", "camera.viewfinder", {0.56f, 0.56f, 0.58f, 1}},
    {"focus", L"Фокусирование", "moon.fill", {0.38f, 0.33f, 0.96f, 1}},
    {"display", L"Дисплей", "sun.max.fill", {0.0f, 0.48f, 1.0f, 1}},
    {"sound", L"Звук", "speaker.wave.2.fill", {1.0f, 0.18f, 0.33f, 1}},
};

} // namespace

// ───────────────────────────── разделы ─────────────────────────────

void SettingsWindow::buildPanes() {
    Config* cfg = env_.cfg;
    panes_.clear();
    using Options = std::vector<std::pair<std::string, std::wstring>>;
    auto sw = [](std::wstring label, std::string path, std::function<bool()> get, Json on = Json(true), Json off = Json(false)) {
        Row r;
        r.kind = RowKind::Switch;
        r.label = std::move(label);
        r.path = std::move(path);
        r.on = std::move(get);
        r.onValue = std::move(on);
        r.offValue = std::move(off);
        return r;
    };
    auto sl = [](std::wstring label, std::string path, float mn, float mx, std::function<float()> get) {
        Row r;
        r.kind = RowKind::Slider;
        r.label = std::move(label);
        r.path = std::move(path);
        r.minV = mn;
        r.maxV = mx;
        r.number = std::move(get);
        return r;
    };
    auto pick = [](RowKind kind, std::wstring label, std::string path, Options opts, std::function<std::string()> get) {
        Row r;
        r.kind = kind;
        r.label = std::move(label);
        r.path = std::move(path);
        r.options = std::move(opts);
        r.choice = std::move(get);
        return r;
    };
    auto btn = [](std::wstring label, std::wstring caption, std::function<void()> act) {
        Row r;
        r.kind = RowKind::Button;
        r.label = std::move(label);
        r.value = std::move(caption);
        r.action = std::move(act);
        return r;
    };
    auto info = [](std::wstring label, std::wstring value) {
        Row r;
        r.kind = RowKind::Info;
        r.label = std::move(label);
        r.value = std::move(value);
        return r;
    };
    auto text = [](std::wstring t) {
        Row r;
        r.kind = RowKind::Text;
        r.value = std::move(t);
        return r;
    };
    auto group = [](Row r, std::wstring section = L"") {
        r.group = true;
        r.section = std::move(section);
        return r;
    };
    const Theme& t0 = cfg->theme();

    // Рабочий стол и Dock — порядок и подписи как в macOS («Рабочий стол и Dock» → Dock)
    panes_.push_back({PaneId::Dock, L"Рабочий стол и Dock", "menubar.dock.rectangle", Color{0.12f, 0.12f, 0.13f, 1}, false,
                      {group(sl(L"Размер", "theme.dock.iconSize", t0.dock.minIconSize, t0.dock.maxIconSize,
                                [cfg] { return cfg->theme().dock.iconSize; }),
                             L"Dock"),
                       sw(L"Увеличение", "theme.dock.magnification", [cfg] { return cfg->theme().dock.magnification; }),
                       sl(L"Увеличенный размер", "theme.dock.magnifiedSize", 40, 128, [cfg] { return cfg->theme().dock.magnifiedSize; }),
                       pick(RowKind::Popup, L"Убирать в Dock с эффектом", "motion.dock.genie.enabled",
                            {{"true", L"Джинн"}, {"false", L"Масштаб"}},
                            [cfg] { return std::string(cfg->motion().dock.genie.enabled ? "true" : "false"); }),
                       sw(L"Убирать окно в Dock в значок программы", "theme.dock.minimizeInto",
                          [cfg] { return cfg->theme().dock.minimizeIntoAppIcon; }, Json("appIcon"), Json("dock")),
                       sw(L"Автоматически показывать или скрывать Dock", "motion.dock.autohide.enabled",
                          [cfg] { return cfg->motion().dock.autohide; }),
                       sw(L"Анимировать открывающиеся программы", "motion.dock.launchBounce.enabled",
                          [cfg] { return cfg->motion().dock.launchBounce; }),
                       sw(L"Показывать индикаторы открытых программ", "theme.dock.showDots", [cfg] { return cfg->theme().dock.showDots; }),
                       group(sw(L"Развёрнутые окна не заходят под Dock", "theme.dock.reserveSpace",
                                [cfg] { return cfg->theme().dock.reserveSpace; }),
                             L"Окна"),
                       pick(RowKind::Popup, L"Значки программ Windows", "theme.dock.iconStyle",
                            {{"auto", L"Авто"}, {"plate", L"На подложке"}, {"original", L"Как есть"}}, [cfg] {
                                IconStyle s = cfg->theme().dock.iconStyle;
                                return std::string(s == IconStyle::Plate ? "plate" : s == IconStyle::Original ? "original" : "auto");
                            })}});

    panes_.push_back({PaneId::MenuBar, L"Строка меню", "menubar.rectangle", Color{0.0f, 0.48f, 1.0f, 1}, false,
                      {sw(L"Показывать фон строки меню", "theme.menuBar.background", [cfg] { return cfg->theme().menuBar.glassBackground; },
                          Json("glass"), Json("transparent")),
                       sw(L"Строка меню на всех мониторах", "theme.menuBar.allMonitors", [cfg] { return cfg->theme().menuBar.allMonitors; }),
                       group(pick(RowKind::Popup, L"Сочетания клавиш в меню", "theme.menu.shortcutStyle",
                                  {{"mac", L"Как в Mac (⌘)"}, {"windows", L"Как в Windows (Ctrl)"}},
                                  [cfg] { return std::string(cfg->theme().menu.macShortcuts ? "mac" : "windows"); }),
                             L"Меню"),
                       group(text(L"Значки программ из области уведомлений Windows. Включённые ниже видны справа в строке "
                                  L"меню, остальные — в полосе под стрелкой рядом с ними. Ctrl+клик по значку тоже "
                                  L"переносит его: из полосы — в строку меню, из строки меню — в полосу."),
                             L"Значки программ"),
                       pick(RowKind::Popup, L"Значки в строке меню", "theme.menuBar.trayIcons", {{"monochrome", L"Одноцветные"}, {"color", L"Цветные"}},
                            [cfg] { return std::string(cfg->theme().menuBar.trayMonochrome ? "monochrome" : "color"); }),
                       pick(RowKind::Popup, L"Значки в полосе под стрелкой", "theme.trayPopup.icons",
                            {{"menuBar", L"Как в строке меню"}, {"monochrome", L"Одноцветные"}, {"color", L"Цветные"}}, [cfg] {
                                const auto m = cfg->theme().trayPopup.icons;
                                return std::string(m == TrayPopupTheme::Icons::Monochrome ? "monochrome"
                                                   : m == TrayPopupTheme::Icons::Color    ? "color"
                                                                                          : "menuBar");
                            })}});
    appendTrayRows(panes_.back().rows);

    // Пункт управления: какие модули показывать (как «Изменить настройки» в Tahoe — здесь списком)
    Pane cc{PaneId::ControlCenter, L"Пункт управления", "switch.2", Color{0.56f, 0.56f, 0.58f, 1}, false, {}};
    cc.rows.push_back(text(L"Выберите, какие пункты показывать в Пункте управления. Они раскладываются по сетке "
                           L"слева направо, сверху вниз — в этом порядке."));
    for (const CcModule& m : kCcModules) {
        Row r;
        r.kind = RowKind::Check;
        r.label = m.title;
        r.icon = m.icon;
        r.iconTint = m.tint;
        const std::string id = m.id;
        r.on = [cfg, id] {
            const auto& list = cfg->theme().controlCenter.modules;
            return std::find(list.begin(), list.end(), id) != list.end();
        };
        r.toggle = [this, cfg, id](bool on) {
            // Новый список — в порядке Tahoe; модули, которых мы не знаем, сохраняются в конце
            std::vector<std::string> cur = cfg->theme().controlCenter.modules;
            std::vector<std::string> out;
            for (const CcModule& k : kCcModules) {
                const bool was = std::find(cur.begin(), cur.end(), k.id) != cur.end();
                if (k.id == id ? on : was) out.push_back(k.id);
            }
            for (const std::string& s : cur)
                if (std::none_of(std::begin(kCcModules), std::end(kCcModules), [&](const CcModule& k) { return s == k.id; }))
                    out.push_back(s);
            Json arr = Json::array();
            for (const std::string& s : out) arr.push(Json(s));
            if (onChange) onChange("theme.controlCenter.modules", std::move(arr));
        };
        if (cc.rows.size() == 1) r = group(std::move(r), L"Пункты");
        cc.rows.push_back(std::move(r));
    }
    cc.rows.push_back(group(btn(L"Стандартный набор пунктов", L"Вернуть", [this] {
        Json arr = Json::array();
        for (const CcModule& k : kCcModules) arr.push(Json(k.id));
        if (onChange) onChange("theme.controlCenter.modules", std::move(arr));
    })));
    panes_.push_back(std::move(cc));

    const std::wstring font = pickFontFamily(env_.dev->dwrite.Get(), t0.typography.textFamilies);
    Pane look{PaneId::Appearance, L"Оформление", "circle.lefthalf.filled", Color{0.12f, 0.12f, 0.13f, 1}, true,
              {pick(RowKind::Segmented, L"Оформление", "theme.appearance", {{"auto", L"Авто"}, {"light", L"Светлое"}, {"dark", L"Тёмное"}},
                    [cfg] { return cfg->theme().appearance; }),
               // Множитель к масштабу Windows; «Как на Mac» — 1 pt на пиксель (Mac на том же мониторе рисует так же)
               pick(RowKind::Popup, L"Размер интерфейса", "theme.uiScale",
                    {{"1", L"Как на Mac"}, {"1.1", L"110 %"}, {"1.25", L"125 %"}, {"1.5", L"150 %"}}, [cfg] {
                        char buf[16];
                        snprintf(buf, sizeof(buf), "%g", std::round(cfg->theme().uiScale * 100) / 100);
                        return std::string(buf);
                    }),
               group(info(L"Шрифт интерфейса", font), L"Текст")}};
    if (font.rfind(L"SF Pro", 0) != 0)
        look.rows.push_back(text(L"Шрифт SF Pro не установлен — текст рисуется шрифтом Windows. Для точного вида macOS "
                                 L"установите SF Pro с developer.apple.com/fonts."));
    panes_.push_back(std::move(look));

    panes_.push_back({PaneId::General, L"Основные", "gearshape", Color{0.56f, 0.56f, 0.58f, 1}, false,
                      {sw(L"Запускать при входе в систему", "autostart", [this] { return autostartGet && autostartGet(); }),
                       group(btn(L"Файлы настроек", L"Открыть папку", [this] { if (onOpenConfigFolder) onOpenConfigFolder(); })),
                       group(btn(L"Выйти из TahoeShell и вернуть панель задач Windows", L"Выйти", [this] { if (onQuit) onQuit(); }))}});

    panes_.push_back({PaneId::About, L"О TahoeShell", "info.circle", Color{0.56f, 0.56f, 0.58f, 1}, true,
                      {info(L"Версия", L"0.5"), info(L"Внешний вид", L"macOS Tahoe 26"), info(L"Папка настроек", cfg->dir())}});
}

std::vector<int> SettingsWindow::visiblePanes() const {
    std::vector<int> out;
    const std::wstring q = lower(query_);
    for (int i = 0; i < (int)panes_.size(); ++i) {
        const Pane& p = panes_[i];
        bool hit = q.empty() || lower(p.title).find(q) != std::wstring::npos;
        for (const Row& r : p.rows) {
            if (hit) break;
            hit = lower(r.label).find(q) != std::wstring::npos || lower(r.section).find(q) != std::wstring::npos ||
                  lower(r.value).find(q) != std::wstring::npos;
            for (const auto& o : r.options) hit = hit || lower(o.second).find(q) != std::wstring::npos;
        }
        if (hit) out.push_back(i);
    }
    return out;
}

// ───────────────────────────── открытие и навигация ─────────────────────────────

void SettingsWindow::openCentered(const MonitorInfo& monitor, PaneId pane) {
    auto indexOf = [&](PaneId id) {
        for (int i = 0; i < (int)panes_.size(); ++i)
            if (panes_[i].id == id) return i;
        return 0;
    };
    if (isOpen()) {
        if (indexOf(pane) != pane_) selectPane(indexOf(pane));
        SetForegroundWindow(inputWindow());
        return;
    }
    buildPanes();
    pane_ = indexOf(pane);
    back_.clear();
    forward_.clear();
    query_.clear();
    searchFocused_ = false;
    scroll_ = 0;
    zoomed_ = false;
    const auto& S = env_.cfg->theme().settings;
    const float s = env_.cfg->scaleFor(monitor.scale);
    const int margin = (int)std::round(S.zoomMargin * s);
    int w = (int)std::ceil(S.width * s);
    int h = std::min((int)std::ceil(S.height * s), (int)(monitor.work.bottom - monitor.work.top) - margin * 2);
    int cx = (monitor.work.left + monitor.work.right) / 2, cy = (monitor.work.top + monitor.work.bottom) / 2;
    RECT content{cx - w / 2, cy - h / 2, cx - w / 2 + w, cy - h / 2 + h};
    show(content, monitor, nullptr);
    width_ = (float)w;
    height_ = (float)h;
    layout();
    updateHitRegion();
    invalidate();
}

void SettingsWindow::selectPane(int index, bool remember) {
    if (index < 0 || index >= (int)panes_.size() || index == pane_) return;
    if (remember) {
        back_.push_back(pane_);
        forward_.clear();
    }
    pane_ = index;
    scroll_ = 0;
    dragRow_ = pressRow_ = -1;
    layout();
    invalidate();
}

void SettingsWindow::goBack() {
    if (back_.empty()) return;
    forward_.push_back(pane_);
    pane_ = back_.back();
    back_.pop_back();
    scroll_ = 0;
    layout();
    invalidate();
}

void SettingsWindow::goForward() {
    if (forward_.empty()) return;
    back_.push_back(pane_);
    pane_ = forward_.back();
    forward_.pop_back();
    scroll_ = 0;
    layout();
    invalidate();
}

void SettingsWindow::setQuery(std::wstring q) {
    query_ = std::move(q);
    caretT_ = 0;
    caretOn_ = true;
    // Раздел, которого нет в результатах, сменяется первым найденным (как поиск в «Системных настройках»)
    const std::vector<int> vis = visiblePanes();
    if (!vis.empty() && std::find(vis.begin(), vis.end(), pane_) == vis.end()) selectPane(vis.front());
    layout();
    invalidate();
}

int SettingsWindow::testSearch(const std::wstring& query) {
    setQuery(query);
    return (int)visiblePanes().size();
}

void SettingsWindow::testSelectPane(int pane) { selectPane(pane); }

bool SettingsWindow::testOpenPopup(const std::wstring& label) {
    if (panes_.empty()) return false;
    layout();
    for (Row& r : panes_[pane_].rows)
        if (r.kind == RowKind::Popup && r.label == label) {
            openPopup(r);
            return true;
        }
    return false;
}

void SettingsWindow::toggleZoom() {
    // Как зелёная кнопка в macOS: окно вырастает по высоте до размера содержимого (не больше экрана) и обратно
    const auto& S = env_.cfg->theme().settings;
    const RECT cur = contentRect();
    const int m = (int)std::round(pt(S.zoomMargin));
    RECT next = cur;
    if (!zoomed_) {
        unzoomed_ = cur;
        const int maxH = (int)(monitor_.work.bottom - monitor_.work.top) - 2 * m;
        const int h = std::min((int)std::ceil(std::max(contentH_, height_)), maxH);
        const int top = std::clamp<int>(cur.top, monitor_.work.top + m, monitor_.work.bottom - m - h);
        next = RECT{cur.left, top, cur.right, top + h};
    } else {
        next = RECT{cur.left, cur.top, cur.left + (unzoomed_.right - unzoomed_.left), cur.top + (unzoomed_.bottom - unzoomed_.top)};
    }
    zoomed_ = !zoomed_;
    show(next, monitor_, nullptr);
    width_ = (float)(next.right - next.left);
    height_ = (float)(next.bottom - next.top);
    layout();
    invalidate();
}

// ───────────────────────────── раскладка ─────────────────────────────

void SettingsWindow::ensureFormats() {
    const auto& S = env_.cfg->theme().settings;
    // Стили HIG: Body 13 (строки, боковая панель), Headline 13 полужирный (заголовок раздела), заголовок окна 15
    body_ = design().font(TextStyle::Body, scale());
    bodyRight_ = design().font(TextStyle::Body, scale(), TextAlign::Trailing);
    bodyCenter_ = design().font(TextStyle::Body, scale(), TextAlign::Center);
    title_ = design().font(S.titleSize, scale(), DWRITE_FONT_WEIGHT_BOLD);
    section_ = design().font(TextStyle::Headline, scale());
    sidebarText_ = body_;
    const float ds = pt(S.textSize);
    if (!desc_ || descSize_ != ds) {
        desc_ = makeTextFormat(env_.dev->dwrite.Get(), env_.cfg->theme().typography.textFamilies, ds);
        if (desc_) desc_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
        descSize_ = ds;
    }
}

void SettingsWindow::layout() {
    if (panes_.empty()) return;
    ensureFormats();
    const auto& S = env_.cfg->theme().settings;
    auto P = [&](float v) { return pt(v); };
    sidebar_ = RectF{P(S.inset), P(S.inset), P(S.sidebarWidth), height_ - P(S.inset) * 2};
    search_ = RectF{sidebar_.x + P(S.searchInset), sidebar_.y + P(S.searchTop), sidebar_.w - P(S.searchInset) * 2, P(S.searchHeight)};
    nav_ = RectF{sidebar_.right() + P(S.navGap), P(S.inset), P(S.navWidth), P(S.navHeight)};

    items_.clear();
    float y = search_.bottom() + P(S.itemGap);
    for (int i : visiblePanes()) {
        if (panes_[i].newGroup && !items_.empty() && query_.empty()) y += P(S.itemGroupGap);
        items_.push_back({i, RectF{sidebar_.x + P(S.itemInset), y, sidebar_.w - P(S.itemInset) * 2, P(S.itemHeight)}});
        y += P(S.itemHeight);
    }

    const float x0 = sidebar_.right() + P(S.contentInset), x1 = width_ - P(S.contentInset);
    auto& rows = panes_[pane_].rows;
    y = P(S.contentTop);
    for (size_t i = 0; i < rows.size(); ++i) {
        Row& r = rows[i];
        r.first = i == 0 || r.group;
        r.last = i + 1 == rows.size() || rows[i + 1].group;
        if (r.first && i > 0) y += r.section.empty() ? P(S.groupGap) : P(S.sectionGap);
        else if (r.first && !r.section.empty()) y += P(S.sectionBaseline) + section_.lineHeight;
        float h = P(r.kind == RowKind::Check ? S.iconRowHeight : S.rowHeight);
        if (r.kind == RowKind::Text && desc_) {
            ComPtr<IDWriteTextLayout> lay;
            const float tw = x1 - x0 - P(S.rowInset) * 2;
            env_.dev->dwrite->CreateTextLayout(r.value.c_str(), (UINT32)r.value.size(), desc_.Get(), std::max(1.0f, tw), 10000, &lay);
            DWRITE_TEXT_METRICS tm{};
            if (lay) lay->GetMetrics(&tm);
            h = std::ceil(tm.height) + P(S.textPadV) * 2;
        }
        r.rect = RectF{x0, y, x1 - x0, h};
        const float right = r.rect.right() - P(S.rowInset);
        float cw = 0, ch = 0;
        switch (r.kind) {
        case RowKind::Switch:
            cw = P(S.switchWidth);
            ch = P(S.switchHeight);
            break;
        case RowKind::Slider:
            cw = P(S.sliderWidth);
            ch = P(S.sliderKnobH);
            break;
        case RowKind::Segmented: {
            float seg = 0;
            for (const auto& o : r.options) seg = std::max(seg, design().measure(bodyCenter_, o.second));
            cw = (seg + P(S.segmentPadH) * 2) * (float)r.options.size();
            ch = P(S.segmentHeight);
            break;
        }
        case RowKind::Popup: {
            const std::string cur = r.choice ? r.choice() : "";
            std::wstring label;
            for (const auto& o : r.options)
                if (o.first == cur) label = o.second;
            cw = design().measure(body_, label) + P(S.popupGap) + P(S.popupCircle);
            ch = P(S.popupCircle);
            break;
        }
        case RowKind::Button:
            cw = design().measure(bodyCenter_, r.value) + P(S.buttonPadH) * 2;
            ch = P(S.buttonHeight);
            break;
        default:
            break;
        }
        r.control = RectF{right - cw, r.rect.cy() - ch / 2, cw, ch};
        if (r.kind == RowKind::Check) r.control = RectF{r.rect.x + P(S.checkX), r.rect.cy() - P(S.checkSize) / 2, P(S.checkSize), P(S.checkSize)};
        y += h;
    }
    contentH_ = y + P(S.contentInset);
    scroll_ = std::clamp(scroll_, 0.0f, std::max(0.0f, contentH_ - height_));
}

// ───────────────────────────── рисование ─────────────────────────────

ID2D1SolidColorBrush* SettingsWindow::col(Color c, float a) {
    c.a *= a;
    brush_->SetColor(toD2D(c));
    return brush_.Get();
}

void SettingsWindow::fillShape(ID2D1DeviceContext* d2d, RectF r, float radius, Color c, int corners) {
    if (c.a <= 0.001f) return;
    auto geo = makeContinuousRect(env_.dev->d2dFactory.Get(), toD2D(r), radius, env_.cfg->theme().cornerExponent, corners);
    brush_->SetColor(toD2D(c));
    if (geo) d2d->FillGeometry(geo.Get(), brush_.Get());
}

void SettingsWindow::appendTrayRows(std::vector<Row>& rows) {
    if (!tray) return;
    std::vector<const TrayIcon*> list;
    for (const TrayIcon& i : tray->icons())
        if (!i.hidden && i.icon) list.push_back(&i);
    // По названию — так их ищут глазами
    auto name = [](const TrayIcon* i) { return i->appName.empty() ? i->tip : i->appName; };
    std::sort(list.begin(), list.end(), [&](const TrayIcon* a, const TrayIcon* b) {
        return CompareStringEx(LOCALE_NAME_USER_DEFAULT, NORM_IGNORECASE, name(a).c_str(), -1, name(b).c_str(), -1, nullptr, nullptr, 0) ==
               CSTR_LESS_THAN;
    });
    for (const TrayIcon* i : list) {
        Row r;
        r.kind = RowKind::Switch;
        r.label = name(i);
        r.trayUid = i->uid;
        const uint64_t uid = i->uid;
        r.on = [this, uid] {
            const TrayIcon* t = tray ? tray->find(uid) : nullptr;
            return t && isTrayPinned && isTrayPinned(*t);
        };
        r.toggle = [this, uid](bool on) {
            if (const TrayIcon* t = tray ? tray->find(uid) : nullptr; t && onTrayPin) onTrayPin(*t, on);
        };
        if (i == list.front()) {
            r.group = true;
            r.section = L"В строке меню";
        }
        rows.push_back(std::move(r));
    }
}

void SettingsWindow::trayChanged() {
    // Картинки значков, которых больше нет или которые сменились
    if (tray) {
        std::map<uint64_t, ComPtr<ID2D1Bitmap>> keep;
        for (const TrayIcon& i : tray->icons())
            if (auto it = trayBitmaps_.find(i.serial); it != trayBitmaps_.end()) keep.emplace(it->first, it->second);
        trayBitmaps_.swap(keep);
    }
    for (Pane& p : panes_) {
        if (p.id != PaneId::MenuBar) continue;
        std::vector<Row> fresh;
        appendTrayRows(fresh);
        // Тот же набор значков (например, значок просто закрепили) — строки не трогаем: переключатель доиграет анимацию
        std::vector<uint64_t> was, now;
        for (const Row& r : p.rows)
            if (r.trayUid) was.push_back(r.trayUid);
        for (const Row& r : fresh) now.push_back(r.trayUid);
        if (was == now) break;
        p.rows.erase(std::remove_if(p.rows.begin(), p.rows.end(), [](const Row& r) { return r.trayUid != 0; }), p.rows.end());
        for (Row& r : fresh) p.rows.push_back(std::move(r));
        if (isOpen()) {
            dragRow_ = pressRow_ = -1;
            layout();
        }
    }
    if (isOpen()) invalidate();
}

void SettingsWindow::drawTrayIcon(ID2D1DeviceContext* d2d, uint64_t uid, RectF r, float a) {
    const TrayIcon* icon = tray ? tray->find(uid) : nullptr;
    if (!icon) return;
    auto it = trayBitmaps_.find(icon->serial);
    if (it == trayBitmaps_.end())
        it = trayBitmaps_.emplace(icon->serial, makeTrayIconBitmap(*env_.dev, icon->icon, TrayIconStyle::Color, 0)).first;
    if (!it->second) return;
    // В родном размере значка трея — без размытия от увеличения
    const float sz = pt(env_.cfg->theme().menuBar.trayIconSize);
    d2d->DrawBitmap(it->second.Get(), D2D1::RectF(r.cx() - sz / 2, r.cy() - sz / 2, r.cx() + sz / 2, r.cy() + sz / 2), a,
                    D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
}

void SettingsWindow::drawRowIcon(ID2D1DeviceContext* d2d, const std::string& icon, Color tint, RectF r, float a) {
    // Цветной сквиркл с белым символом — как значки разделов «Системных настроек»
    if (!squircle_) squircle_ = makeSquircle(env_.dev->d2dFactory.Get(), 1.0f);
    D2D1_MATRIX_3X2_F base;
    d2d->GetTransform(&base);
    d2d->SetTransform(D2D1::Matrix3x2F::Scale(r.w, r.h) * D2D1::Matrix3x2F::Translation(r.x, r.y) * base);
    if (squircle_) d2d->FillGeometry(squircle_.Get(), col(tint, a));
    d2d->SetTransform(base);
    ID2D1SolidColorBrush* white = col(Color{1, 1, 1, 1}, a);
    if (icon == "bluetooth") drawBluetoothRune(d2d, env_.dev->d2dFactory.Get(), white, r.cx(), r.cy(), r.h * 0.62f);
    else design().drawSymbol(d2d, icon, D2D1::Point2F(r.cx(), r.cy()), r.h * 0.52f, white, DWRITE_FONT_WEIGHT_MEDIUM);
}

void SettingsWindow::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float a) {
    // Окно: сплошной фон, «непрерывные» углы, мягкая тень (стекло с непрозрачным тинтом — тот же шейдер)
    GlassStyle s = env_.cfg->controlGlass();
    s.tint = env_.cfg->palette().windowBackground;
    s.tint.a = 1;
    s.refraction = 0;
    s.rim = 0.06f;
    s.specular = 0.05f;
    s.shadowRadius = 34;
    s.shadowOpacity = env_.cfg->isDark() ? 0.45f : 0.22f;
    s.shadowOffsetY = 10;
    glassShape(rtv, w, h, bg, s, RectF{0, 0, width_, height_}, pt(env_.cfg->theme().settings.radius), a, 0);
}

void SettingsWindow::drawContent(ID2D1DeviceContext* d2d, float a) {
    if (panes_.empty()) return;
    layout();
    const auto& S = env_.cfg->theme().settings;
    const Palette& pal = env_.cfg->palette();
    // Строки раздела — с прокруткой, уходят под шапку
    D2D1_MATRIX_3X2_F base;
    d2d->GetTransform(&base);
    d2d->PushAxisAlignedClip(D2D1::RectF(sidebar_.right(), 0, width_, height_), D2D1_ANTIALIAS_MODE_ALIASED);
    d2d->SetTransform(D2D1::Matrix3x2F::Translation(0, -scroll_) * base);
    drawRows(d2d, a);
    d2d->SetTransform(base);
    if (scroll_ > 0.5f) {
        // «Край прокрутки» Tahoe: под шапкой содержимое плавно растворяется в фоне окна
        const float y1 = pt(S.contentTop) + pt(6);
        D2D1_GRADIENT_STOP stops[3] = {{0, toD2D(withA(pal.windowBackground, a))},
                                       {nav_.bottom() / y1, toD2D(withA(pal.windowBackground, a))},
                                       {1, toD2D(withA(pal.windowBackground, 0))}};
        ComPtr<ID2D1GradientStopCollection> coll;
        ComPtr<ID2D1LinearGradientBrush> grad;
        if (SUCCEEDED(d2d->CreateGradientStopCollection(stops, 3, &coll)) &&
            SUCCEEDED(d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(0, y1)), coll.Get(), &grad)))
            d2d->FillRectangle(D2D1::RectF(sidebar_.right(), 0, width_, y1), grad.Get());
    }
    d2d->PopAxisAlignedClip();
    drawHeader(d2d, a);
    drawSidebar(d2d, a);
}

void SettingsWindow::drawSidebar(ID2D1DeviceContext* d2d, float a) {
    const auto& S = env_.cfg->theme().settings;
    const Palette& pal = env_.cfg->palette();
    const bool dark = env_.cfg->isDark();
    auto P = [&](float v) { return pt(v); };
    const float rad = P(S.sidebarRadius);
    // «Плавающая» панель: мягкая тень, заливка и светлая кромка
    for (int k = 4; k >= 1; --k) {
        const float e = P(0.8f * k);
        fillShape(d2d, RectF{sidebar_.x - e, sidebar_.y - e * 0.5f, sidebar_.w + e * 2, sidebar_.h + e * 2}, rad + e,
                  Color{0, 0, 0, (dark ? 0.05f : 0.012f) * a});
    }
    fillShape(d2d, sidebar_, rad, withA(pal.sidebar, a));
    if (auto edge = makeContinuousRect(env_.dev->d2dFactory.Get(), toD2D(sidebar_), rad, env_.cfg->theme().cornerExponent))
        d2d->DrawGeometry(edge.Get(), col(dark ? Color{1, 1, 1, 0.07f} : Color{1, 1, 1, 0.9f}, a), std::max(1.0f, P(0.75f)));

    // Светофор: серый, пока окно не в фокусе; значки × − ⤢ — при наведении на любую из кнопок
    const Color lights[3] = {S.trafficRed, S.trafficYellow, S.trafficGreen};
    const float d = P(S.traffic);
    for (int i = 0; i < 3; ++i) {
        const float cx = sidebar_.x + P(S.trafficInset) + i * P(S.trafficPitch), cy = sidebar_.y + P(S.trafficInset);
        Color c = active_ || trafficHover_ ? lights[i] : pal.trafficInactive;
        if (trafficPress_ == i) c = mix(c, Color{0, 0, 0, 1}, 0.18f);
        d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), d / 2, d / 2), col(c, a));
        d2d->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), d / 2 - P(0.25f), d / 2 - P(0.25f)), col(Color{0, 0, 0, 0.10f}, a),
                         std::max(1.0f, P(0.5f)));
        if (!trafficHover_) continue;
        ID2D1SolidColorBrush* g = col(Color{0, 0, 0, 0.55f}, a);
        const float k = d * 0.22f, sw = std::max(1.0f, P(1.1f));
        if (i == 0) {
            d2d->DrawLine(D2D1::Point2F(cx - k, cy - k), D2D1::Point2F(cx + k, cy + k), g, sw);
            d2d->DrawLine(D2D1::Point2F(cx - k, cy + k), D2D1::Point2F(cx + k, cy - k), g, sw);
        } else if (i == 1) {
            d2d->DrawLine(D2D1::Point2F(cx - k * 1.2f, cy), D2D1::Point2F(cx + k * 1.2f, cy), g, sw);
        } else {
            // Два треугольника в углы — «развернуть»
            const float q = d * 0.26f, s = d * 0.34f;
            ComPtr<ID2D1PathGeometry> geo;
            env_.dev->d2dFactory->CreatePathGeometry(&geo);
            ComPtr<ID2D1GeometrySink> sink;
            if (geo && SUCCEEDED(geo->Open(&sink))) {
                const D2D1_POINT_2F tl[3] = {{cx - q, cy - q}, {cx - q + s, cy - q}, {cx - q, cy - q + s}};
                const D2D1_POINT_2F br[3] = {{cx + q, cy + q}, {cx + q - s, cy + q}, {cx + q, cy + q - s}};
                for (const D2D1_POINT_2F* t : std::initializer_list<const D2D1_POINT_2F*>{tl, br}) {
                    sink->BeginFigure(t[0], D2D1_FIGURE_BEGIN_FILLED);
                    sink->AddLines(t + 1, 2);
                    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                }
                sink->Close();
                d2d->FillGeometry(geo.Get(), g);
            }
        }
    }

    // Поиск
    d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(search_), search_.h / 2, search_.h / 2), col(pal.control, a));
    if (searchFocused_ && active_) {
        // Кольцо фокуса — цвет акцента снаружи поля
        const float e = P(1.5f);
        RectF f{search_.x - e, search_.y - e, search_.w + e * 2, search_.h + e * 2};
        d2d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(f), f.h / 2, f.h / 2), col(withA(pal.accent, 0.5f), a), P(3));
    }
    design().drawSymbol(d2d, "magnifyingglass", D2D1::Point2F(search_.x + P(S.searchIconX), search_.cy()), P(13), col(pal.secondaryLabel, a));
    const float tx = search_.x + P(S.searchTextX), tr = search_.right() - P(24);
    if (query_.empty()) design().drawText(d2d, body_, L"Поиск", D2D1::RectF(tx, search_.y, tr, search_.bottom()), col(pal.secondaryLabel, a));
    else design().drawText(d2d, body_, query_, D2D1::RectF(tx, search_.y, tr, search_.bottom()), col(pal.label, a));
    if (searchFocused_ && active_ && caretOn_) {
        const float x = tx + (query_.empty() ? -P(1) : std::min(design().measure(body_, query_), tr - tx)) + P(1);
        const float ch = P(15);
        d2d->FillRectangle(D2D1::RectF(x, search_.cy() - ch / 2, x + std::max(1.0f, P(1.5f)), search_.cy() + ch / 2), col(pal.accent, a));
    }
    if (!query_.empty()) {
        RectF c = searchClearRect();
        design().drawSymbol(d2d, "xmark.circle.fill", D2D1::Point2F(c.cx(), c.cy()), P(13), col(pal.tertiaryLabel, a));
    }

    // Разделы: значок-сквиркл и название; выбранный — капсула цвета акцента. Когда окно не в фокусе или ввод
    // в поле поиска — выделение «неактивное»: серая капсула и обычный текст (как в окне «Изменить настройки» Tahoe)
    const bool emphasized = active_ && !searchFocused_;
    for (const Item& it : items_) {
        const Pane& p = panes_[it.pane];
        const bool sel = it.pane == pane_;
        if (sel) fillShape(d2d, it.rect, P(S.itemRadius), withA(emphasized ? pal.accent : pal.button, a));
        RectF ic{sidebar_.x + P(S.itemIconX), it.rect.cy() - P(S.itemIcon) / 2, P(S.itemIcon), P(S.itemIcon)};
        drawRowIcon(d2d, p.glyph, p.tint, ic, a);
        design().drawText(d2d, sidebarText_, p.title, D2D1::RectF(ic.right() + P(S.itemTextGap), it.rect.y, it.rect.right() - P(6), it.rect.bottom()),
                          col(sel && emphasized ? pal.accentText : pal.label, a));
    }
    if (items_.empty())
        design().drawText(d2d, bodyCenter_, L"Ничего не найдено",
                          D2D1::RectF(sidebar_.x, search_.bottom() + P(S.itemGap), sidebar_.right(), search_.bottom() + P(S.itemGap) + P(S.itemHeight)),
                          col(pal.secondaryLabel, a));
}

void SettingsWindow::drawHeader(ID2D1DeviceContext* d2d, float a) {
    const auto& S = env_.cfg->theme().settings;
    const Palette& pal = env_.cfg->palette();
    auto P = [&](float v) { return pt(v); };
    // «Назад / вперёд» — капсула-кнопка панели инструментов
    const float r = nav_.h / 2;
    d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(nav_), r, r), col(pal.toolbarButton, a));
    d2d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(nav_), r, r), col(env_.cfg->isDark() ? Color{1, 1, 1, 0.08f} : Color{0, 0, 0, 0.06f}, a),
                              std::max(1.0f, P(0.5f)));
    if (pressNav_ != 0) {
        RectF h = pressNav_ < 0 ? backRect() : forwardRect();
        d2d->PushAxisAlignedClip(toD2D(h), D2D1_ANTIALIAS_MODE_ALIASED);
        d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(nav_), r, r), col(Color{0, 0, 0, env_.cfg->isDark() ? 0.15f : 0.06f}, a));
        d2d->PopAxisAlignedClip();
    }
    d2d->FillRectangle(D2D1::RectF(nav_.cx() - P(0.5f), nav_.y + P(9), nav_.cx() + P(0.5f), nav_.bottom() - P(9)), col(pal.groupSeparator, a * 2));
    RectF b = backRect(), f = forwardRect();
    design().drawSymbol(d2d, "chevron.left", D2D1::Point2F(b.cx() + P(1), b.cy()), P(16), col(back_.empty() ? pal.tertiaryLabel : pal.label, a));
    design().drawSymbol(d2d, "chevron.right", D2D1::Point2F(f.cx() - P(1), f.cy()), P(16), col(forward_.empty() ? pal.tertiaryLabel : pal.label, a));
    // Заголовок раздела
    design().drawText(d2d, title_, panes_[pane_].title, D2D1::RectF(nav_.right() + P(S.titleGap), nav_.y, width_ - P(S.contentInset), nav_.bottom()),
                      col(pal.label, a));
}

void SettingsWindow::drawRows(ID2D1DeviceContext* d2d, float a) {
    const auto& S = env_.cfg->theme().settings;
    const Palette& pal = env_.cfg->palette();
    const bool dark = env_.cfg->isDark();
    auto P = [&](float v) { return pt(v); };
    auto& rows = panes_[pane_].rows;
    // Белая «таблетка» с тенью — у переключателя и ползунка
    auto knob = [&](RectF k) {
        const float kr = k.h / 2;
        d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(k.x - P(0.5f), k.y, k.right() + P(0.5f), k.bottom() + P(1)), kr + P(0.5f), kr + P(0.5f)),
                                  col(Color{0, 0, 0, dark ? 0.35f : 0.12f}, a));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(k), kr, kr), col(dark ? Color{0.9f, 0.9f, 0.92f, 1} : Color{1, 1, 1, 1}, a));
    };
    for (size_t i = 0; i < rows.size(); ++i) {
        Row& r = rows[i];
        if (r.first) {
            size_t j = i;
            while (!rows[j].last) ++j;
            const RectF g{r.rect.x, r.rect.y, r.rect.w, rows[j].rect.bottom() - r.rect.y};
            fillShape(d2d, g, P(S.groupRadius), withA(pal.group, a));
            if (!r.section.empty()) drawAtBaseline(d2d, section_, r.section, g.x + P(S.rowInset), g.y - P(S.sectionBaseline), g.w, col(pal.label, a));
        } else {
            const float sx = r.rect.x + P(r.kind == RowKind::Check || r.trayUid ? S.rowTextX : S.rowInset);
            const float th = std::max(1.0f, std::round(P(0.75f)));
            d2d->FillRectangle(D2D1::RectF(sx, r.rect.y - th * 0.5f, r.rect.right() - P(S.rowInset), r.rect.y + th * 0.5f), col(pal.groupSeparator, a));
        }
        const float labelX = r.rect.x + P(r.kind == RowKind::Check || r.trayUid ? S.rowTextX : S.rowInset);
        const float labelR = r.control.w > 0 && r.kind != RowKind::Check ? r.control.x - P(12) : r.rect.right() - P(S.rowInset);
        const RectF& c = r.control;
        switch (r.kind) {
        case RowKind::Switch: {
            if (r.trayUid) drawTrayIcon(d2d, r.trayUid, RectF{r.rect.x + P(S.rowIconX), r.rect.cy() - P(S.rowIcon) / 2, P(S.rowIcon), P(S.rowIcon)}, a);
            design().drawText(d2d, body_, r.label, D2D1::RectF(labelX, r.rect.y, labelR, r.rect.bottom()), col(pal.label, a));
            const float t = r.knobInit ? (float)std::clamp(r.knob.value(), -0.2, 1.2) : (r.on && r.on() ? 1.0f : 0.0f);
            const float tc = std::clamp(t, 0.0f, 1.0f);
            d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(c), c.h / 2, c.h / 2), col(mix(pal.control, pal.accent, tc), a));
            // Нажатая «таблетка» чуть вытягивается, как в Tahoe
            const float kw = P(S.switchKnob) * (pressRow_ == (int)i ? 1.12f : 1.0f);
            knob(RectF{c.x + (c.w - kw) * t, c.y, kw, c.h});
            break;
        }
        case RowKind::Slider: {
            design().drawText(d2d, body_, r.label, D2D1::RectF(labelX, r.rect.y, labelR, r.rect.bottom()), col(pal.label, a));
            const float v = (int)i == dragRow_ ? dragValue_ : r.number ? r.number() : r.minV;
            const float t = std::clamp((v - r.minV) / std::max(1.0f, r.maxV - r.minV), 0.0f, 1.0f);
            const float th = P(S.sliderTrack), kw = P(S.sliderKnobW), kx = c.x + kw / 2 + (c.w - kw) * t;
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.x, c.cy() - th / 2, c.right(), c.cy() + th / 2), th / 2, th / 2), col(pal.control, a));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(c.x, c.cy() - th / 2, kx, c.cy() + th / 2), th / 2, th / 2), col(pal.accent, a));
            knob(RectF{kx - kw / 2, c.y, kw, c.h});
            break;
        }
        case RowKind::Segmented: {
            design().drawText(d2d, body_, r.label, D2D1::RectF(labelX, r.rect.y, labelR, r.rect.bottom()), col(pal.label, a));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(c), c.h / 2, c.h / 2), col(pal.button, a));
            const std::string cur = r.choice ? r.choice() : "";
            const float sw = c.w / std::max<size_t>(1, r.options.size());
            for (size_t k = 0; k < r.options.size(); ++k) {
                RectF s{c.x + sw * k, c.y, sw, c.h};
                if (r.options[k].first == cur) {
                    RectF in{s.x + P(2), s.y + P(2), s.w - P(4), s.h - P(4)};
                    knob(in);
                }
                design().drawText(d2d, bodyCenter_, r.options[k].second, toD2D(s), col(dark && r.options[k].first == cur ? Color{0, 0, 0, 0.85f} : pal.label, a));
            }
            break;
        }
        case RowKind::Popup: {
            design().drawText(d2d, body_, r.label, D2D1::RectF(labelX, r.rect.y, labelR, r.rect.bottom()), col(pal.label, a));
            const std::string cur = r.choice ? r.choice() : "";
            std::wstring label;
            for (const auto& o : r.options)
                if (o.first == cur) label = o.second;
            const float d = P(S.popupCircle);
            const float cx = c.right() - d / 2;
            design().drawText(d2d, bodyRight_, label, D2D1::RectF(c.x - P(4), r.rect.y, cx - d / 2 - P(S.popupGap), r.rect.bottom()), col(pal.label, a));
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, c.cy()), d / 2, d / 2), col(pressRow_ == (int)i ? pal.control : pal.button, a));
            design().drawSymbol(d2d, "chevron.up.chevron.down", D2D1::Point2F(cx, c.cy()), P(9.5f), col(withA(pal.label, 0.8f), a),
                                DWRITE_FONT_WEIGHT_SEMI_BOLD);
            break;
        }
        case RowKind::Check: {
            const bool on = r.on && r.on();
            if (on) {
                fillShape(d2d, c, P(S.checkRadius), withA(pal.accent, a));
                ComPtr<ID2D1PathGeometry> geo;
                env_.dev->d2dFactory->CreatePathGeometry(&geo);
                ComPtr<ID2D1GeometrySink> sink;
                if (geo && SUCCEEDED(geo->Open(&sink))) {
                    sink->BeginFigure(D2D1::Point2F(c.x + c.w * 0.26f, c.y + c.h * 0.53f), D2D1_FIGURE_BEGIN_HOLLOW);
                    const D2D1_POINT_2F pts[2] = {{c.x + c.w * 0.43f, c.y + c.h * 0.70f}, {c.x + c.w * 0.75f, c.y + c.h * 0.31f}};
                    sink->AddLines(pts, 2);
                    sink->EndFigure(D2D1_FIGURE_END_OPEN);
                    sink->Close();
                    ComPtr<ID2D1StrokeStyle> st;
                    env_.dev->d2dFactory->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND,
                                                                                        D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND),
                                                            nullptr, 0, &st);
                    d2d->DrawGeometry(geo.Get(), col(pal.accentText, a), P(1.7f), st.Get());
                }
            } else {
                fillShape(d2d, c, P(S.checkRadius), withA(pal.control, a));
            }
            const RectF ic{r.rect.x + P(S.rowIconX), r.rect.cy() - P(S.rowIcon) / 2, P(S.rowIcon), P(S.rowIcon)};
            drawRowIcon(d2d, r.icon, r.iconTint, ic, a);
            design().drawText(d2d, body_, r.label, D2D1::RectF(labelX, r.rect.y, labelR, r.rect.bottom()), col(pal.label, a));
            break;
        }
        case RowKind::Button:
            design().drawText(d2d, body_, r.label, D2D1::RectF(labelX, r.rect.y, labelR, r.rect.bottom()), col(pal.label, a));
            fillShape(d2d, c, P(S.buttonRadius), withA(pressRow_ == (int)i ? pal.control : pal.button, a));
            design().drawText(d2d, bodyCenter_, r.value, toD2D(c), col(pal.label, a));
            break;
        case RowKind::Info: {
            design().drawText(d2d, body_, r.label, D2D1::RectF(labelX, r.rect.y, r.rect.cx(), r.rect.bottom()), col(pal.label, a));
            design().drawText(d2d, bodyRight_, r.value, D2D1::RectF(r.rect.cx(), r.rect.y, r.rect.right() - P(S.rowInset), r.rect.bottom()),
                              col(pal.secondaryLabel, a));
            break;
        }
        case RowKind::Text:
            if (desc_)
                d2d->DrawTextW(r.value.c_str(), (UINT32)r.value.size(), desc_.Get(),
                               D2D1::RectF(r.rect.x + P(S.rowInset), r.rect.y + P(S.textPadV), r.rect.right() - P(S.rowInset), r.rect.bottom()),
                               col(pal.secondaryLabel, a));
            break;
        }
    }
}

std::vector<RECT> SettingsWindow::hitRects() { return {RECT{0, 0, (LONG)std::ceil(width_), (LONG)std::ceil(height_)}}; }

// ───────────────────────────── попадания ─────────────────────────────

RectF SettingsWindow::trafficRect() const {
    const auto& S = env_.cfg->theme().settings;
    const float d = pt(S.traffic), x = sidebar_.x + pt(S.trafficInset) - d / 2, y = sidebar_.y + pt(S.trafficInset) - d / 2;
    return RectF{x - pt(3), y - pt(3), pt(S.trafficPitch) * 2 + d + pt(6), d + pt(6)};
}

int SettingsWindow::trafficAt(float x, float y) const {
    const auto& S = env_.cfg->theme().settings;
    for (int i = 0; i < 3; ++i) {
        const float cx = sidebar_.x + pt(S.trafficInset) + i * pt(S.trafficPitch), cy = sidebar_.y + pt(S.trafficInset);
        if (std::hypot(x - cx, y - cy) <= pt(S.traffic) * 0.5f + pt(2)) return i;
    }
    return -1;
}

RectF SettingsWindow::backRect() const { return RectF{nav_.x, nav_.y, nav_.w / 2, nav_.h}; }
RectF SettingsWindow::forwardRect() const { return RectF{nav_.cx(), nav_.y, nav_.w / 2, nav_.h}; }
RectF SettingsWindow::searchClearRect() const { return RectF{search_.right() - pt(24), search_.y, pt(24), search_.h}; }

int SettingsWindow::itemAt(float x, float y) const {
    for (size_t i = 0; i < items_.size(); ++i)
        if (items_[i].rect.contains(x, y)) return (int)i;
    return -1;
}

int SettingsWindow::rowAt(float x, float y) const {
    if (panes_.empty()) return -1;
    const auto& rows = panes_[pane_].rows;
    for (size_t i = 0; i < rows.size(); ++i)
        if (rows[i].rect.contains(x, y)) return (int)i;
    return -1;
}

// ───────────────────────────── ввод ─────────────────────────────

void SettingsWindow::commit(Row& r, Json value) {
    if (r.path == "autostart") {
        if (autostartSet) autostartSet(value.boolean());
    } else if (onChange && !r.path.empty()) {
        onChange(r.path, std::move(value));
    }
    invalidate();
}

void SettingsWindow::openPopup(Row& r) {
    const std::string cur = r.choice ? r.choice() : "";
    auto valueOf = [](const std::string& v) {
        if (v == "true" || v == "false") return Json(v == "true");
        char* end = nullptr;
        const double d = std::strtod(v.c_str(), &end);
        return !v.empty() && end && *end == 0 ? Json(d) : Json(v);
    };
    if (!onPopupMenu) {
        // Без меню — следующий вариант по кругу
        size_t k = 0;
        for (size_t i = 0; i < r.options.size(); ++i)
            if (r.options[i].first == cur) k = (i + 1) % r.options.size();
        if (!r.options.empty()) commit(r, valueOf(r.options[k].first));
        return;
    }
    std::vector<MenuItem> items;
    for (const auto& [v, label] : r.options) {
        MenuItem m;
        m.title = label;
        m.checked = v == cur;
        const std::string path = r.path;
        const Json val = valueOf(v);
        m.action = [this, path, val] {
            if (onChange) onChange(path, val);
            invalidate();
        };
        items.push_back(std::move(m));
    }
    // Меню — под кнопкой, от левого края значения (как у кнопки выбора macOS)
    const RECT& cr = contentRect();
    POINT at{cr.left + (LONG)std::round(r.control.x), cr.top + (LONG)std::round(r.control.bottom() - scroll_ + pt(4))};
    onPopupMenu(std::move(items), at);
}

void SettingsWindow::onMouse(UINT msg, POINT p) {
    if (panes_.empty()) return;
    const auto& S = env_.cfg->theme().settings;
    auto& rows = panes_[pane_].rows;
    const float fx = (float)p.x, fy = (float)p.y;
    switch (msg) {
    case WM_KEYDOWN:
        if (p.x == VK_ESCAPE) hide(false);
        return;
    case WM_MOUSELEAVE:
        if (trafficHover_ && trafficPress_ < 0) {
            trafficHover_ = false;
            invalidate();
        }
        return;
    case WM_MOUSEWHEEL: {
        const float maxScroll = std::max(0.0f, contentH_ - height_);
        const float next = std::clamp(scroll_ - (float)p.x / WHEEL_DELTA * pt(S.rowHeight) * 1.5f, 0.0f, maxScroll);
        if (next != scroll_) {
            scroll_ = next;
            invalidate();
        }
        return;
    }
    case WM_MOUSEMOVE: {
        const bool th = trafficRect().contains(fx, fy) || trafficPress_ >= 0;
        if (th != trafficHover_) {
            trafficHover_ = th;
            invalidate();
        }
        if (dragRow_ >= 0) {
            Row& r = rows[dragRow_];
            const float kw = pt(S.sliderKnobW);
            const float v = std::round(r.minV + std::clamp((fx - r.control.x - kw / 2) / std::max(1.0f, r.control.w - kw), 0.0f, 1.0f) * (r.maxV - r.minV));
            if (v != dragValue_) {
                // Как в macOS — Dock меняет размер сразу, пока тянем
                dragValue_ = v;
                commit(r, Json((double)v));
            }
        } else if (movingWindow_) {
            POINT now;
            GetCursorPos(&now);
            moveBy(now.x - moveStart_.x, now.y - moveStart_.y);
            moveStart_ = now;
        }
        return;
    }
    case WM_LBUTTONDOWN: {
        if (int t = trafficAt(fx, fy); t >= 0) {
            trafficPress_ = t;
            invalidate();
            return;
        }
        if (backRect().contains(fx, fy) || forwardRect().contains(fx, fy)) {
            pressNav_ = backRect().contains(fx, fy) ? -1 : 1;
            invalidate();
            return;
        }
        if (search_.contains(fx, fy)) {
            if (!query_.empty() && searchClearRect().contains(fx, fy)) setQuery(L"");
            searchFocused_ = true;
            caretT_ = 0;
            caretOn_ = true;
            invalidate();
            return;
        }
        if (searchFocused_) {
            searchFocused_ = false;
            invalidate();
        }
        if (int it = itemAt(fx, fy); it >= 0) {
            selectPane(items_[it].pane);
            return;
        }
        if (fx > sidebar_.right() && fy > nav_.bottom()) {
            const int ri = rowAt(fx, fy + scroll_);
            if (ri >= 0) {
                Row& r = rows[ri];
                if (r.kind == RowKind::Slider && fx >= r.control.x - pt(10)) {
                    dragRow_ = ri;
                    dragValue_ = r.number ? r.number() : r.minV;
                    onMouse(WM_MOUSEMOVE, p);
                    return;
                }
                pressRow_ = ri;
                invalidate();
                return;
            }
        }
        // Окно тянется за шапку и пустое место боковой панели — как за заголовок
        if (fy < pt(S.contentTop) - pt(4) || sidebar_.contains(fx, fy)) {
            movingWindow_ = true;
            GetCursorPos(&moveStart_);
        }
        return;
    }
    case WM_LBUTTONUP: {
        if (trafficPress_ >= 0) {
            const int was = trafficPress_;
            trafficPress_ = -1;
            trafficHover_ = trafficRect().contains(fx, fy);
            invalidate();
            if (trafficAt(fx, fy) == was) {
                if (was == 0) hide(false);
                else if (was == 1) ShowWindow(inputWindow(), SW_MINIMIZE);
                else toggleZoom();
            }
            return;
        }
        if (pressNav_ != 0) {
            const int was = pressNav_;
            pressNav_ = 0;
            invalidate();
            if (was < 0 && backRect().contains(fx, fy)) goBack();
            else if (was > 0 && forwardRect().contains(fx, fy)) goForward();
            return;
        }
        if (movingWindow_) {
            movingWindow_ = false;
            return;
        }
        if (dragRow_ >= 0) {
            dragRow_ = -1;
            invalidate();
            return;
        }
        if (pressRow_ < 0) return;
        const int was = pressRow_;
        pressRow_ = -1;
        invalidate();
        const float cy = fy + scroll_;
        if (rowAt(fx, cy) != was) return;
        Row& r = rows[was];
        const RectF c{r.control.x - pt(6), r.control.y - pt(6), r.control.w + pt(12), r.control.h + pt(12)};
        switch (r.kind) {
        case RowKind::Switch:
            if (c.contains(fx, cy)) {
                const bool now = r.on && r.on();
                if (r.toggle) r.toggle(!now);
                else commit(r, now ? r.offValue : r.onValue);
            }
            break;
        case RowKind::Check:
            // Флажок переключается по всей строке — по значку и названию тоже
            if (r.toggle) r.toggle(!(r.on && r.on()));
            invalidate();
            break;
        case RowKind::Segmented:
            if (r.control.contains(fx, cy) && !r.options.empty()) {
                const size_t k = std::min(r.options.size() - 1, (size_t)((fx - r.control.x) / (r.control.w / r.options.size())));
                commit(r, Json(r.options[k].first));
            }
            break;
        case RowKind::Popup:
            if (c.contains(fx, cy)) openPopup(r);
            break;
        case RowKind::Button:
            if (c.contains(fx, cy) && r.action) r.action();
            break;
        default:
            break;
        }
        return;
    }
    }
}

bool SettingsWindow::onKeyMsg(UINT msg, WPARAM wp) {
    const bool ctrl = GetKeyState(VK_CONTROL) < 0;
    auto stepPane = [&](int dir) {
        const std::vector<int> vis = visiblePanes();
        auto it = std::find(vis.begin(), vis.end(), pane_);
        if (vis.empty()) return;
        const int at = it == vis.end() ? 0 : (int)(it - vis.begin());
        selectPane(vis[std::clamp(at + dir, 0, (int)vis.size() - 1)]);
    };
    if (msg == WM_SYSKEYDOWN) {
        // Alt+← / Alt+→ — назад и вперёд (Cmd+[ и Cmd+] в macOS)
        if (wp == VK_LEFT) goBack();
        else if (wp == VK_RIGHT) goForward();
        else return false;
        return true;
    }
    if (msg == WM_KEYDOWN) {
        if (ctrl && wp == 'F') {
            searchFocused_ = true;
            caretT_ = 0;
            caretOn_ = true;
            invalidate();
            return true;
        }
        if (ctrl && wp == 'W') {
            hide(false);
            return true;
        }
        if (wp == VK_UP || wp == VK_DOWN) {
            stepPane(wp == VK_UP ? -1 : 1);
            return true;
        }
        if (!searchFocused_) return false;
        if (wp == VK_ESCAPE) {
            if (!query_.empty()) setQuery(L"");
            else searchFocused_ = false;
            invalidate();
            return true;
        }
        if (wp == VK_RETURN) {
            const std::vector<int> vis = visiblePanes();
            if (!vis.empty()) selectPane(vis.front());
            searchFocused_ = false;
            invalidate();
            return true;
        }
        if (wp == VK_BACK) {
            if (!query_.empty()) setQuery(query_.substr(0, query_.size() - 1));
            return true;
        }
        return false;
    }
    if (msg == WM_CHAR) {
        if (!searchFocused_ || ctrl) return searchFocused_;
        const wchar_t c = (wchar_t)wp;
        if (c >= 0x20 && c != 0x7F) setQuery(query_ + c);
        return true;
    }
    return false;
}

bool SettingsWindow::tickContent(double dt) {
    bool anim = false;
    if (isOpen()) {
        const auto& S = env_.cfg->theme().settings;
        const float s = env_.cfg->scaleFor(monitor_.scale);
        if (std::abs(s - scale()) > 0.001f) {
            const RECT cur = contentRect();
            const int m = (int)std::round(S.zoomMargin * s);
            const int w = (int)std::ceil(S.width * s);
            const int h = std::min((int)std::ceil(S.height * s), (int)(monitor_.work.bottom - monitor_.work.top) - m * 2);
            const int cx = (cur.left + cur.right) / 2, cy = (cur.top + cur.bottom) / 2;
            const RECT next{cx - w / 2, cy - h / 2, cx - w / 2 + w, cy - h / 2 + h};
            zoomed_ = false;
            show(next, monitor_, nullptr);
            width_ = (float)w;
            height_ = (float)h;
            layout();
            invalidate();
        }
    }
    if (!panes_.empty())
        for (Row& r : panes_[pane_].rows) {
            if (r.kind != RowKind::Switch || !r.on) continue;
            const double target = r.on() ? 1.0 : 0.0;
            if (!r.knobInit) {
                r.knob.snap(target);
                r.knobInit = true;
            } else if (r.knob.target() != target) {
                r.knob.setTarget(target, env_.cfg->motion().switchKnob);
            }
            if (r.knob.step(dt)) {
                anim = true;
                invalidate();
            }
        }
    if (searchFocused_ && active_ && isOpen()) {
        caretT_ += dt;
        if (caretT_ >= env_.cfg->motion().caretBlink) {
            caretT_ = 0;
            caretOn_ = !caretOn_;
            invalidate();
        }
        anim = true;
    }
    return anim;
}

void SettingsWindow::onActivated(bool active) {
    if (active_ == active) return;
    active_ = active;
    if (!active) trafficHover_ = false;
    caretT_ = 0;
    caretOn_ = true;
    invalidate();
}

} // namespace tahoe
