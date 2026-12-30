#include "platform/CaptureVisibility.h"
#include "ui/MenuPanel.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "core/Stats.h"
#include "render/Draw2D.h"
#include "render/Snapshot.h"

namespace tahoe {

namespace {
constexpr wchar_t kPanelClass[] = L"TahoeShell.MenuPanel";
}

LRESULT CALLBACK MenuPanel::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void MenuPanel::init(const Env& env) {
    env_ = env;
    opacity_.setEpsilon(0.002);
    env_.dev->d2d->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush_);
}

void MenuPanel::ensureWindow() {
    if (hwnd_) return;
    static bool registered = false;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = wndProc;
        wc.hInstance = inst;
        wc.lpszClassName = kPanelClass;
        RegisterClassExW(&wc);
        registered = true;
    }
    hwnd_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW |
                                WS_EX_NOACTIVATE,
                            kPanelClass, L"TahoeShell Menu", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, inst, nullptr);
    SetLayeredWindowAttributes(hwnd_, 0, 255, LWA_ALPHA);
    capture::protect(hwnd_);
    BOOL noTransitions = TRUE;
    DwmSetWindowAttribute(hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED, &noTransitions, sizeof(noTransitions));
}

void MenuPanel::destroy() {
    for (auto& [bg, region] : regions_) bg->removeRegion(region);
    backdrop_ = nullptr;
    surface_.destroy();
    if (hwnd_) DestroyWindow(hwnd_);
    hwnd_ = nullptr;
    regions_.clear();
}

void MenuPanel::markDirty() {
    dirty_ = true;
    if (env_.requestFrame) env_.requestFrame();
}

ID2D1Bitmap* MenuPanel::imageFor(ID2D1DeviceContext* d2d, const MenuImage& img) {
    auto it = images_.find(&img);
    if (it != images_.end()) return it->second.Get();
    ComPtr<ID2D1Bitmap> bmp;
    if (img.width > 0 && img.height > 0 && img.bgra.size() >= (size_t)img.width * img.height * 4)
        d2d->CreateBitmap(D2D1::SizeU(img.width, img.height), img.bgra.data(), img.width * 4,
                          D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &bmp);
    return images_.emplace(&img, bmp).first->second.Get();
}

