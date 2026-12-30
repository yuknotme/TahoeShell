#include "platform/CaptureVisibility.h"
#include "platform/WindowCapture.h"
#include "ui/GlassPopup.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "platform/InputHooks.h"
#include "render/Snapshot.h"

namespace tahoe {

namespace {
constexpr wchar_t kVisualClass[] = L"TahoeShell.PopupVisual";
constexpr wchar_t kHitClass[] = L"TahoeShell.PopupInput";
std::vector<GlassPopup*> g_openPopups;
}

std::function<void(HWND)> GlassPopup::onPictureShown;

LRESULT CALLBACK GlassPopup::visualProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK GlassPopup::hitProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto self = reinterpret_cast<GlassPopup*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self || self->hit_ != hwnd) return DefWindowProcW(hwnd, msg, wp, lp);
    switch (msg) {
    case WM_MOUSEACTIVATE:
        return self->windowMode || self->takesFocus ? MA_ACTIVATE : MA_NOACTIVATE;
    case WM_CLOSE:
        self->hide(false);
        return 0;
    case WM_WINDOWPOSCHANGED:
        if (self->open_ && self->windowMode && self->env_.relocate && !IsIconic(hwnd)) {
            const auto* pos = reinterpret_cast<const WINDOWPOS*>(lp);
            if (!(pos->flags & SWP_NOMOVE) && (pos->x != self->window_.left || pos->y != self->window_.top)) {
                // Win+Shift+стрелка перемещает только окно ввода. Картинку и фон переносим в кадре.
                self->systemMove_ = true;
                self->invalidate();
            }
        }
        break;
    case WM_SIZE:
        if (wp == SIZE_RESTORED && self->systemMove_) self->invalidate();
        break;
    case WM_ACTIVATE:
        self->onActivated(LOWORD(wp) != WA_INACTIVE);
        // Окно с вводом (Spotlight) закрывается, когда фокус уходит в другую программу
        if (self->takesFocus && self->hideOnDeactivate && LOWORD(wp) == WA_INACTIVE && self->open_) self->hide(true);
        break;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_CHAR:
        if (self->onKeyMsg(msg, wp)) return 0;
        if (msg == WM_KEYDOWN) self->onMouse(WM_KEYDOWN, POINT{(LONG)wp, 0});
        if (msg == WM_SYSKEYDOWN) break;
        return 0;
    case WM_TIMER:
        if (wp==trimTimer) self->trimHidden();
        else self->onTimer(wp);
        return 0;
    case WM_SETCURSOR:
        if (LOWORD(lp) == HTCLIENT) {
            POINT c;
            GetCursorPos(&c);
            ScreenToClient(hwnd, &c);
            if (LPCWSTR id = self->cursorAt(POINT{c.x - (LONG)self->margin_, c.y - (LONG)self->margin_})) {
                SetCursor(LoadCursorW(nullptr, id));
                return TRUE;
            }
        }
        break;
    case WM_MOUSELEAVE:
        self->trackingLeave_ = false;
        // Пока кнопка зажата (мышь захвачена) — не трогаем: окно ещё следит за перетаскиванием
        if (GetCapture() != hwnd) self->onMouse(WM_MOUSELEAVE, POINT{-1, -1});
        return 0;
    case WM_CAPTURECHANGED:
        // Захват ушёл к другому окну или снят: без этого после Win / Alt+Tab / UAC посреди перетаскивания
        // WM_LBUTTONUP не приходил, и окно потом ездило за курсором без нажатой кнопки
        if ((HWND)lp != hwnd) self->onCaptureLost();
        return 0;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN:
        SetCapture(hwnd);
        [[fallthrough]];
    case WM_MOUSEMOVE:
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
    case WM_MOUSEWHEEL:
    case WM_MOUSEHWHEEL: {
        if (msg == WM_MOUSEMOVE && !self->trackingLeave_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd, 0};
            self->trackingLeave_ = TrackMouseEvent(&tme) != FALSE;
        }
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL) ScreenToClient(hwnd, &p);
        p.x -= (LONG)self->margin_;
        p.y -= (LONG)self->margin_;
        if (msg == WM_MOUSEWHEEL || msg == WM_MOUSEHWHEEL) {
            // колесо: onMouse получает дельту в x (точку курсора окно узнает само)
            self->onMouse(msg, POINT{GET_WHEEL_DELTA_WPARAM(wp), 0});
        } else {
            self->onMouse(msg, p);
        }
        if ((msg == WM_LBUTTONUP || msg == WM_RBUTTONUP) && GetCapture() == hwnd) {
            ReleaseCapture();
            // Кнопку отпустили уже за пределами окна — подсветка наведения гаснет
            POINT c;
            if (GetCursorPos(&c) && WindowFromPoint(c) != hwnd) self->onMouse(WM_MOUSELEAVE, POINT{-1, -1});
        }
        return 0;
    }
    }
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void GlassPopup::onGlobalMouse(WPARAM msg, POINT pt) {
    if (msg != WM_LBUTTONDOWN && msg != WM_RBUTTONDOWN) return;
    auto open = g_openPopups;
    for (GlassPopup* p : open) {
        if (!p->open_ || !p->dismissOnOutsideClick) continue;
        if (PtInRect(&p->content_, pt) || PtInRect(&p->ignoreClickRect, pt)) continue;
        if (p->keepOpenAt && p->keepOpenAt(pt)) continue;
        p->hide(true); // клик мимо закрывает и проходит дальше
    }
}

