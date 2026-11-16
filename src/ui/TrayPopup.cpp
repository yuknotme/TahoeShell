#include "ui/TrayPopup.h"
#include "render/Draw2D.h"

namespace tahoe {

// Вся раскладка — в pt (как в theme.json), в пиксели переводится при рисовании и проверке попаданий.
// Содержимое окна: полоса значков сверху (по центру) и под ней — место для подсказки (мышь туда не попадает)

namespace {
const wchar_t kEmptyText[] = L"Все значки — в строке меню";
float tipHeight(const TrayPopupTheme& tp) { return tp.tooltipFont * 1.4f + tp.tooltipPaddingV * 2; }
} // namespace

TrayIconStyle TrayPopup::iconStyle() const {
    // Одноцветные «шаблоны» или цветные значки — как в строке меню или своя настройка; цвет маски — под стекло окна
    const auto mode = env_.cfg->theme().trayPopup.icons;
    const bool mono = mode == TrayPopupTheme::Icons::MenuBar ? env_.cfg->theme().menuBar.trayMonochrome
                                                             : mode == TrayPopupTheme::Icons::Monochrome;
    if (!mono) return TrayIconStyle::Color;
    return env_.cfg->isDark() ? TrayIconStyle::MonoLight : TrayIconStyle::MonoDark;
}

void TrayPopup::build() {
    const auto& tp = env_.cfg->theme().trayPopup;
    const auto& mb = env_.cfg->theme().menuBar;
    const float slotW = mb.trayIconSize + mb.statusSpacing * 2, slotH = mb.height;
    cells_.clear();
    std::vector<const TrayIcon*> list;
    if (tray_)
        for (const TrayIcon& i : tray_->icons()) {
            if (!i.shown()) continue;                   // спрятан программой, без картинки или его не нажать
            if (pins_ && pins_->isPinned(i)) continue;  // закреплённые — в строке меню
            list.push_back(&i);
        }
    // Порядок — как был бы в строке меню: там первый добавленный значок правее всех, новые появляются слева
    std::reverse(list.begin(), list.end());
    const int n = (int)list.size();
    // В ряду — maxColumns значков (меньше — одним рядом), остальные — следующими рядами вниз; последний ряд — сколько
    // осталось, от левого края. Сколько в ряду — «Системные настройки» → «Строка меню» (пользователь: «по 6 в ряд,
    // дальше вниз»; было — поровну по рядам до 12, полоса выходила длинной)
    const int cols = std::max(1, std::min(n, std::max(1, tp.maxColumns)));
    const int rows = std::max(1, (n + cols - 1) / cols);
    float barW = tp.padding * 2 + cols * slotW;
    if (n == 0) {
        Font f = design().font(tp.emptyFont, 1.0f); // ширина надписи в pt
        barW = design().measure(f, kEmptyText) + tp.emptyPadding * 2;
    }
    barHeight_ = tp.padding * 2 + rows * slotH;
    // Подсказка может быть шире полосы — окно берём по самой широкой (но не шире tooltipMaxWidth)
    Font tf = design().font(tp.tooltipFont, 1.0f);
    float tipW = 0;
    for (const TrayIcon* i : list) {
        std::wstring tip = i->tip;
        if (size_t nl = tip.find_first_of(L"\r\n"); nl != std::wstring::npos) tip.resize(nl);
        if (tip.empty()) tip = i->appName;
        tipW = std::max(tipW, std::min(tp.tooltipMaxWidth, design().measure(tf, tip) + tp.tooltipPaddingH * 2));
    }
    width_ = std::max(barW, tipW);
    const float barX = (width_ - barW) / 2;
    for (int k = 0; k < n; ++k) {
        Cell c;
        c.uid = list[k]->uid;
        c.tip = list[k]->tip;
        if (size_t nl = c.tip.find_first_of(L"\r\n"); nl != std::wstring::npos) c.tip.resize(nl);
        if (c.tip.empty()) c.tip = list[k]->appName;
        c.rect = RectF{barX + tp.padding + (k % cols) * slotW, tp.padding + (k / cols) * slotH, slotW, slotH};
        cells_.push_back(std::move(c));
    }
    height_ = barHeight_ + tp.tooltipGap + tipHeight(tp);
    if (hover_ >= (int)cells_.size()) hover_ = -1;
    if (tipCell_ >= (int)cells_.size()) tipCell_ = -1;
    if (pressed_ >= (int)cells_.size()) pressed_ = -1;
}

RECT TrayPopup::contentRectFor(POINT anchor) const {
    const float scale = env_.cfg->scaleFor(monitor_.scale);
    const auto& tp = env_.cfg->theme().trayPopup;
    int w = (int)std::ceil(width_ * scale), h = (int)std::ceil(height_ * scale);
    // Полоса — по центру под шевроном, у края экрана сдвигается внутрь (как Пункт управления)
    const int edge = (int)std::round(tp.screenMargin * scale);
    int x = std::clamp<int>(anchor.x - w / 2, monitor_.work.left + edge, monitor_.work.right - w - edge);
    int top = anchor.y + (int)std::round(tp.offsetY * scale);
    return RECT{x, top, x + w, top + h};
}

void TrayPopup::open(POINT anchor, const MonitorInfo& monitor, Backdrop* backdrop) {
    anchor_ = anchor;
    openBackdrop_ = backdrop;
    monitor_ = monitor;
    hover_ = pressed_ = tipCell_ = -1;
    hoverTime_ = 0;
    tipOpacity_.snap(0);
    tipOpacity_.setEpsilon(0.002);
    lastDownUid_ = 0;
    build();
    show(contentRectFor(anchor), monitor, backdrop);
    const auto& tp = env_.cfg->theme().trayPopup;
    tipFont_ = design().font(tp.tooltipFont, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
    emptyFont_ = design().font(tp.emptyFont, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
    updateHitRegion();
    invalidate();
}

void TrayPopup::refresh() {
    // Картинки значков, которых больше нет или которые сменились
    if (tray_) {
        std::map<uint64_t, ComPtr<ID2D1Bitmap>> keep;
        std::map<uint64_t, TrayIconKind> kinds;
        for (const TrayIcon& i : tray_->icons()) {
            for (uint64_t v = 0; v < 6; ++v)
                if (auto it = bitmaps_.find(i.serial << 3 | v); it != bitmaps_.end()) keep.emplace(it->first, it->second);
            if (auto k = kinds_.find(i.serial); k != kinds_.end()) kinds.emplace(k->first, k->second);
        }
        bitmaps_.swap(keep);
        kinds_.swap(kinds);
    }
    if (!isOpen()) return;
    // Программы обновляют значки постоянно (громкость, состояние, анимация) — наведение, нажатие и подсказку
    // держим за сам значок, а не за его место в ряду
    auto uidAt = [&](int i) { return i >= 0 && i < (int)cells_.size() ? cells_[i].uid : 0; };
    const uint64_t hoverUid = uidAt(hover_), pressUid = uidAt(pressed_), tipUid = uidAt(tipCell_);
    build();
    auto indexOf = [&](uint64_t uid) {
        for (size_t i = 0; i < cells_.size(); ++i)
            if (uid && cells_[i].uid == uid) return (int)i;
        return -1;
    };
    hover_ = indexOf(hoverUid);
    pressed_ = indexOf(pressUid);
    tipCell_ = indexOf(tipUid);
    // Окно двигаем, только если поменялся его размер: сменилась лишь картинка значка — просто перерисовка
    const RECT r = contentRectFor(anchor_);
    const RECT& cur = contentRect();
    if (!EqualRect(&r, &cur)) show(r, monitor_, openBackdrop_);
    updateHitRegion();
    invalidate();
}

bool TrayPopup::testCellCenter(int i, float& xPt, float& yPt) const {
    if (i < 0 || i >= (int)cells_.size()) return false;
    xPt = cells_[i].rect.cx();
    yPt = cells_[i].rect.cy();
    return true;
}

POINT TrayPopup::anchorFor(const Cell& c) const {
    const RECT cr = contentRect();
    return POINT{cr.left + (LONG)std::round(pt(c.rect.cx())), cr.top + (LONG)std::round(pt(c.rect.bottom()))};
}

ID2D1Bitmap* TrayPopup::bitmapFor(const TrayIcon& icon, TrayIconStyle style) {
    const uint64_t key = icon.serial << 3 | (uint64_t)style;
    auto it = bitmaps_.find(key);
    if (it != bitmaps_.end()) return it->second.Get();
    ComPtr<ID2D1Bitmap> bmp = makeTrayIconBitmap(*env_.dev, icon.icon, style, env_.cfg->theme().menuBar.trayDetail);
    bitmaps_[key] = bmp;
    return bmp.Get();
}

RectF TrayPopup::tipRect() const {
    if (tipCell_ < 0 || tipCell_ >= (int)cells_.size() || !tipFont_.format) return {};
    const auto& tp = env_.cfg->theme().trayPopup;
    const Cell& c = cells_[tipCell_];
    const float w = std::min(tp.tooltipMaxWidth, design().measure(tipFont_, c.tip) / scale() + tp.tooltipPaddingH * 2);
    const float h = tipHeight(tp);
    // Под значком по центру, не выходя за окно
    const float x = std::clamp(c.rect.cx() - w / 2, 0.0f, std::max(0.0f, width_ - w));
    return RectF{x, barHeight_ + tp.tooltipGap, w, h};
}

void TrayPopup::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float a) {
    const auto& tp = env_.cfg->theme().trayPopup;
    const float k = (float)env_.cfg->motion().controlCenter.appearScale;
    const float s = k + (1.0f - k) * a;
    // Растёт из-под шеврона: масштаб от середины верхнего края
    const float W = pt(width_);
    auto scaled = [&](RectF r) { return RectF{W / 2 + (pt(r.x) - W / 2) * s, pt(r.y) * s, pt(r.w) * s, pt(r.h) * s}; };
    float barX = width_, barR = 0;
    for (const Cell& c : cells_) {
        barX = std::min(barX, c.rect.x - tp.padding);
        barR = std::max(barR, c.rect.right() + tp.padding);
    }
    if (cells_.empty()) {
        Font f = design().font(tp.emptyFont, 1.0f);
        const float bw = design().measure(f, kEmptyText) + tp.emptyPadding * 2;
        barX = (width_ - bw) / 2;
        barR = barX + bw;
    }
    const RectF bar = scaled(RectF{barX, 0, barR - barX, barHeight_});
    glassShape(rtv, w, h, bg, env_.cfg->menuGlass(), bar, pt(std::min(tp.radius, barHeight_ / 2)) * s, a, a);
    const float ta = (float)tipOpacity_.value() * a;
    if (ta > 0.002f) {
        const RectF t = tipRect();
        if (t.w > 0) glassShape(rtv, w, h, bg, env_.cfg->menuGlass(), scaled(t), pt(t.h / 2) * s, ta, ta);
    }
}

void TrayPopup::drawContent(ID2D1DeviceContext* d2d, float a) {
    const auto& theme = env_.cfg->theme();
    const auto& tp = theme.trayPopup;
    const auto& mb = theme.menuBar;
    const float k = (float)env_.cfg->motion().controlCenter.appearScale;
    const float s = k + (1.0f - k) * a;
    d2d->SetTransform(D2D1::Matrix3x2F::Scale(s, s, D2D1::Point2F(pt(width_) / 2, 0)) *
                      D2D1::Matrix3x2F::Translation(margin(), margin()));
    const Palette& pal = env_.cfg->palette();
    const bool dark = env_.cfg->isDark();
    auto P = [&](float v) { return pt(v); };

    if (cells_.empty()) {
        Color c = pal.menuSecondary;
        c.a *= a;
        brush_->SetColor(toD2D(c));
        design().drawText(d2d, emptyFont_, kEmptyText, D2D1::RectF(0, 0, P(width_), P(barHeight_)), brush_.Get());
        return;
    }
    const TrayIconStyle style = iconStyle();
    Color text = pal.menuText;
    text.a *= a;
    for (size_t i = 0; i < cells_.size(); ++i) {
        const Cell& c = cells_[i];
        const TrayIcon* icon = tray_ ? tray_->find(c.uid) : nullptr;
        if (!icon) continue;
        const float cx = P(c.rect.cx()), cy = P(c.rect.cy());
        // [M] Нажатый значок — как активный в строке меню: лёгкая капсула шире значка (по activePaddingH с боков)
        if ((int)i == pressed_ && !pressedPin_) {
            const float hh = P(mb.highlightHeight), half = P(mb.trayIconSize / 2 + mb.activePaddingH);
            Color hl = dark ? Color{1, 1, 1, mb.highlightOnDark} : Color{0, 0, 0, mb.highlightOnLight};
            hl.a *= a;
            brush_->SetColor(toD2D(hl));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - half, cy - hh / 2, cx + half, cy + hh / 2), hh / 2, hh / 2),
                                      brush_.Get());
        }
        const float sz = P(mb.trayIconSize);
        // Ctrl+клик: значок «приподнимается» — уйдёт в строку меню
        const float lift = (int)i == pressed_ && pressedPin_ ? 0.6f : 1.0f;
        const D2D1_RECT_F r = D2D1::RectF(cx - sz / 2, cy - sz / 2, cx + sz / 2, cy + sz / 2);
        // Цветные значки — как есть, но одноцветные (белый рисунок под тёмную панель Windows) и с цветной меткой —
        // цветом текста меню, как в строке меню: на светлом стекле белый значок был не виден
        TrayIconStyle own = style;
        TrayIconKind kind = style == TrayIconStyle::Color ? TrayIconKind::Color : TrayIconKind::Mono;
        if (style == TrayIconStyle::Color && mb.trayTemplateMono) {
            auto known = kinds_.find(icon->serial);
            if (known == kinds_.end()) known = kinds_.emplace(icon->serial, trayIconKind(*env_.dev, icon->icon)).first;
            kind = known->second;
            if (kind == TrayIconKind::Mono) own = dark ? TrayIconStyle::MonoLight : TrayIconStyle::MonoDark;
        }
        if (kind == TrayIconKind::Mixed) {
            Color tc = text;
            tc.a *= lift;
            brush_->SetColor(toD2D(tc));
            if (ID2D1Bitmap* shape = bitmapFor(*icon, dark ? TrayIconStyle::TemplateLight : TrayIconStyle::TemplateDark)) {
                d2d->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
                d2d->FillOpacityMask(shape, brush_.Get(), r, nullptr);
                d2d->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            }
            if (ID2D1Bitmap* colour = bitmapFor(*icon, TrayIconStyle::ColorPart))
                d2d->DrawBitmap(colour, r, a * lift, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
            continue;
        }
        ID2D1Bitmap* bmp = bitmapFor(*icon, own);
        if (!bmp) continue;
        if (own == TrayIconStyle::Color) {
            d2d->DrawBitmap(bmp, r, a * lift, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        } else {
            // Форма значка цветом текста меню — как в строке меню
            Color tc = text;
            tc.a *= lift;
            brush_->SetColor(toD2D(tc));
            d2d->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
            d2d->FillOpacityMask(bmp, brush_.Get(), r, nullptr);
            d2d->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        }
    }
    // Подсказка под значком
    const float ta = (float)tipOpacity_.value() * a;
    if (ta > 0.002f && tipCell_ >= 0 && tipCell_ < (int)cells_.size()) {
        const RectF t = tipRect();
        Color tc = pal.tooltipText;
        tc.a *= ta;
        brush_->SetColor(toD2D(tc));
        design().drawText(d2d, tipFont_, cells_[tipCell_].tip,
                          D2D1::RectF(P(t.x + tp.tooltipPaddingH), P(t.y), P(t.right() - tp.tooltipPaddingH), P(t.bottom())), brush_.Get());
    }
}

std::vector<RECT> TrayPopup::hitRects() {
    // Только полоса: место под подсказкой прозрачно для мыши
    const auto& tp = env_.cfg->theme().trayPopup;
    float x0 = width_, x1 = 0;
    for (const Cell& c : cells_) {
        x0 = std::min(x0, c.rect.x - tp.padding);
        x1 = std::max(x1, c.rect.right() + tp.padding);
    }
    if (cells_.empty()) {
        x0 = 0;
        x1 = width_;
    }
    return {RECT{(LONG)std::floor(pt(x0)), 0, (LONG)std::ceil(pt(x1)), (LONG)std::ceil(pt(barHeight_))}};
}

int TrayPopup::cellAt(POINT p) const {
    const float x = p.x / scale(), y = p.y / scale();
    for (size_t i = 0; i < cells_.size(); ++i)
        if (cells_[i].rect.contains(x, y)) return (int)i;
    return -1;
}

void TrayPopup::setHover(int idx) {
    if (idx == hover_) return;
    hover_ = idx;
    hoverTime_ = 0;
    invalidate();
}

bool TrayPopup::tickContent(double dt) {
    const auto& mo = env_.cfg->motion();
    bool anim = false;
    // Подсказка: первая — после задержки, пока она видна (или только что погасла), соседние — сразу
    if (hover_ >= 0 && pressed_ < 0) {
        hoverTime_ += dt;
        const bool quick = tipOpacity_.value() > 0.05;
        if (tipCell_ != hover_ && (quick || hoverTime_ >= mo.trayPopup.tooltipDelay)) tipCell_ = hover_;
        if (tipCell_ != hover_) anim = true; // ждём задержку
    }
    const double target = hover_ >= 0 && pressed_ < 0 && tipCell_ == hover_ ? 1.0 : 0.0;
    if (tipOpacity_.target() != target) tipOpacity_.setTarget(target, mo.dock.tooltipFade);
    if (tipOpacity_.step(dt)) {
        invalidate();
        anim = true;
    }
    return anim;
}

bool TrayPopup::keepOpenFor(HWND fg) const {
    if (!isOpen()) return false;
    if (menuHold_) return true;
    if (!rightPid_) return false;
    // [M] Программа на правый щелчок на миг делает активным временное окно и тут же его убирает (Steam, ChatGPT): к
    // проверке его уже нет — сразу после щелчка это не повод закрываться
    if (!fg || !IsWindow(fg)) return GetTickCount64() - rightAt_ <= 3000;
    wchar_t cls[32] = {};
    GetClassNameW(fg, cls, (int)std::size(cls));
    if (wcscmp(cls, L"#32768") == 0) return true; // меню Win32 — меню значка
    DWORD pid = 0;
    GetWindowThreadProcessId(fg, &pid);
    const ULONGLONG since = GetTickCount64() - rightAt_;
    // Меню Qt, Electron, WPF — всплывающее окно без заголовка; перед меню Win32 программа делает активным своё скрытое окно.
    // Меню бывает и у другого процесса программы (значок Steam — у steam.exe, меню — у steamwebhelper.exe): сразу после
    // щелчка — любое такое окно
    const LONG style = GetWindowLongW(fg, GWL_STYLE), ex = GetWindowLongW(fg, GWL_EXSTYLE);
    const bool popup = (ex & WS_EX_TOOLWINDOW) || ((style & WS_POPUP) && (style & WS_CAPTION) != WS_CAPTION);
    // Своё меню программы на экране (Qt — Telegram, меню от администратора) — сколько угодно, пока открыто
    if (pid == rightPid_ && popup && IsWindowVisible(fg)) return true;
    if (pid == rightPid_ && since <= 10000) return !IsWindowVisible(fg);
    return since <= 3000 && popup && GetWindowThreadProcessId(fg, nullptr) != GetCurrentThreadId();
}

void TrayPopup::onMouse(UINT msg, POINT p) {
    switch (msg) {
    case WM_MOUSELEAVE:
        if (pressed_ < 0) setHover(-1);
        break;
    case WM_MOUSEMOVE:
        setHover(cellAt(p));
        break;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN: {
        const int idx = cellAt(p);
        pressed_ = idx;
        pressedRight_ = msg == WM_RBUTTONDOWN;
        // Ctrl+клик (⌘ на Mac) — наше действие «закрепить в строке меню», приложению его не отдаём
        pressedPin_ = !pressedRight_ && GetKeyState(VK_CONTROL) < 0;
        invalidate();
        if (idx < 0 || pressedPin_ || !tray_) break;
        const TrayIcon* icon = tray_->find(cells_[idx].uid);
        if (!icon) break;
        const POINT at = anchorFor(cells_[idx]);
        if (onTrayPress) {
            const RECT cr = contentRect();
            const RectF& c = cells_[idx].rect;
            onTrayPress(*icon, pressedRight_, RECT{cr.left + (LONG)std::round(pt(c.x)), cr.top + (LONG)std::round(pt(c.y)),
                                                   cr.left + (LONG)std::round(pt(c.right())), cr.top + (LONG)std::round(pt(c.bottom()))});
        }
        if (pressedRight_) {
            rightPid_ = icon->pid;
            rightAt_ = GetTickCount64();
            tray_->mouse(*icon, WM_RBUTTONDOWN, at);
            break;
        }
        // Второе нажатие на тот же значок вскоре после первого — двойной клик, как у панели задач Windows
        const RECT cr = contentRect();
        const POINT sp{cr.left + p.x, cr.top + p.y};
        const ULONGLONG now = GetTickCount64();
        const bool dbl = icon->uid == lastDownUid_ && now - lastDownAt_ <= GetDoubleClickTime() &&
                         std::abs(sp.x - lastDownPt_.x) <= GetSystemMetrics(SM_CXDOUBLECLK) / 2 &&
                         std::abs(sp.y - lastDownPt_.y) <= GetSystemMetrics(SM_CYDOUBLECLK) / 2;
        tray_->mouse(*icon, dbl ? WM_LBUTTONDBLCLK : WM_LBUTTONDOWN, at);
        lastDownUid_ = dbl ? 0 : icon->uid; // третье нажатие — снова одиночное
        lastDownAt_ = now;
        lastDownPt_ = sp;
        break;
    }
    case WM_LBUTTONUP:
    case WM_RBUTTONUP: {
        const int idx = pressed_;
        const bool pin = pressedPin_;
        pressed_ = -1;
        pressedPin_ = false;
        invalidate();
        if (idx < 0 || idx >= (int)cells_.size() || !tray_) break;
        const TrayIcon* icon = tray_->find(cells_[idx].uid);
        if (!icon) break;
        if (pin) {
            if (cellAt(p) == idx && onPin) onPin(*icon);
            break;
        }
        // Отпускание уходит приложению всегда — нажатие ему уже отправлено (так же ведёт себя панель задач).
        // Окно не закрываем: если программа откроет окно или меню, сменится активное окно — тогда закроется само;
        // если ей нужен двойной клик — его можно сделать здесь же
        tray_->mouse(*icon, msg, anchorFor(cells_[idx]));
        if (onTrayRelease) onTrayRelease(*icon, msg == WM_RBUTTONUP);
        break;
    }
    }
}

} // namespace tahoe