void MenuPanel::layoutRows() {
    const auto& mt = env_.cfg->theme().menu;
    font_ = design().font(mt.fontSize, scale_);
    headerFont_ = design().font(mt.headerSize, scale_, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    hasIcons_ = false;
    for (auto& it : items_) hasIcons_ |= (!it.icon.empty() && design().symbolCode(it.icon) != 0) || it.dotColor.a > 0 || it.image;
    images_.clear(); // пункты сменились — картинки прежних не нужны
    textX_ = pt(hasIcons_ ? mt.textInsetIcons : mt.textInset);
    rows_.assign(items_.size(), Row{});
    // Высота строки дробная (23.4 pt) — копим точно, границы строк округляем до пикселя
    float yExact = pt(mt.paddingV);
    float maxTitle = 0, maxShortcut = 0;
    bool anySub = false;
    for (size_t i = 0; i < items_.size(); ++i) {
        auto& it = items_[i];
        auto& r = rows_[i];
        float h = it.separator ? pt(mt.separatorHeight) : it.search ? pt(mt.searchHeight) : pt(mt.itemHeight);
        r.y = std::round(yExact);
        yExact += h;
        r.h = std::round(yExact) - r.y;
        if (it.separator) continue;
        if (it.search) {
            // Поле поиска: набранное — как есть, пустое — серая подсказка «Поиск»
            r.title = it.title.empty() ? design().layout(font_, L"Поиск", 4000, r.h) : design().layoutRaw(font_, it.title, 4000, r.h);
            continue;
        }
        const Font& f = it.header ? headerFont_ : font_;
        r.title = it.raw ? design().layoutRaw(f, it.title, 4000, r.h) : design().layout(f, it.title, 4000, r.h);
        maxTitle = std::max(maxTitle, (it.raw ? design().measureRaw(f, it.title) : design().measure(f, it.title)) +
                                          (it.titleIcon.empty() ? 0 : pt(mt.titleIconAdvance)));
        if (!it.shortcut.empty()) {
            r.shortcut = design().layout(font_, it.shortcut, 4000, r.h);
            maxShortcut = std::max(maxShortcut, design().measure(font_, it.shortcut));
        }
        anySub |= it.hasSubmenu();
    }
    float y = std::round(yExact);
    // Сдвиг середины заглавных от середины строки — по нему ставятся значки и шевроны
    const float h0 = std::round(pt(mt.itemHeight));
    capY_ = design().capCenter(font_, h0) - h0 * 0.5f;
    height_ = y + pt(mt.paddingV);
    float right = maxShortcut > 0 ? pt(mt.shortcutGap) + maxShortcut : (anySub ? pt(mt.shortcutGap) : 0);
    width_ = std::max(pt(mt.minWidth), std::ceil(textX_ + maxTitle + right + pt(mt.rightInset)));
    width_ = std::ceil(width_);
    height_ = std::ceil(height_);
}

void MenuPanel::open(std::vector<MenuItem> items, POINT anchor, int flipRightX, const MonitorInfo& monitor, Backdrop* backdrop,
                     MenuPlace place,bool submenu) {
    ensureWindow();
    items_ = std::move(items);
    monitor_ = monitor;
    colorLayer_.setMonitor(*env_.dev, *env_.cfg, monitor.device);
    scale_ = env_.cfg->scaleFor(monitor.scale);
    highlight_ = -1;
    blinkDone_ = nullptr;
    layoutRows();

    const GlassStyle& gs = env_.cfg->menuGlass();
    margin_ = std::ceil((gs.shadowRadius * 2 + std::abs(gs.shadowOffsetY)) * scale_);
    int w = (int)width_, h = (int)height_;
    int x = anchor.x, y = anchor.y;
    if (place == MenuPlace::Above) {
        x = anchor.x - w / 2;
        y = anchor.y - h;
    } else if (place == MenuPlace::Right || place == MenuPlace::Left) {
        x = place == MenuPlace::Right ? anchor.x : anchor.x - w;
        y = anchor.y - h / 2;
    }
    const RECT& work = monitor.work;
    if (x + w > work.right) x = flipRightX!=INT_MIN ? std::min<LONG>(work.right,flipRightX)-w : work.right-w;
    x = std::max<int>(x, work.left);
    if (y + h > work.bottom && place != MenuPlace::Above) y = std::max<int>(work.top, work.bottom - h);
    if (place == MenuPlace::Right || place == MenuPlace::Left) y = std::max<int>(y, work.top);
    y = std::max<int>(y, monitor.rect.top);
    content_ = RECT{x, y, x + w, y + h};
    int m = (int)margin_;
    window_ = RECT{x - m, y - m, x + w + m, y + h + m};
    SetWindowPos(hwnd_, HWND_TOPMOST, window_.left, window_.top, window_.right - window_.left, window_.bottom - window_.top,
                 SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    if (!surface_.hwnd()) surface_.create(*env_.dev, hwnd_, window_.right - window_.left, window_.bottom - window_.top);
    else surface_.resize(window_.right - window_.left, window_.bottom - window_.top);

    // Область захвата фона под панелью
    if (backdrop_ && backdrop_ != backdrop && regions_.count(backdrop_)) backdrop_->setRegionRect(regions_[backdrop_], RECT{});
    backdrop_ = backdrop;
    if (backdrop_) {
        if (!regions_.count(backdrop_)) regions_[backdrop_] = backdrop_->addRegion([this] { markDirty(); });
        RECT rel = window_;
        OffsetRect(&rel, -monitor.rect.left, -monitor.rect.top);
        backdrop_->setRegionRect(regions_[backdrop_], rel);
        backdrop_->update();
    }

    const auto& spec=env_.cfg->motion();
    motionStyle_=windowMotionAllowed(spec.windowTransition.respectWindows)?motion::menu(spec.menu.style):motion::Menu::None;
    submenu_=submenu;
    const bool horizontal=submenu || place==MenuPlace::Left || place==MenuPlace::Right;
    pivotX_=float(anchor.x-window_.left);
    pivotY_=float(anchor.y-window_.top);
    side_=horizontal ? (x+w/2>anchor.x?-1:1) : (y+h/2>anchor.y?-1:1);
    if (horizontal) pivotX_=float(side_<0?m:m+w);
    if (place==MenuPlace::Right || place==MenuPlace::Left) submenu_=true;
    const double start=visible() && IsWindowVisible(hwnd_) ? clamp01(opacity_.value()) : 0;
    open_=true;
    if (motionStyle_==motion::Menu::None) opacity_.snap(1);
    else {
        opacity_.snap(start);
        opacity_.setTarget(1,spec.menu.open);
    }
    // [M] flicker-scan: на экран — только со своим первым кадром. Закрытое сразу (выбрали пункт) меню прячется с прошлой
    // картинкой в полную непрозрачность, после смены размера поверхность пуста — композитор успевал показать это кадром
    // раньше нового: при открытии мелькало прошлое меню с подсвеченным пунктом
    if (IsWindowVisible(hwnd_)) ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    else showPending_ = true;
    markDirty();
}

void MenuPanel::replace(std::vector<MenuItem> items, POINT anchor, int flipRightX) {
    const bool shown = open_;
    open(std::move(items), anchor, flipRightX, monitor_, backdrop_,MenuPlace::Below,submenu_);
    if (shown) opacity_.snap(1);
}

void MenuPanel::conceal() {
    if (hwnd_ && IsWindowVisible(hwnd_)) ShowWindow(hwnd_,SW_HIDE);
    if (backdrop_ && regions_.count(backdrop_)) backdrop_->setRegionRect(regions_[backdrop_],RECT{});
    images_.clear();
    if (uint64_t(surface_.width())*surface_.height()>256*1024) surface_.resize(1,1);
}

void MenuPanel::close(bool animated) {
    if (!open_ && !visible()) return;
    open_ = false;
    showPending_ = false;
    blinkDone_ = nullptr;
    if (animated && motionStyle_!=motion::Menu::None && IsWindowVisible(hwnd_)) {
        opacity_.setTarget(0,env_.cfg->motion().menu.close);
    } else {
        opacity_.snap(0);
        conceal();
    }
    markDirty();
}

int MenuPanel::itemAt(POINT p) const {
    if (!open_ || !contains(p)) return -1;
    float y = (float)(p.y - content_.top);
    for (size_t i = 0; i < rows_.size(); ++i)
        if (y >= rows_[i].y && y < rows_[i].y + rows_[i].h) return items_[i].separator || items_[i].header || items_[i].search ? -1 : (int)i;
    return -1;
}

RECT MenuPanel::itemScreenRect(int index) const {
    if (index < 0 || index >= (int)rows_.size()) return content_;
    return RECT{content_.left, content_.top + (LONG)rows_[index].y, content_.right,
                content_.top + (LONG)(rows_[index].y + rows_[index].h)};
}

void MenuPanel::setHighlight(int index) {
    if (index >= 0 && (index >= (int)items_.size() || items_[index].separator || items_[index].header || items_[index].search)) index = -1;
    if (index == highlight_) return;
    highlight_ = index;
    markDirty();
}

int MenuPanel::moveHighlight(int direction) {
    int n = (int)items_.size();
    if (n == 0) return -1;
    int i = highlight_;
    for (int step = 0; step < n; ++step) {
        i = i < 0 ? (direction > 0 ? 0 : n - 1) : (i + direction + n) % n;
        if (items_[i].selectable()) {
            setHighlight(i);
            return i;
        }
    }
    return highlight_;
}

int MenuPanel::findPrefix(const std::wstring& prefix) const {
    if (prefix.empty()) return -1;
    for (int i = 0; i < (int)items_.size(); ++i) {
        if (!items_[i].selectable()) continue;
        const std::wstring title = items_[i].raw ? items_[i].title : lang::tr(items_[i].title); // ищется то, что видно
        if (title.size() >= prefix.size() &&
            CompareStringEx(LOCALE_NAME_USER_DEFAULT, NORM_IGNORECASE, title.c_str(), (int)prefix.size(), prefix.c_str(), (int)prefix.size(),
                            nullptr, nullptr, 0) == CSTR_EQUAL)
            return i;
    }
    return -1;
}

void MenuPanel::blink(std::function<void()> done) {
    blinkDone_ = std::move(done);
    blinkTime_ = 0;
    markDirty();
}

bool MenuPanel::tick(double dt) {
    bool anim = opacity_.step(dt);
    if (blinkDone_) {
        blinkTime_ += dt;
        anim = true;
        if (motionStyle_==motion::Menu::None || blinkTime_>=env_.cfg->motion().menu.blink*2) {
            auto done = std::move(blinkDone_);
            blinkDone_ = nullptr;
            done();
        }
    }
    if (!open_ && opacity_.resting() && opacity_.value() <= 0.002 && hwnd_ && IsWindowVisible(hwnd_)) {
        conceal();
    }
    if (anim) dirty_ = true;
    return anim;
}

void MenuPanel::render() {
    if (!dirty_ || !hwnd_ || !surface_.hwnd() || (!IsWindowVisible(hwnd_) && !showPending_)) {
        dirty_ = false;
        return;
    }
    if (!surface_.ready()) return;
    dirty_ = false;
    ++g_stats.panelRenders;
    const auto& theme = env_.cfg->theme();
    const auto& mt = theme.menu;
    const Palette& pal = env_.cfg->palette();
    const GlassStyle& gs = env_.cfg->menuGlass();
    auto* d2d = env_.dev->d2d.Get();
    const UINT W = surface_.width(), H = surface_.height();
    const float a = (float)clamp01(opacity_.value());
    const auto pose=motion::menuPose(motionStyle_,a,submenu_,side_,pivotX_,pivotY_,float(W),float(H),scale_,env_.cfg->motion().effects);
    surface_.setAppearance(pose.scale,1,pose.dy,-1,pose.dx);

    ID3D11RenderTargetView* rtv = surface_.beginFrame();
    BackdropView bg;
    if (backdrop_ && regions_.count(backdrop_)) {
        int r = regions_[backdrop_];
        SIZE s = backdrop_->regionSize(r);
        bg = BackdropView{backdrop_->regionSrv(r), (UINT)s.cx, (UINT)s.cy, 0, 0};
    }
    GlassShape shape;
    shape.rect = RectF{margin_, margin_, width_, height_};
    shape.radius = pt(mt.cornerRadius);
    shape.cornerExponent = env_.cfg->theme().cornerExponent;
    shape.opacity = a;
    env_.glass->draw(rtv, W, H, bg, gs, shape, scale_, GlassDebug::Off);

    colorLayer_.begin(d2d, surface_.d2dTarget());
    d2d->SetTransform(D2D1::Matrix3x2F::Translation(margin_, margin_));
    auto color = [&](Color c) {
        c.a *= a;
        brush_->SetColor(toD2D(c));
        return brush_.Get();
    };
    // Мигание: в первой половине подсветка выключена, во второй — включена
    bool showHighlight = !blinkDone_ || blinkTime_ >= env_.cfg->motion().menu.blink;
    for (size_t i = 0; i < items_.size(); ++i) {
        const auto& it = items_[i];
        const auto& r = rows_[i];
        if (it.separator) {
            float y = std::floor(r.y + r.h * 0.5f);
            d2d->FillRectangle(D2D1::RectF(pt(mt.separatorInset), y, width_ - pt(mt.separatorInset), y + std::max(1.0f, scale_)),
                               color(pal.menuSeparator));
            continue;
        }
        if (it.header) {
            if (r.title) d2d->DrawTextLayout(D2D1::Point2F(textX_, r.y), r.title.Get(), color(pal.menuDisabled));
            continue;
        }
        if (it.search) {
            // [≈] поле поиска «Справки»: скруглённая плашка во всю ширину, лупа на месте значков, курсор ввода после текста
            const float fh = pt(mt.searchFieldHeight), inset = pt(mt.highlightInset), top = r.y + (r.h - fh) * 0.5f;
            const float rad = pt(mt.searchFieldRadius);
            d2d->FillRoundedRectangle(D2D1_ROUNDED_RECT{D2D1::RectF(inset, top, width_ - inset, top + fh), rad, rad}, color(pal.menuSeparator));
            const float cy = r.y + r.h * 0.5f + capY_;
            design().drawSymbol(d2d, "magnifyingglass", D2D1::Point2F(pt(mt.iconCenter), cy), pt(mt.iconSize), color(pal.menuSecondary));
            if (r.title) d2d->DrawTextLayout(D2D1::Point2F(textX_, r.y), r.title.Get(), color(it.title.empty() ? pal.menuDisabled : pal.menuText));
            const float caret = textX_ + (it.title.empty() ? 0 : design().measureRaw(font_, it.title)) + pt(1);
            d2d->FillRectangle(D2D1::RectF(caret, top + pt(4), caret + std::max(1.0f, scale_), top + fh - pt(4)), color(pal.accent));
            continue;
        }
        bool hl = (int)i == highlight_ && it.enabled && showHighlight;
        if (hl) {
            float inset = pt(mt.highlightInset);
            D2D1_ROUNDED_RECT rr{D2D1::RectF(inset, r.y, width_ - inset, r.y + r.h), pt(mt.highlightRadius), pt(mt.highlightRadius)};
            d2d->FillRoundedRectangle(rr, color(pal.menuHighlight));
        }
        Color text = !it.enabled ? pal.menuDisabled : hl ? pal.accentText : pal.menuText;
        Color secondary = !it.enabled ? pal.menuDisabled : hl ? pal.accentText : pal.menuSecondary;
        const float cy = r.y + r.h * 0.5f + capY_;
        if (it.checked || it.diamond) {
            // Со значками галочка встаёт на место значка, без них — в свою колонку
            float cx = hasIcons_ && it.icon.empty() && it.dotColor.a <= 0 ? pt(mt.iconCenter) : pt(mt.checkCenter);
            design().drawSymbol(d2d, it.checked ? "checkmark" : "diamond", D2D1::Point2F(cx, cy), pt(mt.iconSize), color(text),
                                it.checked ? DWRITE_FONT_WEIGHT_MEDIUM : DWRITE_FONT_WEIGHT_REGULAR);
        }
        if (it.dotColor.a > 0) {
            // Кружок цвета на месте значка (меню цветов) — с тонким контуром, светлый цвет не теряется на светлом стекле
            const float rr = pt(mt.iconSize) * 0.62f;
            Color dc = it.dotColor;
            if (!it.enabled) dc.a *= 0.4f;
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(pt(mt.iconCenter), r.y + r.h * 0.5f), rr, rr), color(dc));
            d2d->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(pt(mt.iconCenter), r.y + r.h * 0.5f), rr, rr), color(Color{0, 0, 0, 0.12f}),
                             std::max(1.0f, pt(0.5f)));
        }
        if (it.image) {
            // Значок программы / документа — в колонке значков, по середине строки (не по заглавным: картинка квадратная)
            if (ID2D1Bitmap* bmp = imageFor(d2d, *it.image)) {
                const float s = pt(mt.imageSize), cx = pt(mt.iconCenter), my = r.y + r.h * 0.5f;
                d2d->DrawBitmap(bmp, D2D1::RectF(cx - s / 2, my - s / 2, cx + s / 2, my + s / 2), it.enabled ? a : a * 0.45f,
                                D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr);
            }
        } else if (!it.icon.empty()) {
            design().drawSymbol(d2d, it.icon, D2D1::Point2F(pt(mt.iconCenter), cy), pt(mt.iconSize), color(text));
        }
        float titleX = textX_;
        if (!it.titleIcon.empty()) {
            design().drawSymbol(d2d, it.titleIcon, D2D1::Point2F(textX_ + pt(mt.titleIconCenter), cy), pt(mt.iconSize), color(text));
            titleX += pt(mt.titleIconAdvance);
        }
        if (r.title) d2d->DrawTextLayout(D2D1::Point2F(titleX, r.y), r.title.Get(), color(text));
        if (it.hasSubmenu()) {
            // Шеврон подменю — символ chevron.right по правому краю колонки сочетаний
            D2D1_SIZE_F cs = design().symbolSize("chevron.right", pt(mt.iconSize), DWRITE_FONT_WEIGHT_SEMI_BOLD);
            design().drawSymbol(d2d, "chevron.right", D2D1::Point2F(width_ - pt(mt.rightInset) - cs.width * 0.5f, cy), pt(mt.iconSize),
                                color(secondary.a > 0 ? text : secondary), DWRITE_FONT_WEIGHT_SEMI_BOLD);
        } else if (r.shortcut) {
            float w = design().measure(font_, it.shortcut);
            d2d->DrawTextLayout(D2D1::Point2F(width_ - pt(mt.rightInset) - w, r.y), r.shortcut.Get(), color(secondary));
        }
    }
    colorLayer_.end(d2d, surface_.d2dTarget());
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    d2d->SetTarget(nullptr);
    if (!snapshotPath_.empty()) {
        ComPtr<ID3D11Resource> res;
        rtv->GetResource(&res);
        ComPtr<ID3D11Texture2D> tex;
        res.As(&tex);
        ID3D11Texture2D* bgTex = backdrop_ && regions_.count(backdrop_) ? backdrop_->regionTexture(regions_[backdrop_]) : nullptr;
        saveCompositePng(*env_.dev, tex.Get(), bgTex, snapshotPath_);
        snapshotPath_.clear();
        if (snapshotDone_) {
            auto done = std::move(snapshotDone_);
            snapshotDone_ = nullptr;
            done();
        }
    }
    surface_.present();
    if (showPending_) {
        showPending_ = false; // первый кадр отдан композитору — теперь окно на экран
        ShowWindow(hwnd_, SW_SHOWNOACTIVATE);
    }
}

} // namespace tahoe