void GlassPopup::updateWatch() {
    bool any = false;
    for (GlassPopup* p : g_openPopups) any |= p->open_ && p->dismissOnOutsideClick;
    InputHooks::get().setPopupWatch(any);
}

void GlassPopup::init(const Env& env) {
    env_ = env;
    appear_.setEpsilon(0.002);
    env_.dev->d2d->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush_);
}

void GlassPopup::ensureWindows() {
    if (visual_) return;
    static bool registered = false;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = visualProc;
        wc.hInstance = inst;
        wc.lpszClassName = kVisualClass;
        RegisterClassExW(&wc);
        wc.lpfnWndProc = hitProc;
        wc.lpszClassName = kHitClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        registered = true;
    }
    if (windowMode) {
        // Окно ввода — обычное окно приложения; визуальное принадлежит ему и ездит вместе с ним
        hit_ = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_APPWINDOW, kHitClass, (windowTitleRaw ? windowTitle : lang::tr(windowTitle)).c_str(), WS_POPUP | WS_MINIMIZEBOX, 0, 0, 1, 1,
                               nullptr, nullptr, inst, this);
        visual_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE,
                                  kVisualClass, L"", WS_POPUP, 0, 0, 1, 1, hit_, nullptr, inst, this);
        // Окно ввода пустое (картинка — у визуального): «Джинн», миниатюра в Dock и стекло под окнами снимают визуальное
        // (platform/WindowCapture, свойство kVisualWindowProp)
        SetPropW(hit_, kVisualWindowProp, visual_);
    } else {
        const DWORD common = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP;
        visual_ = CreateWindowExW(common | WS_EX_LAYERED | WS_EX_TRANSPARENT, kVisualClass, L"", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, inst, this);
        // Окно ввода с клавиатурой должно уметь становиться активным
        const DWORD hitEx = takesFocus ? (common & ~WS_EX_NOACTIVATE) : common;
        hit_ = CreateWindowExW(hitEx, kHitClass, (windowTitleRaw ? windowTitle : lang::tr(windowTitle)).c_str(), WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, inst, this);
    }
    SetLayeredWindowAttributes(visual_, 0, 255, LWA_ALPHA);
    for (HWND w : {visual_, hit_}) {
        capture::protect(w);
        BOOL noTransitions = TRUE;
        DwmSetWindowAttribute(w, DWMWA_TRANSITIONS_FORCEDISABLED, &noTransitions, sizeof(noTransitions));
    }
}

void GlassPopup::destroy() {
    hide(false);
    for (auto& [bg, region] : regions_) bg->removeRegion(region);
    backdrop_ = nullptr;
    surface_.destroy();
    releaseLayers();
    trackingLeave_ = false;
    systemMove_ = false;
    if (hit_) {
        KillTimer(hit_,trimTimer);
        for (const wchar_t* prop : {kVisualWindowProp, kVisualMarginProp, kCornerRadiusProp, kCornerExponentProp}) RemovePropW(hit_, prop);
    }
    for (HWND w : {visual_, hit_})
        if (w) DestroyWindow(w);
    visual_ = hit_ = nullptr;
    regions_.clear();
}

void GlassPopup::trimLater() {
    // Keep a quick reopen cheap, reclaim full-screen layers after dismissal.
    if (!open_ && hit_ && uint64_t(surface_.width())*surface_.height()>=128*1024 &&
        !SetTimer(hit_,trimTimer,1500,nullptr)) trimHidden();
}

void GlassPopup::trimHidden() {
    if (hit_) KillTimer(hit_,trimTimer);
    if (open_ || showPending_ || !visual_ || IsWindowVisible(visual_) || !surface_.hwnd()) return;
    releaseLayers();
    surface_.setColorManagement(nullptr);
    surface_.resize(1,1);
}

void GlassPopup::releaseLayers() {
    displayTxOn_=false;
    cmDevice_.clear();
    cmInverse_.Reset();
    bgFlat_.Reset();
    bgOut_.Reset();
    bgMip_.Reset();
    bgFlatBitmap_.Reset();
    bgOutBitmap_.Reset();
    bgMipSrv_.Reset();
    contentColor_ = {};
}

void GlassPopup::invalidate() {
    dirty_ = true;
    if (env_.requestFrame) env_.requestFrame();
}

void GlassPopup::show(const RECT& content, const MonitorInfo& monitor, Backdrop* backdrop) {
    ensureWindows();
    if (hit_) KillTimer(hit_,trimTimer);
    monitor_ = monitor;
    scale_ = env_.cfg->scaleFor(monitor.scale);
    // Поле под тень — по самой большой тени из стилей, которыми рисуют всплывающие окна
    const GlassStyle& gs = env_.cfg->controlGlass();
    const GlassStyle& ms = env_.cfg->menuGlass();
    margin_ = std::ceil((std::max(gs.shadowRadius * 2 + std::abs(gs.shadowOffsetY), ms.shadowRadius * 2 + std::abs(ms.shadowOffsetY)) + 6) * scale_);
    margin_ = std::max(margin_, std::ceil(shadowExtentPt() * scale_));
    content_ = content;
    int m = (int)margin_;
    if (windowMode && hit_) SetPropW(hit_, kVisualMarginProp, (HANDLE)(INT_PTR)m); // «Джинн» и миниатюра — без поля под тень
    window_ = RECT{content.left - m, content.top - m, content.right + m, content.bottom + m};
    int w = window_.right - window_.left, h = window_.bottom - window_.top;
    for (HWND hw : {visual_, hit_})
        SetWindowPos(hw, windowMode ? nullptr : HWND_TOPMOST, window_.left, window_.top, w, h,
                     SWP_NOACTIVATE | SWP_NOOWNERZORDER | (windowMode ? SWP_NOZORDER : 0));
    if (!surface_.hwnd()) surface_.create(*env_.dev, visual_, w, h);
    else surface_.resize(w, h);
    if (colorManaged && monitor.device != cmDevice_) {
        cmDevice_ = monitor.device;
        cmInverse_ = makeColorManagement(*env_.dev, *env_.cfg, monitor.device, true);
        if (vibrantDisplay) {
            displayTxOn_ = cmInverse_ && makeDisplayTransform(*env_.cfg, monitor.device, displayTx_);
            surface_.setColorManagement(cmInverse_ && !displayTxOn_ ? makeColorManagement(*env_.dev, *env_.cfg, monitor.device) : nullptr);
            contentColor_.setMonitor(*env_.dev, *env_.cfg, monitor.device);
        } else {
            surface_.setColorManagement(makeColorManagement(*env_.dev, *env_.cfg, monitor.device));
        }
    } else if (!colorManaged) {
        contentColor_.setMonitor(*env_.dev, *env_.cfg, monitor.device);
    }

    if (backdrop_ && backdrop_ != backdrop && regions_.count(backdrop_)) backdrop_->setRegionRect(regions_[backdrop_], RECT{});
    backdrop_ = backdrop;
    if (backdrop_) {
        if (!regions_.count(backdrop_)) regions_[backdrop_] = backdrop_->addRegion([this] { backdropChanged(); });
        RECT rel = window_;
        OffsetRect(&rel, -monitor.rect.left, -monitor.rect.top);
        backdrop_->setRegionRect(regions_[backdrop_], rel);
        backdrop_->update();
    }
    lastRects_.clear();
    updateHitRegion();
    if (!open_) {
        open_ = true;
        if (windowMotionAllowed(env_.cfg->motion().windowTransition.respectWindows))
            appear_.setTarget(1.0,openSpring?*openSpring:env_.cfg->motion().controlCenter.open);
        else appear_.snap(1);
        if (composedScale > 0) {
            // Окно ещё не показано: композитор сразу получит его невидимым, а не прошлым кадром в полный размер
            composedStage_ = 0;
            composedWait_ = 0;
            composedShown_ = -1;
            showComposedAppear();
        }
        g_openPopups.push_back(this);
        updateWatch();
    }
    // Окно картинки — на экран только со своим первым кадром: в поверхности ещё прошлый (окно спрятали сразу, без анимации, —
    // в полную непрозрачность) или пусто после смены размера, и композитор успевал вывести его — кадр «мигания» [M]
    // flicker-scan. У окон с непрозрачностью композитора (composedScale) прошлый кадр и так невидим
    if (IsWindowVisible(visual_) || composedScale > 0) ShowWindow(visual_, SW_SHOWNOACTIVATE);
    else showPending_ = true;
    if ((windowMode || takesFocus) && activateOnShow) {
        ShowWindow(hit_, SW_SHOW);
        SetForegroundWindow(hit_);
        SetFocus(hit_);
    } else {
        ShowWindow(hit_, SW_SHOWNOACTIVATE);
    }
    invalidate();
}

void GlassPopup::raise() {
    if (windowMode) return;
    for (HWND hw : {visual_, hit_})
        if (hw && IsWindowVisible(hw)) SetWindowPos(hw, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void GlassPopup::relocate(const MonitorInfo& monitor, Backdrop* backdrop, std::optional<POINT> cursor) {
    if (!open_ || IsRectEmpty(&content_) || IsRectEmpty(&monitor.work)) return;
    if (windowMode && IsIconic(hit_)) {
        systemMove_ = true; // пересчитаем после восстановления, не разворачиваем окно при смене разрешения
        return;
    }
    const float w = (float)(content_.right - content_.left), h = (float)(content_.bottom - content_.top);
    // Размер обычного окна — в точках. У закреплённого снимка 100 % означает пиксель в пиксель.
    const float factor = windowMode ? env_.cfg->scaleFor(monitor.scale) / std::max(0.01f, scale_)
                                   : (cursor ? 1.0f : std::min({1.0f, (monitor.work.right - monitor.work.left) / w,
                                                           (monitor.work.bottom - monitor.work.top) / h}));
    RECT target = fitToWorkArea(content_, monitor.work, factor);
    if (cursor) {
        const LONG x = cursor->x - std::lround((cursor->x - content_.left) * factor);
        const LONG y = cursor->y - std::lround((cursor->y - content_.top) * factor);
        if (!windowMode) target = content_;
        OffsetRect(&target, x - target.left, y - target.top);
    }
    const bool activate = activateOnShow;
    activateOnShow = false;
    show(target, monitor, backdrop);
    onRelocated(backdrop);
    updateHitRegion();
    activateOnShow = activate;
    systemMove_ = false;
}

void GlassPopup::moveBy(int dx, int dy, std::optional<POINT> cursor) {
    OffsetRect(&window_, dx, dy);
    OffsetRect(&content_, dx, dy);
    if (cursor && env_.relocate) {
        const HMONITOR at = MonitorFromPoint(*cursor, MONITOR_DEFAULTTONEAREST);
        if (at && at != monitor_.handle && env_.relocate(*this, at, cursor)) return;
    }
    for (HWND hw : {visual_, hit_}) SetWindowPos(hw, nullptr, window_.left, window_.top, 0, 0, SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
    if (backdrop_ && regions_.count(backdrop_)) {
        RECT rel = window_;
        OffsetRect(&rel, -monitor_.rect.left, -monitor_.rect.top);
        backdrop_->setRegionRect(regions_[backdrop_], rel);
        backdrop_->update();
    }
}

void GlassPopup::hide(bool animated) {
    if (!open_) return;
    open_ = false;
    showPending_ = false;
    onHide();
    g_openPopups.erase(std::remove(g_openPopups.begin(), g_openPopups.end(), this), g_openPopups.end());
    updateWatch();
    if (hit_) ShowWindow(hit_, SW_HIDE);
    if (GetCapture() == hit_) ReleaseCapture();
    if (animated && visual_ && IsWindowVisible(visual_) && windowMotionAllowed(env_.cfg->motion().windowTransition.respectWindows)) {
        appear_.setTarget(0.0, closeSpring ? *closeSpring : env_.cfg->motion().controlCenter.close);
    } else {
        // Сразу и без анимации: окно прячется тут же, а не в следующем кадре — его может тут же открыть снова в другом месте
        // и размере (Пункт управления ↔ меню элемента строки меню), и прежний кадр не должен мелькнуть там
        appear_.snap(0);
        if (visual_) ShowWindow(visual_, SW_HIDE);
        if (backdrop_ && regions_.count(backdrop_)) backdrop_->setRegionRect(regions_[backdrop_], RECT{});
        trimLater();
    }
    invalidate();
    if (onHidden) onHidden();
}

void GlassPopup::updateHitRegion() {
    if (!hit_) return;
    std::vector<RECT> rects = hitRects();
    for (auto& r : rects) OffsetRect(&r, (int)margin_, (int)margin_);
    if (rects.size() == lastRects_.size() &&
        std::equal(rects.begin(), rects.end(), lastRects_.begin(), [](const RECT& a, const RECT& b) { return EqualRect(&a, &b); }))
        return;
    lastRects_ = rects;
    HRGN rgn = CreateRectRgn(0, 0, 0, 0);
    for (auto& r : rects) {
        HRGN one = CreateRectRgnIndirect(&r);
        CombineRgn(rgn, rgn, one, RGN_OR);
        DeleteObject(one);
    }
    SetWindowRgn(hit_, rgn, FALSE);
}

void GlassPopup::glassShape(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, const GlassStyle& style, RectF r,
                            float radius, float opacity, float lensScale, const GlassGlow* glow, const RectF* clip, const GlassBlobs* blobs) {
    GlassShape s;
    s.rect = RectF{r.x + margin_, r.y + margin_, r.w, r.h};
    if (clip) {
        s.clip = RECT{(LONG)std::floor(clip->x + margin_), (LONG)std::floor(clip->y + margin_), (LONG)std::ceil(clip->right() + margin_),
                      (LONG)std::ceil(clip->bottom() + margin_)};
        if (s.clip.right <= s.clip.left || s.clip.bottom <= s.clip.top) return;
    }
    s.radius = radius;
    // Скруглённый прямоугольник — «непрерывный» угол Tahoe, капсула и круг — полуокружность. Между ними —
    // плавно: капсула Spotlight раскрывается в панель без скачка формы
    const float halfMin = std::max(1.0f, std::min(r.w, r.h) * 0.5f);
    const float capsule = std::clamp((radius / halfMin - 0.84f) / 0.16f, 0.0f, 1.0f);
    const float n = cornerExponent_ > 0 ? cornerExponent_ : env_.cfg->theme().cornerExponent;
    s.cornerExponent = n + (2.0f - n) * capsule;
    s.opacity = opacity;
    // Появление стекла — нарастанием линзы, а не только прозрачностью [A]
    s.refractionOverride = style.refraction * lensScale;
    if (glow && glow->amount > 0.001f) {
        s.glowX = glow->x + margin_;
        s.glowY = glow->y + margin_;
        s.glowRadius = glow->radius;
        s.glow = glow->amount * opacity;
    }
    if (vibrantDisplay && displayTxOn_) s.toDisplay = &displayTx_;
    if (shapeClip_.mode != 0) {
        s.clipRect = RectF{shapeClip_.r.x + margin_, shapeClip_.r.y + margin_, shapeClip_.r.w, shapeClip_.r.h};
        s.clipRadius = shapeClip_.radius;
        s.clipExponent = shapeClip_.exponent;
        s.clipFeather = shapeClip_.feather;
        s.clipMode = shapeClip_.mode;
    }
    if (blobs) {
        s.blobCount = std::min(blobs->count, 4);
        for (int i = 0; i < s.blobCount; ++i) {
            s.blobs[i] = blobs->blob[i];
            s.blobs[i].x += margin_;
            s.blobs[i].y += margin_;
        }
        s.ellipse = blobs->ellipse;
    }
    env_.glass->draw(rtv, w, h, bg, style, s, scale_, GlassDebug::Off);
}

void GlassPopup::blurLayer(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, RectF r, float radius, float blurPt,
                           float feather, float opacity) {
    if (opacity <= 0.002f || r.w <= 0 || r.h <= 0) return;
    GlassStyle st; // только размытие: без тинта, материала, линзы, кромки, контура и тени
    st.tint = Color{0, 0, 0, 0};
    st.saturation = 1;
    st.blur = blurPt;
    st.refraction = 0;
    st.specular = st.rim = st.innerLine = st.innerGlow = 0;
    st.outline = Color{0, 0, 0, 0};
    st.shadowOpacity = st.shadowRadius = st.shadowOffsetY = 0;
    st.adaptAmount = st.adaptAmountDark = 0;
    GlassShape s;
    s.rect = RectF{r.x + margin_, r.y + margin_, r.w, r.h};
    s.radius = radius;
    s.cornerExponent = 2;
    s.opacity = opacity;
    s.feather = feather;
    env_.glass->draw(rtv, w, h, bg, st, s, scale_, GlassDebug::Off);
}

void GlassPopup::showComposedAppear() {
    const float a = (float)clamp01(appear_.value());
    if (a == composedShown_) return;
    composedShown_ = a;
    surface_.setAppearance(composedScale + (1.0f - composedScale) * a, a);
}

bool GlassPopup::tick(double dt) {
    if (systemMove_ && open_ && !IsIconic(hit_) && env_.relocate) {
        systemMove_ = false;
        RECT r{};
        if (GetWindowRect(hit_, &r)) {
            OffsetRect(&content_, r.left - window_.left, r.top - window_.top);
            env_.relocate(*this, MonitorFromRect(&content_, MONITOR_DEFAULTTONEAREST), std::nullopt);
        }
    }
    double appearDt = dt;
    if (composedScale > 0 && open_ && composedStage_ < 2) {
        // Первый кадр такого окна рисуется долго (раскладка, всё стекло): отсчёт — от него, иначе пружина проскочит начало.
        // Кадр не вышел (устройство занято) — окно всё равно появится
        composedWait_ += dt;
        if (composedStage_ == 0 && composedWait_ > kComposedWait) composedStage_ = 1;
        appearDt = composedStage_ == 0 ? 0 : std::min(dt, 1.0 / 240);
        if (composedStage_ == 1) composedStage_ = 2;
    }
    const bool moved = appear_.step(appearDt);
    const bool content = tickContent(dt);
    if (composedScale > 0) showComposedAppear();
    if (!open_ && appear_.resting() && appear_.value() <= 0.002 && visual_ && IsWindowVisible(visual_)) {
        ShowWindow(visual_, SW_HIDE);
        if (backdrop_ && regions_.count(backdrop_)) backdrop_->setRegionRect(regions_[backdrop_], RECT{});
        trimLater();
    }
    if (content || (moved && composedScale <= 0)) dirty_ = true;
    return surface_.tickThemeFade(dt) || moved || content;
}

void GlassPopup::render() {
    if (!dirty_) return;
    if (!visual_ || !surface_.hwnd() || (!IsWindowVisible(visual_) && !showPending_)) {
        dirty_ = false;
        return;
    }
    if (!surface_.ready()) return;
    dirty_ = false;
    LARGE_INTEGER t0, freq;
    QueryPerformanceCounter(&t0);
    const bool snapshotFrame = !snapshotPath_.empty(); // кадр со снимком (сохранение PNG) — не в счёт времени
    auto* d2d = env_.dev->d2d.Get();
    const UINT W = surface_.width(), H = surface_.height();
    const float a = composedScale > 0 ? 1.0f : (float)clamp01(appear_.value());
    ID3D11RenderTargetView* rtv = surface_.beginFrame();
    BackdropView bg;
    if (backdrop_ && regions_.count(backdrop_)) {
        int r = regions_[backdrop_];
        SIZE s = backdrop_->regionSize(r);
        bg = BackdropView{backdrop_->regionSrv(r), (UINT)s.cx, (UINT)s.cy, 0, 0};
        if (cmInverse_) bg = inverseBackdrop(backdrop_->regionTexture(r), bg);
    }
    auto lap = [&t0]() {
        LARGE_INTEGER t, f;
        QueryPerformanceCounter(&t);
        QueryPerformanceFrequency(&f);
        return (double)(t.QuadPart - t0.QuadPart) * 1000.0 / (double)f.QuadPart;
    };
    const double tStart = lap();
    drawGlass(rtv, W, H, bg, a);
    const double tGlass = lap();
    if (hasOverGlass()) {
        d2d->SetTarget(surface_.d2dTarget());
        d2d->BeginDraw();
        d2d->SetTransform(D2D1::Matrix3x2F::Translation(margin_, margin_));
        drawOverGlass(d2d, a);
        d2d->EndDraw();
        d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    }
    if (vibrantDisplay) surface_.finish(); // стекло — в цвета монитора эффектом по кадру, если не в шейдере (до содержимого)
    contentColor_.begin(d2d, surface_.d2dTarget());
    d2d->SetTransform(D2D1::Matrix3x2F::Translation(margin_, margin_));
    if (vibrantDisplay && colorManaged && contentColor_.active()) {
        addTarget_ = surface_.d2dTarget();
        contentTarget_ = contentColor_.target();
    }
    drawContent(d2d, a);
    const double tContent = lap();
    addTarget_ = nullptr;
    contentTarget_ = nullptr;
    if (const HRESULT hr = contentColor_.end(d2d, surface_.d2dTarget()); FAILED(hr)) TLOG("popup: drawing failed 0x%08x", (unsigned)hr);
    const double tLayer = lap();
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    d2d->SetTarget(nullptr);
    if (!snapshotPath_.empty()) {
        ComPtr<ID3D11Resource> res;
        rtv->GetResource(&res);
        ComPtr<ID3D11Texture2D> tex;
        res.As(&tex);
        ID3D11Texture2D* bgTex = backdrop_ && regions_.count(backdrop_) ? backdrop_->regionTexture(regions_[backdrop_]) : nullptr;
        surface_.finish(); // снимок — как на экране, с пересчётом цвета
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
        ShowWindow(visual_, SW_SHOWNOACTIVATE);
        if (windowMode && onPictureShown) onPictureShown(hit_);
    }
    if (composedStage_ == 0) composedStage_ = 1;
    LARGE_INTEGER t1;
    QueryPerformanceCounter(&t1);
    QueryPerformanceFrequency(&freq);
    const double ms = (double)(t1.QuadPart - t0.QuadPart) * 1000.0 / (double)freq.QuadPart;
    if (!snapshotFrame) {
        ++stats_.frames;
        stats_.sumMs += ms;
        stats_.maxMs = std::max(stats_.maxMs, ms);
        stats_.glassMs += tGlass - tStart;
        stats_.contentMs += tContent - tGlass;
        stats_.layerMs += tLayer - tContent;
        stats_.presentMs += ms - tLayer;
    }
}

// Фон для стекла окна, которое целиком идёт через пересчёт в профиль монитора (Пункт управления): обои — обратно в sRGB.
// Тогда там, где стекло прозрачно, пересчёт окна возвращает ровно цвет обоев вокруг, а материал стекла работает в sRGB —
// как у macOS (обои → материал → профиль монитора) и как его подбирали. Не вышло — фон как есть
BackdropView GlassPopup::inverseBackdrop(ID3D11Texture2D* region, BackdropView bg) {
    if (!region || !bg.srv) return bg;
    Device& dev = *env_.dev;
    D3D11_TEXTURE2D_DESC rd{};
    region->GetDesc(&rd);
    D3D11_TEXTURE2D_DESC cd{};
    if (bgMip_) bgMip_->GetDesc(&cd);
    if (!bgMip_ || cd.Width != rd.Width || cd.Height != rd.Height) {
        bgFlat_.Reset();
        bgOut_.Reset();
        bgMip_.Reset();
        bgFlatBitmap_.Reset();
        bgOutBitmap_.Reset();
        bgMipSrv_.Reset();
        // D2D работает с текстурами без mip: копия фона (mip 0) → пересчёт → в нулевой mip своей текстуры с цепочкой
        D3D11_TEXTURE2D_DESC td = rd;
        td.MipLevels = 1;
        td.MiscFlags = 0;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        auto bitmap = [&](ID3D11Texture2D* t, D2D1_BITMAP_OPTIONS o, ComPtr<ID2D1Bitmap1>& out) {
            ComPtr<IDXGISurface> s;
            const D2D1_BITMAP_PROPERTIES1 p = D2D1::BitmapProperties1(o, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
            return SUCCEEDED(t->QueryInterface(IID_PPV_ARGS(&s))) && SUCCEEDED(dev.d2d->CreateBitmapFromDxgiSurface(s.Get(), &p, &out));
        };
        if (FAILED(dev.d3d->CreateTexture2D(&td, nullptr, &bgFlat_)) || FAILED(dev.d3d->CreateTexture2D(&td, nullptr, &bgOut_)) ||
            !bitmap(bgFlat_.Get(), D2D1_BITMAP_OPTIONS_NONE, bgFlatBitmap_) || !bitmap(bgOut_.Get(), D2D1_BITMAP_OPTIONS_TARGET, bgOutBitmap_) ||
            FAILED(dev.d3d->CreateTexture2D(&rd, nullptr, &bgMip_)) || FAILED(dev.d3d->CreateShaderResourceView(bgMip_.Get(), nullptr, &bgMipSrv_))) {
            bgMip_.Reset();
            return bg;
        }
    }
    dev.ctx->CopySubresourceRegion(bgFlat_.Get(), 0, 0, 0, 0, region, 0, nullptr);
    ID2D1DeviceContext* d2d = dev.d2d.Get();
    d2d->SetTarget(bgOutBitmap_.Get());
    d2d->BeginDraw();
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    cmInverse_->SetInput(0, bgFlatBitmap_.Get());
    d2d->DrawImage(cmInverse_.Get(), D2D1::Point2F(0, 0), D2D1::RectF(0, 0, (float)rd.Width, (float)rd.Height), D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR,
                   D2D1_COMPOSITE_MODE_SOURCE_COPY);
    d2d->EndDraw();
    d2d->SetTarget(nullptr);
    cmInverse_->SetInput(0, nullptr);
    dev.ctx->CopySubresourceRegion(bgMip_.Get(), 0, 0, 0, 0, bgOut_.Get(), 0, nullptr);
    dev.ctx->GenerateMips(bgMipSrv_.Get());
    bg.srv = bgMipSrv_.Get();
    return bg;
}

float GlassPopup::backdropLuminance() const {
    auto it = regions_.find(backdrop_);
    return backdrop_ && it != regions_.end() ? backdrop_->regionLuminance(it->second) : -1.0f;
}

float GlassPopup::shadowExtentPt() const { return 0; }

bool GlassPopup::backdropAverage(float rgb[3]) const {
    auto it = regions_.find(backdrop_);
    if (!backdrop_ || it == regions_.end()) return false;
    const int m = (int)margin_;
    const RECT sub{m, m, m + (content_.right - content_.left), m + (content_.bottom - content_.top)};
    return backdrop_->regionAverage(it->second, sub, rgb, 64, true);
}

void GlassPopup::requestSnapshot(std::wstring path, std::function<void()> done) {
    snapshotPath_ = std::move(path);
    snapshotDone_ = std::move(done);
    invalidate();
}

void GlassPopup::testMouse(UINT msg, float xPt, float yPt) {
    testMode_ = true;
    testEvent_ = true;
    onMouse(msg, POINT{(LONG)std::round(pt(xPt)), (LONG)std::round(pt(yPt))});
    testEvent_ = false;
}

} // namespace tahoe
