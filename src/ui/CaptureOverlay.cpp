#include "ui/CaptureOverlay.h"
#include "core/Log.h"
#include "design/Design.h"
#include "platform/Launcher.h"

#include <shellscalingapi.h>

namespace tahoe {

namespace {

constexpr wchar_t kClass[] = L"TahoeShell.CaptureOverlay";
CaptureOverlay* g_overlay = nullptr;

RECT intersect(const RECT& a, const RECT& b) {
    RECT r{};
    if (!IntersectRect(&r, &a, &b)) return RECT{};
    return r;
}

bool cloaked(HWND w) {
    DWORD c = 0;
    return SUCCEEDED(DwmGetWindowAttribute(w, DWMWA_CLOAKED, &c, sizeof(c))) && c != 0;
}

} // namespace

LRESULT CALLBACK CaptureOverlay::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (g_overlay)
        for (auto& s : g_overlay->screens_)
            if (s->hwnd == hwnd) return g_overlay->onMessage(*s, msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

void CaptureOverlay::destroy() {
    close();
    if (g_overlay == this) g_overlay = nullptr;
}

void CaptureOverlay::open(std::vector<FrozenScreen> frames, Mode mode, bool quick) {
    close();
    quick_ = quick;
    g_overlay = this;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.style = CS_DBLCLKS; // «вживую»: двойной щелчок — скопировать
        wc.lpfnWndProc = wndProc;
        wc.hInstance = inst;
        wc.hCursor = nullptr; // WM_SETCURSOR: перекрестье или рука — по режиму
        wc.lpszClassName = kClass;
        RegisterClassExW(&wc);
        registered = true;
    }
    collectWindows(); // до своих окон: они встанут сверху
    mode_ = mode;
    const bool live = mode == Mode::Live;
    doc_.init(env_.dev, env_.cfg);
    doc_.release();
    doc_.onChanged = [this] { liveChanged(); };
    if (live) doc_.setTool(MarkupDoc::Tool::Select); // [≈ Kadr] каждый снимок — с «Выбора»
    selAuto_ = hoverShown_ = false;
    docScreen_ = -1;
    selWindow_ = nullptr;
    selCorner_ = 0;
    docPress_ = newClick_ = false;
    for (FrozenScreen& f : frames) {
        auto s = std::make_unique<Screen>();
        s->frame = std::move(f);
        const RECT& r = s->frame.rect;
        UINT dx = 96, dy = 96;
        if (SUCCEEDED(GetDpiForMonitor(s->frame.monitor, MDT_EFFECTIVE_DPI, &dx, &dy))) s->scale = env_.cfg->scaleFor((float)dx / 96.0f);
        // Не активируется: фокус остаётся у программы пользователя, клавиши — из хука (App). «Вживую» — активируется:
        // клавиши инструментов и набор текста приходят окну
        s->hwnd = CreateWindowExW(WS_EX_TOPMOST | WS_EX_TOOLWINDOW | (live ? 0 : WS_EX_NOACTIVATE) | WS_EX_NOREDIRECTIONBITMAP, kClass, L"TahoeShell Screenshot", WS_POPUP,
                                  r.left, r.top, r.right - r.left, r.bottom - r.top, nullptr, nullptr, inst, nullptr);
        if (!s->hwnd) continue;
        BOOL noTransitions = TRUE;
        DwmSetWindowAttribute(s->hwnd, DWMWA_TRANSITIONS_FORCEDISABLED, &noTransitions, sizeof(noTransitions));
        if (!s->surface.create(*env_.dev, s->hwnd, s->frame.width, s->frame.height)) {
            DestroyWindow(s->hwnd);
            continue;
        }
        const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        env_.dev->d2d->CreateBitmap(D2D1::SizeU(s->frame.width, s->frame.height), s->frame.bgra.data(), s->frame.width * 4, &props, &s->bitmap);
        screens_.push_back(std::move(s));
    }
    open_ = !screens_.empty();
    if (!open_) return;
    shownQpc_ = 0;
    pressed_ = dragMoved_ = false;
    drag_ = Drag::None;
    hotWindow_ = hotScreen_ = pressScreen_ = -1;
    // [M] Прошлая область — снова выделена (у Mac ⌘⇧5 так же): поправить и снять ещё раз. Только целиком на одном мониторе
    hasSel_ = false;
    selScreen_ = -1;
    // «Вживую» [≈ Kadr] — со старта окно под курсором, прошлой области нет
    if (!quick_ && !live && last_.right - last_.left >= 4 && last_.bottom - last_.top >= 4)
        for (int i = 0; i < (int)screens_.size(); ++i) {
            RECT in{};
            if (IntersectRect(&in, &last_, &screens_[i]->frame.rect) && EqualRect(&in, &last_)) {
                hasSel_ = true;
                sel_ = last_;
                selScreen_ = i;
                break;
            }
        }
    GetCursorPos(&cursor_);
    dim_.snap(0);
    dim_.setEpsilon(0.002);
    dim_.setTarget(1, env_.cfg->motion().island.captureDim);
    handles_.snap(hasSel_ ? 1 : 0);
    handles_.setEpsilon(0.002);
    mouse(WM_MOUSEMOVE, cursor_); // что под курсором — сразу
    invalidate();
}

void CaptureOverlay::openLive(std::vector<FrozenScreen> frames) { open(std::move(frames), Mode::Live, false); }

void CaptureOverlay::close() {
    if (open_) TLOG("screenshot: overlay closed after %d frames, dim %.2f", frames_, dim_.value());
    doc_.release();
    docScreen_ = -1;
    selWindow_ = nullptr;
    docPress_ = false;
    frames_ = 0;
    if (GetCapture() && std::any_of(screens_.begin(), screens_.end(), [](const auto& s) { return s->hwnd == GetCapture(); })) ReleaseCapture();
    for (auto& s : screens_) {
        s->surface.destroy();
        if (s->hwnd) DestroyWindow(s->hwnd);
    }
    screens_.clear();
    windows_.clear();
    open_ = pressed_ = hasSel_ = wantKeyboard_ = keyboardTaken_ = false;
    drag_ = Drag::None;
}

void CaptureOverlay::shoot() {
    if (!open_) return;
    if (mode_ == Mode::Area) {
        if (canShoot()) pick(Pick{sel_});
    } else if (mode_ == Mode::Window) {
        if (hotWindow_ >= 0) pick(Pick{windows_[hotWindow_].rect, windows_[hotWindow_].hwnd, windows_[hotWindow_].corner});
    } else {
        const int s = hotScreen_ >= 0 ? hotScreen_ : screenAt(cursor_);
        if (s >= 0) pick(Pick{screens_[s]->frame.rect});
    }
}

std::vector<HWND> CaptureOverlay::windows() const {
    std::vector<HWND> out;
    for (const auto& s : screens_) out.push_back(s->hwnd);
    return out;
}

void CaptureOverlay::setMode(Mode m) {
    if (m == mode_) return;
    mode_ = m;
    pressed_ = false;
    drag_ = Drag::None;
    if (GetCapture()) ReleaseCapture();
    mouse(WM_MOUSEMOVE, cursor_);
    invalidate();
}

void CaptureOverlay::key(UINT vk) {
    if (!open_) return;
    if (vk == 'C') {
        // Цвет точки под курсором — в буфер (лупа показывает его)
        if (!loupeOn()) return;
        uint8_t px[4];
        if (testPixel(cursor_, px) && onColor) {
            wchar_t hex[16];
            swprintf_s(hex, L"#%02X%02X%02X", px[2], px[1], px[0]);
            onColor(hex);
        }
        return;
    }
    if (vk == VK_SPACE) {
        // Как ⌘⇧4 + Пробел у Mac: область ↔ окно (пока тянут область — нет)
        if (drag_ != Drag::None || !spaceToggles) return;
        const Mode next = mode_ == Mode::Window ? Mode::Area : Mode::Window;
        setMode(next);
    } else if (vk == VK_RETURN) {
        shoot();
    }
}

// ───────────────────────── окна под курсором ─────────────────────────

void CaptureOverlay::collectWindows() {
    windows_.clear();
    struct Ctx {
        CaptureOverlay* self;
        DWORD pid;
        float corner;
    } ctx{this, GetCurrentProcessId(), env_.cfg->theme().island.captureCorner};
    EnumWindows(
        [](HWND w, LPARAM lp) -> BOOL {
            auto* c = reinterpret_cast<Ctx*>(lp);
            if (!IsWindowVisible(w) || IsIconic(w) || cloaked(w)) return TRUE;
            DWORD pid = 0;
            GetWindowThreadProcessId(w, &pid);
            if (pid == c->pid) return TRUE; // окна оболочки
            const LONG_PTR ex = GetWindowLongPtrW(w, GWL_EXSTYLE);
            if (ex & WS_EX_TRANSPARENT) return TRUE; // мышь сквозь — невидимые накладки (HyperX NGENUITY и т.п.)
            if (ex & WS_EX_LAYERED) {
                BYTE alpha = 255;
                DWORD flags = 0;
                if (GetLayeredWindowAttributes(w, nullptr, &alpha, &flags) && (flags & LWA_ALPHA) && alpha == 0) return TRUE;
            }
            wchar_t cls[64]{};
            GetClassNameW(w, cls, (int)std::size(cls));
            if (wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0 || wcscmp(cls, L"Shell_TrayWnd") == 0) return TRUE;
            RECT r{};
            if (FAILED(DwmGetWindowAttribute(w, DWMWA_EXTENDED_FRAME_BOUNDS, &r, sizeof(r)))) GetWindowRect(w, &r);
            if (r.right - r.left < 8 || r.bottom - r.top < 8) return TRUE;
            const LONG_PTR st = GetWindowLongPtrW(w, GWL_STYLE);
            // Углы Windows 11 скруглены у окон с рамкой, кроме развёрнутых
            const bool round = !IsZoomed(w) && (st & (WS_CAPTION | WS_THICKFRAME)) != 0;
            const UINT dpi = GetDpiForWindow(w);
            c->self->windows_.push_back(Win{w, r, round ? c->corner * (float)(dpi ? dpi : 96) / 96.0f : 0.0f});
            return TRUE;
        },
        (LPARAM)&ctx);
}

int CaptureOverlay::windowAt(POINT p) const {
    for (int i = 0; i < (int)windows_.size(); ++i)
        if (PtInRect(&windows_[i].rect, p)) return i;
    return -1;
}

int CaptureOverlay::screenAt(POINT p) const {
    for (int i = 0; i < (int)screens_.size(); ++i)
        if (PtInRect(&screens_[i]->frame.rect, p)) return i;
    return -1;
}

unsigned CaptureOverlay::gripAt(POINT p) const {
    // Край выделения под точкой: в полосе ±captureGrip от линии края (у маленькой области — не дальше трети её стороны,
    // иначе середину было бы не ухватить)
    if (!hasSel_ || quick_ || selScreen_ < 0 || selScreen_ >= (int)screens_.size()) return 0;
    if (mode_ == Mode::Live && (doc_.tool() != MarkupDoc::Tool::Select || doc_.hasSelection())) return 0; // [≈ Kadr] края — только «Выбором»
    const float scale = screens_[selScreen_]->scale;
    const RECT& r = sel_;
    const LONG gx = std::max(2L, std::min((LONG)std::lround(env_.cfg->theme().island.captureGrip * scale), (r.right - r.left) / 3));
    const LONG gy = std::max(2L, std::min((LONG)std::lround(env_.cfg->theme().island.captureGrip * scale), (r.bottom - r.top) / 3));
    const LONG g = (LONG)std::lround(env_.cfg->theme().island.captureGrip * scale);
    if (p.x < r.left - g || p.x > r.right + g || p.y < r.top - g || p.y > r.bottom + g) return 0;
    unsigned grip = 0;
    if (std::abs(p.x - r.left) <= gx) grip |= kGripL;
    else if (std::abs(p.x - r.right) <= gx) grip |= kGripR;
    if (std::abs(p.y - r.top) <= gy) grip |= kGripT;
    else if (std::abs(p.y - r.bottom) <= gy) grip |= kGripB;
    return grip;
}

LPCWSTR CaptureOverlay::cursorAt(POINT p) const {
    if (mode_ == Mode::Live) {
        // Разметка решает первой (на выделении или у своей фигуры); «Выбор» — края тянут, середина двигает выделение
        if (docPress_) return doc_.cursorAt(toDoc(p)) ? doc_.cursorAt(toDoc(p)) : IDC_CROSS;
        if (drag_ == Drag::Move) return IDC_SIZEALL;
        if (hasSel_ && drag_ == Drag::None && docScreen_ >= 0) {
            const D2D1_POINT_2F d = toDoc(p);
            const D2D1_RECT_F a = docArea();
            const bool inside = d.x >= a.left && d.x <= a.right && d.y >= a.top && d.y <= a.bottom;
            if (doc_.tool() == MarkupDoc::Tool::Select) {
                if (LPCWSTR c = doc_.cursorAt(d)) return c;
            } else if (inside) {
                return doc_.cursorAt(d);
            }
        }
        if (doc_.tool() != MarkupDoc::Tool::Select && !(hasSel_ && drag_ == Drag::Resize)) return IDC_CROSS;
    } else if (mode_ != Mode::Area) {
        return IDC_HAND;
    }
    unsigned grip = drag_ == Drag::Resize ? grip_ : drag_ == Drag::None ? gripAt(p) : 0;
    if (drag_ == Drag::Move || (drag_ == Drag::None && !grip && hasSel_ && !quick_ && PtInRect(&sel_, p))) return IDC_SIZEALL;
    if ((grip & kGripL && grip & kGripT) || (grip & kGripR && grip & kGripB)) return IDC_SIZENWSE;
    if ((grip & kGripR && grip & kGripT) || (grip & kGripL && grip & kGripB)) return IDC_SIZENESW;
    if (grip & (kGripL | kGripR)) return IDC_SIZEWE;
    if (grip & (kGripT | kGripB)) return IDC_SIZENS;
    return IDC_CROSS;
}

// ───────────────────────── мышь ─────────────────────────

void CaptureOverlay::dragTo(POINT p) {
    // Область — в пределах своего монитора
    const int si = drag_ == Drag::New ? pressScreen_ : selScreen_;
    if (si < 0 || si >= (int)screens_.size()) return;
    const RECT& m = screens_[si]->frame.rect;
    const POINT c{std::clamp(p.x, m.left, m.right), std::clamp(p.y, m.top, m.bottom)};
    switch (drag_) {
    case Drag::New:
        // Щелчок без протяжки — прежняя область остаётся (как у Mac); повели — новая
        if (!dragMoved_ && std::max(std::abs(c.x - press_.x), std::abs(c.y - press_.y)) < 4) return;
        dragMoved_ = true;
        hasSel_ = true;
        selScreen_ = pressScreen_;
        sel_ = RECT{std::min(press_.x, c.x), std::min(press_.y, c.y), std::max(press_.x, c.x), std::max(press_.y, c.y)};
        handles_.snap(0);
        break;
    case Drag::Move: {
        const LONG w = grabbed_.right - grabbed_.left, h = grabbed_.bottom - grabbed_.top;
        const LONG x = std::clamp(grabbed_.left + (p.x - press_.x), m.left, m.right - w);
        const LONG y = std::clamp(grabbed_.top + (p.y - press_.y), m.top, m.bottom - h);
        sel_ = RECT{x, y, x + w, y + h};
        break;
    }
    case Drag::Resize: {
        // Тянут край за другой — выделение выворачивается, как у Mac (края меняются местами)
        LONG l = grabbed_.left, t = grabbed_.top, r = grabbed_.right, b = grabbed_.bottom;
        if (grip_ & kGripL) l = c.x;
        if (grip_ & kGripR) r = c.x;
        if (grip_ & kGripT) t = c.y;
        if (grip_ & kGripB) b = c.y;
        sel_ = RECT{std::min(l, r), std::min(t, b), std::max(l, r), std::max(t, b)};
        break;
    }
    default: return;
    }
    invalidate();
}

void CaptureOverlay::mouse(UINT msg, POINT p) {
    if (!open_) return;
    if (mode_ == Mode::Live) {
        liveMouse(msg, p);
        return;
    }
    switch (msg) {
    case WM_MOUSEMOVE: {
        cursor_ = p;
        if (loupeOn()) invalidate(); // лупа идёт за курсором
        if (mode_ == Mode::Area && drag_ != Drag::None) {
            dragTo(p);
            break;
        }
        const int w = mode_ == Mode::Window ? windowAt(p) : -1;
        const int s = mode_ == Mode::Screen ? screenAt(p) : -1;
        if (w != hotWindow_ || s != hotScreen_) {
            hotWindow_ = w;
            hotScreen_ = s;
            invalidate();
        }
        break;
    }
    case WM_LBUTTONDOWN:
        pressed_ = true;
        if (mode_ == Mode::Area) {
            press_ = p;
            grabbed_ = sel_;
            grabbedHas_ = hasSel_;
            dragMoved_ = false;
            grip_ = gripAt(p);
            int capture = selScreen_;
            if (grip_) {
                drag_ = Drag::Resize;
            } else if (hasSel_ && !quick_ && PtInRect(&sel_, p)) {
                drag_ = Drag::Move;
            } else {
                pressScreen_ = screenAt(p);
                if (pressScreen_ < 0) break;
                drag_ = Drag::New;
                capture = pressScreen_;
            }
            if (capture >= 0 && capture < (int)screens_.size()) SetCapture(screens_[capture]->hwnd);
            invalidate();
        }
        break;
    case WM_LBUTTONUP: {
        if (!pressed_) break;
        pressed_ = false;
        if (mode_ == Mode::Area) {
            if (drag_ == Drag::None) break;
            mouse(WM_MOUSEMOVE, p);
            const Drag was = drag_;
            drag_ = Drag::None;
            if (GetCapture()) ReleaseCapture();
            const bool big = sel_.right - sel_.left >= 4 && sel_.bottom - sel_.top >= 4;
            if (was == Drag::New && dragMoved_ && !big) hasSel_ = false; // полоска в пару точек — не область
            if (hasSel_ && !big) {
                // Сжали краем почти в ноль — вернуть, как было до нажатия
                sel_ = grabbed_;
            }
            if (hasSel_ && quick_) {
                pick(Pick{sel_}); // Win+Shift+4: отпустили — снимок
                break;
            }
            if (hasSel_) handles_.setTarget(1, env_.cfg->motion().island.captureHandles);
            invalidate();
        } else if (mode_ == Mode::Window) {
            const int w = windowAt(p);
            if (w >= 0) pick(Pick{windows_[w].rect, windows_[w].hwnd, windows_[w].corner});
        } else {
            const int s = screenAt(p);
            if (s >= 0) pick(Pick{screens_[s]->frame.rect});
        }
        break;
    }
    default: break;
    }
}

void CaptureOverlay::pick(const Pick& p) {
    TLOG("screenshot: picked %ldx%ld at %ld,%ld%s", p.rect.right - p.rect.left, p.rect.bottom - p.rect.top, p.rect.left, p.rect.top, p.window ? " (window)" : "");
    if (mode_ == Mode::Area) last_ = p.rect;
    if (onPick) onPick(p);
}

LRESULT CaptureOverlay::onMessage(Screen& s, UINT msg, WPARAM wp, LPARAM lp) {
    auto screenPoint = [&](LPARAM l) { return POINT{s.frame.rect.left + GET_X_LPARAM(l), s.frame.rect.top + GET_Y_LPARAM(l)}; };
    switch (msg) {
    case WM_MOUSEACTIVATE: return mode_ == Mode::Live ? MA_ACTIVATE : MA_NOACTIVATE;
    case WM_KEYDOWN:
    case WM_SYSKEYDOWN:
    case WM_KEYUP:
    case WM_CHAR:
        if (mode_ == Mode::Live && liveKey(msg, wp)) return 0;
        break;
    case WM_SETCURSOR: {
        POINT p{};
        GetCursorPos(&p);
        SetCursor(LoadCursorW(nullptr, cursorAt(p)));
        return TRUE;
    }
    case WM_MOUSEMOVE:
    case WM_LBUTTONDOWN:
    case WM_LBUTTONDBLCLK:
    case WM_LBUTTONUP:
    case WM_RBUTTONUP: {
        if (wantKeyboard_ && mode_ == Mode::Live) focus(); // событие мыши пришло нам — теперь Windows клавиатуру отдаст
        // Захват мыши у окна одного монитора: точки за его краем приходят от него же — координаты окна, не экрана
        if (mode_ != Mode::Live && msg == WM_RBUTTONUP) return 0;
        // Точка — до mouse(): тот может закрыть снимок (отпустили — onPick → close → screens_.clear()), и s — уже удалённый
        // монитор: screenPoint читал бы его рамку из освобождённой памяти
        const POINT p = screenPoint(lp);
        mouse(mode_ != Mode::Live && msg == WM_LBUTTONDBLCLK ? WM_LBUTTONDOWN : msg, p);
        if (!open_) return 0;
        if (msg != WM_MOUSEMOVE || drag_ != Drag::None) SetCursor(LoadCursorW(nullptr, cursorAt(p)));
        return 0;
    }
    case WM_SYSCOMMAND:
        if ((wp & 0xFFF0) != SC_CLOSE) break;
        [[fallthrough]];
    case WM_CLOSE:
        // Alt+F4 на замёрзшем экране — отмена снимка, как Esc. DefWindowProc уничтожал окно монитора, а снимок для нас и App
        // оставался открытым: плашка острова висела, хук сессии снимка забирал Esc, Enter, пробел и «C» у программы впереди
        if (onCancel) onCancel();
        else close();
        return 0;
    case WM_CAPTURECHANGED:
        if (docPress_ && (HWND)lp != s.hwnd) {
            docPress_ = pressed_ = false;
            doc_.cancelDrag();
        }
        if (drag_ != Drag::None && (HWND)lp != s.hwnd) {
            // Мышь отняли посреди протяжки — как было до нажатия
            hasSel_ = grabbedHas_;
            sel_ = grabbed_;
            drag_ = Drag::None;
            pressed_ = false;
            invalidate();
        }
        return 0;
    default: break;
    }
    return DefWindowProcW(s.hwnd, msg, wp, lp);
}

// ───────────────────────── кадр ─────────────────────────

void CaptureOverlay::invalidate() {
    for (auto& s : screens_) s->dirty = true;
    if (env_.requestFrame) env_.requestFrame();
}

bool CaptureOverlay::tick(double dt) {
    if (!open_) return false;
    const bool hover = !(hoverL_.resting() && hoverT_.resting() && hoverR_.resting() && hoverB_.resting());
    if (dim_.resting() && handles_.resting() && !hover) return false;
    dim_.step(dt);
    handles_.step(dt);
    for (Spring* sp : {&hoverL_, &hoverT_, &hoverR_, &hoverB_}) sp->step(dt);
    for (auto& s : screens_) s->dirty = true;
    return true;
}

bool CaptureOverlay::needsRender() const {
    return open_ && std::any_of(screens_.begin(), screens_.end(), [](const auto& s) { return s->dirty; });
}

HWND CaptureOverlay::insertAfter() const {
    // Под окно острова, если оно «поверх всех» (и пока ещё ждёт своего первого кадра — GlassPopup::show: место в z-порядке у
    // него уже есть); иначе встать под него значило бы потерять «поверх всех»
    const HWND under = env_.under ? env_.under() : nullptr;
    return under && IsWindow(under) && (GetWindowLongPtrW(under, GWL_EXSTYLE) & WS_EX_TOPMOST) ? under : HWND_TOPMOST;
}

void CaptureOverlay::render() {
    if (!open_) return;
    if (mode_ == Mode::Live && needsRender()) doc_.prepare();
    for (auto& s : screens_) {
        if (!s->dirty || !s->surface.ready()) continue;
        s->dirty = false;
        drawScreen(*s);
        ++frames_;
        if (!s->shown) {
            // Первый кадр готов — окно поверх всего (над строкой меню и Dock: их видно на замёрзшем кадре), но сразу под
            // островом: остров сначала наверх, мы — под него одной командой (см. Env::under)
            s->shown = true;
            if (env_.raiseAbove) env_.raiseAbove();
            SetWindowPos(s->hwnd, insertAfter(), 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_SHOWWINDOW);
            if (!shownQpc_) {
                LARGE_INTEGER q;
                QueryPerformanceCounter(&q);
                shownQpc_ = q.QuadPart;
            }
        }
    }
}

void CaptureOverlay::drawScreen(Screen& s) {
    const auto& t = env_.cfg->theme().island;
    auto* d2d = env_.dev->d2d.Get();
    s.surface.beginFrame();
    d2d->SetTarget(s.surface.d2dTarget());
    d2d->BeginDraw();
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    if (!brush_) d2d->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), &brush_);
    const RECT& m = s.frame.rect;
    const float W = (float)s.frame.width, H = (float)s.frame.height;
    if (s.bitmap) d2d->DrawBitmap(s.bitmap.Get(), D2D1::RectF(0, 0, W, H), 1.0f, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, nullptr);
    // Что выбрано (в координатах окна): вокруг — затемнение
    D2D1_RECT_F clear{0, 0, 0, 0};
    float corner = 0;
    const int index = (int)(std::find_if(screens_.begin(), screens_.end(), [&](const auto& x) { return x.get() == &s; }) - screens_.begin());
    if (mode_ == Mode::Live) {
        drawLive(s, index);
        return;
    }
    if (mode_ == Mode::Area && hasSel_ && selScreen_ == index) {
        clear = D2D1::RectF((float)(sel_.left - m.left), (float)(sel_.top - m.top), (float)(sel_.right - m.left), (float)(sel_.bottom - m.top));
    } else if (mode_ == Mode::Window && hotWindow_ >= 0) {
        const RECT wr = intersect(windows_[hotWindow_].rect, m);
        clear = D2D1::RectF((float)(wr.left - m.left), (float)(wr.top - m.top), (float)(wr.right - m.left), (float)(wr.bottom - m.top));
        corner = windows_[hotWindow_].corner;
    } else if (mode_ == Mode::Screen && hotScreen_ == index) {
        clear = D2D1::RectF(0, 0, W, H);
    }
    const float dim = t.captureDim * (float)dim_.value();
    brush_->SetColor(D2D1::ColorF(0, 0, 0, dim));
    const bool none = clear.right <= clear.left || clear.bottom <= clear.top;
    if (none) {
        d2d->FillRectangle(D2D1::RectF(0, 0, W, H), brush_.Get());
    } else if (corner > 0) {
        // Окно со скруглёнными углами: затемнение — всё, кроме его формы
        ComPtr<ID2D1RectangleGeometry> all;
        ComPtr<ID2D1RoundedRectangleGeometry> win;
        ComPtr<ID2D1PathGeometry> rest;
        ComPtr<ID2D1GeometrySink> sink;
        auto* f = env_.dev->d2dFactory.Get();
        if (SUCCEEDED(f->CreateRectangleGeometry(D2D1::RectF(0, 0, W, H), &all)) && SUCCEEDED(f->CreateRoundedRectangleGeometry(D2D1::RoundedRect(clear, corner, corner), &win)) &&
            SUCCEEDED(f->CreatePathGeometry(&rest)) && SUCCEEDED(rest->Open(&sink)) &&
            SUCCEEDED(all->CombineWithGeometry(win.Get(), D2D1_COMBINE_MODE_EXCLUDE, nullptr, sink.Get())) && SUCCEEDED(sink->Close()))
            d2d->FillGeometry(rest.Get(), brush_.Get());
    } else {
        d2d->FillRectangle(D2D1::RectF(0, 0, W, clear.top), brush_.Get());
        d2d->FillRectangle(D2D1::RectF(0, clear.bottom, W, H), brush_.Get());
        d2d->FillRectangle(D2D1::RectF(0, clear.top, clear.left, clear.bottom), brush_.Get());
        d2d->FillRectangle(D2D1::RectF(clear.right, clear.top, W, clear.bottom), brush_.Get());
    }
    if (!none && mode_ == Mode::Window) {
        // [≈ Mac] окно под курсором — подкрашено цветом акцента
        Color a = env_.cfg->palette().accent;
        brush_->SetColor(D2D1::ColorF(a.r, a.g, a.b, t.captureTint * (float)dim_.value()));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(clear, corner, corner), brush_.Get());
    }
    if (!none && mode_ == Mode::Area) {
        // Рамка области и её размер в точках — у правого нижнего угла (снаружи, если внизу есть место)
        const float bw = std::max(1.0f, std::round(t.captureBorder * s.scale));
        brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.9f));
        d2d->DrawRectangle(D2D1::RectF(clear.left + bw * 0.5f, clear.top + bw * 0.5f, clear.right - bw * 0.5f, clear.bottom - bw * 0.5f), brush_.Get(), bw);
        // [M ⌘⇧5] Ручки — белые кружки на углах и серединах сторон (у узкой стороны — только углы); тонкий тёмный ободок,
        // чтобы их было видно и на белом
        const float ha = (float)handles_.value();
        if (!quick_ && ha > 0.01f) {
            const float hr = t.captureHandle * s.scale * (0.6f + 0.4f * ha);
            const float cx = (clear.left + clear.right) * 0.5f, cy = (clear.top + clear.bottom) * 0.5f;
            const bool midX = clear.right - clear.left > hr * 8, midY = clear.bottom - clear.top > hr * 8;
            std::vector<D2D1_POINT_2F> pts{{clear.left, clear.top}, {clear.right, clear.top}, {clear.left, clear.bottom}, {clear.right, clear.bottom}};
            if (midX) {
                pts.push_back({cx, clear.top});
                pts.push_back({cx, clear.bottom});
            }
            if (midY) {
                pts.push_back({clear.left, cy});
                pts.push_back({clear.right, cy});
            }
            for (const auto& c : pts) {
                brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.28f * ha));
                d2d->FillEllipse(D2D1::Ellipse(c, hr + bw, hr + bw), brush_.Get());
                brush_->SetColor(D2D1::ColorF(1, 1, 1, ha));
                d2d->FillEllipse(D2D1::Ellipse(c, hr, hr), brush_.Get());
            }
        }
        wchar_t size[48];
        swprintf_s(size, L"%d × %d", (int)std::lround(clear.right - clear.left), (int)std::lround(clear.bottom - clear.top));
        const Font font = design().font(t.captureLabel, s.scale, DWRITE_FONT_WEIGHT_MEDIUM);
        const float tw = design().measureRaw(font, size);
        const float ph = std::round(font.size * 1.7f), pw = std::round(tw + font.size * 1.2f), gap = std::round(6 * s.scale);
        float x = clear.right - pw, y = clear.bottom + gap;
        if (y + ph > H) y = clear.bottom - gap - ph;
        x = std::clamp(x, gap, W - pw - gap);
        const D2D1_RECT_F label = D2D1::RectF(x, y, x + pw, y + ph);
        brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.62f));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(label, ph * 0.5f, ph * 0.5f), brush_.Get());
        brush_->SetColor(D2D1::ColorF(1, 1, 1, 1));
        design().drawTextRaw(d2d, design().font(t.captureLabel, s.scale, DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Center), size, label, brush_.Get(), false);
    }
    if (loupeOn() && PtInRect(&s.frame.rect, cursor_)) drawLoupe(s);
    d2d->EndDraw();
    d2d->SetTarget(nullptr);
    s.surface.present();
}

void CaptureOverlay::drawLive(Screen& s, int index) {
    // «Вживую» [≈ Kadr]: вокруг выделенного (или окна под курсором) экран темнее; рамка — снаружи (снимок не закрывает): белая
    // 1.5 pt и тёмная 1 pt под ней; на выделенном — разметка; ручки — у «Выбора», размер — у угла
    const auto& t = env_.cfg->theme().island;
    auto* d2d = env_.dev->d2d.Get();
    auto* f = env_.dev->d2dFactory.Get();
    const RECT& m = s.frame.rect;
    const float W = (float)s.frame.width, H = (float)s.frame.height;
    D2D1_RECT_F clear{0, 0, 0, 0};
    float corner = 0;
    const bool mine = hasSel_ && selScreen_ == index;
    if (mine) {
        clear = D2D1::RectF((float)(sel_.left - m.left), (float)(sel_.top - m.top), (float)(sel_.right - m.left), (float)(sel_.bottom - m.top));
        corner = selCorner_;
    } else if (!hasSel_ && hoverShown_) {
        const RECT h{(LONG)std::lround(hoverL_.value()), (LONG)std::lround(hoverT_.value()), (LONG)std::lround(hoverR_.value()), (LONG)std::lround(hoverB_.value())};
        const RECT in = intersect(h, m);
        if (in.right > in.left && in.bottom > in.top) {
            clear = D2D1::RectF((float)(in.left - m.left), (float)(in.top - m.top), (float)(in.right - m.left), (float)(in.bottom - m.top));
            if (hotWindow_ >= 0 && hotWindow_ < (int)windows_.size() && hoverL_.resting() && hoverR_.resting()) corner = windows_[hotWindow_].corner;
        }
    }
    const bool none = clear.right <= clear.left || clear.bottom <= clear.top;
    brush_->SetColor(D2D1::ColorF(0, 0, 0, t.captureDim * (float)dim_.value()));
    ComPtr<ID2D1Geometry> hole;
    if (!none) {
        if (corner > 0) {
            ComPtr<ID2D1RoundedRectangleGeometry> g;
            f->CreateRoundedRectangleGeometry(D2D1::RoundedRect(clear, corner, corner), &g);
            hole = g;
        } else {
            ComPtr<ID2D1RectangleGeometry> g;
            f->CreateRectangleGeometry(clear, &g);
            hole = g;
        }
    }
    if (none || !hole) {
        d2d->FillRectangle(D2D1::RectF(0, 0, W, H), brush_.Get());
    } else {
        ComPtr<ID2D1RectangleGeometry> all;
        ComPtr<ID2D1PathGeometry> rest;
        ComPtr<ID2D1GeometrySink> sink;
        if (SUCCEEDED(f->CreateRectangleGeometry(D2D1::RectF(0, 0, W, H), &all)) && SUCCEEDED(f->CreatePathGeometry(&rest)) && SUCCEEDED(rest->Open(&sink)) &&
            SUCCEEDED(all->CombineWithGeometry(hole.Get(), D2D1_COMBINE_MODE_EXCLUDE, nullptr, sink.Get())) && SUCCEEDED(sink->Close()))
            d2d->FillGeometry(rest.Get(), brush_.Get());
    }
    // Разметка — на выделенном (её картинка — кадр этого монитора: точки поверхности = точки картинки)
    if (mine && docScreen_ == index) doc_.draw(d2d, clear, 1.0f);
    if (!none) {
        // Рамка — снаружи: тёмная 1 pt (видна на белом), поверх неё белая 1.5 pt
        const float bw = std::max(1.0f, std::round(t.captureBorder * 1.5f * s.scale)), ow = std::max(1.0f, std::round(s.scale));
        auto frame = [&](float out, float width, D2D1_COLOR_F c) {
            const D2D1_RECT_F r = D2D1::RectF(clear.left - out, clear.top - out, clear.right + out, clear.bottom + out);
            brush_->SetColor(c);
            if (corner > 0) d2d->DrawRoundedRectangle(D2D1::RoundedRect(r, corner + out, corner + out), brush_.Get(), width);
            else d2d->DrawRectangle(r, brush_.Get(), width);
        };
        frame(bw + ow * 0.5f, ow, D2D1::ColorF(0, 0, 0, 0.6f * (float)dim_.value()));
        frame(bw * 0.5f, bw, D2D1::ColorF(1, 1, 1, (float)dim_.value()));
        // Ручки — у «Выбора», пока фигура не выбрана [≈ Kadr]; белые кружки с тёмным ободком [M ⌘⇧5]
        const float ha = (float)handles_.value();
        if (mine && drag_ != Drag::New && doc_.tool() == MarkupDoc::Tool::Select && !doc_.hasSelection() && ha > 0.01f) {
            const float hr = t.captureHandle * s.scale * (0.6f + 0.4f * ha);
            const float cx = (clear.left + clear.right) * 0.5f, cy = (clear.top + clear.bottom) * 0.5f;
            const bool midX = clear.right - clear.left > hr * 8, midY = clear.bottom - clear.top > hr * 8;
            std::vector<D2D1_POINT_2F> pts{{clear.left, clear.top}, {clear.right, clear.top}, {clear.left, clear.bottom}, {clear.right, clear.bottom}};
            if (midX) pts.insert(pts.end(), {{cx, clear.top}, {cx, clear.bottom}});
            if (midY) pts.insert(pts.end(), {{clear.left, cy}, {clear.right, cy}});
            for (const auto& c : pts) {
                brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.28f * ha));
                d2d->FillEllipse(D2D1::Ellipse(c, hr + ow, hr + ow), brush_.Get());
                brush_->SetColor(D2D1::ColorF(1, 1, 1, ha));
                d2d->FillEllipse(D2D1::Ellipse(c, hr, hr), brush_.Get());
            }
        }
        // Размер в точках — у правого нижнего угла (снаружи, если внизу есть место); у подсветки окна — тоже [≈ Kadr]
        const RECT shown = mine ? sel_ : RECT{(LONG)std::lround(hoverL_.value()), (LONG)std::lround(hoverT_.value()), (LONG)std::lround(hoverR_.value()),
                                              (LONG)std::lround(hoverB_.value())};
        wchar_t size[48];
        swprintf_s(size, L"%ld × %ld", shown.right - shown.left, shown.bottom - shown.top);
        const Font font = design().font(t.captureLabel, s.scale, DWRITE_FONT_WEIGHT_MEDIUM);
        const float tw = design().measureRaw(font, size);
        const float ph = std::round(font.size * 1.7f), pw = std::round(tw + font.size * 1.2f), gap = std::round(6 * s.scale);
        float x = clear.right - pw, y = clear.bottom + gap + bw;
        if (y + ph > H) y = clear.bottom - gap - ph;
        x = std::clamp(x, gap, W - pw - gap);
        const D2D1_RECT_F label = D2D1::RectF(x, y, x + pw, y + ph);
        brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.62f));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(label, ph * 0.5f, ph * 0.5f), brush_.Get());
        brush_->SetColor(D2D1::ColorF(1, 1, 1, 1));
        design().drawTextRaw(d2d, design().font(t.captureLabel, s.scale, DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Center), size, label, brush_.Get(), false);
    }
    if (loupeOn() && PtInRect(&s.frame.rect, cursor_)) drawLoupe(s);
    d2d->EndDraw();
    d2d->SetTarget(nullptr);
    s.surface.present();
}

bool CaptureOverlay::loupeOn() const {
    if (!open_ || !env_.cfg->theme().island.captureLoupe) return false;
    if (mode_ == Mode::Live) return doc_.tool() == MarkupDoc::Tool::Select && !doc_.hasSelection() && (!hasSel_ || drag_ != Drag::None);
    return mode_ == Mode::Area;
}

void CaptureOverlay::drawLoupe(Screen& s) {
    // Квадрат со скруглёнными углами справа снизу от курсора (у края — с другой стороны): точки кадра крупно, без сглаживания,
    // тонкая сетка, точка под курсором — в рамке; ниже — «#RRGGBB» и координаты (C — цвет в буфер)
    const auto& t = env_.cfg->theme().island;
    auto* d2d = env_.dev->d2d.Get();
    const RECT& m = s.frame.rect;
    const float L = std::round(t.captureLoupeSize * s.scale), Z = std::max(2.0f, std::round(t.captureLoupeZoom * s.scale));
    int n = std::max(3, (int)(L / Z));
    if (n % 2 == 0) --n;
    const float side = n * Z;
    const float cx = (float)(cursor_.x - m.left), cy = (float)(cursor_.y - m.top);
    const float W = (float)s.frame.width, H = (float)s.frame.height, off = std::round(20 * s.scale), labelH = std::round(t.captureLoupeText * s.scale * 2.2f);
    float x = cx + off, y = cy + off;
    if (x + side > W) x = cx - off - side;
    if (y + side + labelH > H) y = cy - off - side - labelH;
    const D2D1_RECT_F box = D2D1::RectF(x, y, x + side, y + side);
    const float radius = std::round(side * 0.12f);
    auto* f = env_.dev->d2dFactory.Get();
    ComPtr<ID2D1RoundedRectangleGeometry> clip;
    f->CreateRoundedRectangleGeometry(D2D1::RoundedRect(box, radius, radius), &clip);
    brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.35f));
    d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(box.left - 1, box.top, box.right + 1, box.bottom + 3), radius + 1, radius + 1), brush_.Get());
    d2d->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), clip.Get()), nullptr);
    const int sx = (int)cx - n / 2, sy = (int)cy - n / 2;
    if (s.bitmap)
        d2d->DrawBitmap(s.bitmap.Get(), box, 1.0f, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR,
                        D2D1::RectF((float)sx, (float)sy, (float)(sx + n), (float)(sy + n)));
    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.08f));
    for (int i = 1; i < n; ++i) {
        d2d->FillRectangle(D2D1::RectF(box.left + i * Z, box.top, box.left + i * Z + 1, box.bottom), brush_.Get());
        d2d->FillRectangle(D2D1::RectF(box.left, box.top + i * Z, box.right, box.top + i * Z + 1), brush_.Get());
    }
    const D2D1_RECT_F mid = D2D1::RectF(box.left + (n / 2) * Z, box.top + (n / 2) * Z, box.left + (n / 2 + 1) * Z, box.top + (n / 2 + 1) * Z);
    brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.8f));
    d2d->DrawRectangle(D2D1::RectF(mid.left - 1, mid.top - 1, mid.right + 1, mid.bottom + 1), brush_.Get(), 1);
    brush_->SetColor(D2D1::ColorF(1, 1, 1, 1));
    d2d->DrawRectangle(mid, brush_.Get(), 1);
    d2d->PopLayer();
    brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.85f));
    d2d->DrawRoundedRectangle(D2D1::RoundedRect(box, radius, radius), brush_.Get(), std::max(1.0f, s.scale));
    // Подпись: цвет и координаты
    uint8_t px[4]{};
    testPixel(cursor_, px);
    wchar_t label[64];
    swprintf_s(label, L"#%02X%02X%02X   %ld, %ld", px[2], px[1], px[0], cursor_.x - m.left, cursor_.y - m.top);
    const Font font = design().font(t.captureLoupeText, s.scale, DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Center);
    const float lw = std::max(side, design().measureRaw(font, label) + labelH);
    const D2D1_RECT_F lr = D2D1::RectF(box.left + side / 2 - lw / 2, box.bottom + std::round(6 * s.scale), box.left + side / 2 + lw / 2,
                                       box.bottom + std::round(6 * s.scale) + labelH);
    brush_->SetColor(D2D1::ColorF(0, 0, 0, 0.72f));
    d2d->FillRoundedRectangle(D2D1::RoundedRect(lr, labelH / 2, labelH / 2), brush_.Get());
    // Кружок цвета слева
    const float dot = labelH * 0.42f;
    brush_->SetColor(D2D1::ColorF(px[2] / 255.0f, px[1] / 255.0f, px[0] / 255.0f, 1));
    d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(lr.left + labelH * 0.55f, (lr.top + lr.bottom) / 2), dot / 2, dot / 2), brush_.Get());
    brush_->SetColor(D2D1::ColorF(1, 1, 1, 1));
    design().drawTextRaw(d2d, font, label, D2D1::RectF(lr.left + labelH * 0.5f, lr.top, lr.right, lr.bottom), brush_.Get(), false);
}

// ───────────────────────── «вживую» ─────────────────────────

D2D1_POINT_2F CaptureOverlay::toDoc(POINT p) const {
    if (docScreen_ < 0 || docScreen_ >= (int)screens_.size()) return D2D1::Point2F((float)p.x, (float)p.y);
    const RECT& m = screens_[docScreen_]->frame.rect;
    return D2D1::Point2F((float)(p.x - m.left), (float)(p.y - m.top));
}

D2D1_RECT_F CaptureOverlay::docArea() const {
    if (!hasSel_ || docScreen_ < 0 || docScreen_ >= (int)screens_.size()) return D2D1::RectF();
    const RECT& m = screens_[docScreen_]->frame.rect;
    return D2D1::RectF((float)(sel_.left - m.left), (float)(sel_.top - m.top), (float)(sel_.right - m.left), (float)(sel_.bottom - m.top));
}

RECT CaptureOverlay::hoverTarget() const {
    if (hotWindow_ >= 0 && hotWindow_ < (int)windows_.size()) {
        // Окно — в пределах монитора под курсором (разметка — на одном мониторе)
        const int si = screenAt(cursor_);
        return si >= 0 ? intersect(windows_[hotWindow_].rect, screens_[si]->frame.rect) : windows_[hotWindow_].rect;
    }
    if (hotScreen_ >= 0 && hotScreen_ < (int)screens_.size()) return screens_[hotScreen_]->frame.rect;
    return RECT{};
}

void CaptureOverlay::liveChanged() {
    invalidate();
    if (onLiveChanged) onLiveChanged();
}

void CaptureOverlay::select(const RECT& r, int screen, HWND window, float corner) {
    if (screen < 0 || screen >= (int)screens_.size() || r.right - r.left < 1 || r.bottom - r.top < 1) return;
    hasSel_ = true;
    sel_ = r;
    selScreen_ = screen;
    selWindow_ = window;
    // Окно, обрезанное краем монитора, — с прямыми углами
    RECT in{};
    selCorner_ = window && IntersectRect(&in, &r, &screens_[screen]->frame.rect) && EqualRect(&in, &r) ? corner : 0.0f;
    if (screen != docScreen_) {
        // Разметка — на мониторе выделения: картинка — его замёрзший кадр (фигуры с прежнего монитора не переносятся)
        const FrozenScreen& f = screens_[screen]->frame;
        doc_.setImage(f.bgra, f.width, f.height, screens_[screen]->scale);
        docScreen_ = screen;
    }
    const RECT& m = screens_[screen]->frame.rect;
    doc_.areaChanged(RECT{r.left - m.left, r.top - m.top, r.right - m.left, r.bottom - m.top});
    hotWindow_ = hotScreen_ = -1;
    handles_.setTarget(1, env_.cfg->motion().island.captureHandles);
    liveChanged();
}

bool CaptureOverlay::ensureSelection() {
    if (!open_ || mode_ != Mode::Live) return false;
    if (hasSel_) return true;
    // [≈ Kadr] Return, Ctrl+C, Ctrl+S без выделения — окно под курсором (по рабочему столу — монитор)
    const int si = screenAt(cursor_);
    const int w = windowAt(cursor_);
    if (si < 0) return false;
    selAuto_ = true;
    if (w >= 0) select(intersect(windows_[w].rect, screens_[si]->frame.rect), si, windows_[w].hwnd, windows_[w].corner);
    else select(screens_[si]->frame.rect, si, nullptr, 0);
    return hasSel_;
}

bool CaptureOverlay::selectMonitorUnderCursor() {
    const int si = screenAt(cursor_);
    if (si < 0) return false;
    selAuto_ = true;
    select(screens_[si]->frame.rect, si, nullptr, 0);
    return true;
}

bool CaptureOverlay::exportSelection(std::vector<uint8_t>& bgra, UINT& w, UINT& h) {
    if (!ensureSelection() || docScreen_ < 0) return false;
    const RECT& m = screens_[docScreen_]->frame.rect;
    last_ = sel_; // Ctrl+Shift+Print Screen — эта же область сразу
    return doc_.render(RECT{sel_.left - m.left, sel_.top - m.top, sel_.right - m.left, sel_.bottom - m.top}, selCorner_, bgra, w, h);
}

void CaptureOverlay::setTool(MarkupDoc::Tool t) {
    doc_.setTool(t);
    liveChanged();
}

bool CaptureOverlay::escape() {
    // [≈ Kadr] шаг за шагом: протяжка, набор текста, выбранная фигура, инструмент — потом уже закрыть
    if (docPress_) {
        docPress_ = pressed_ = false;
        doc_.cancelDrag();
        if (GetCapture()) ReleaseCapture();
        liveChanged();
        return true;
    }
    if (drag_ != Drag::None) {
        hasSel_ = grabbedHas_;
        sel_ = grabbed_;
        drag_ = Drag::None;
        pressed_ = false;
        if (GetCapture()) ReleaseCapture();
        liveChanged();
        return true;
    }
    if (doc_.liveTextOn()) {
        doc_.toggleLiveText();
        return true;
    }
    if (doc_.deselect()) return true;
    if (doc_.tool() != MarkupDoc::Tool::Select) {
        setTool(MarkupDoc::Tool::Select);
        return true;
    }
    return false;
}

bool CaptureOverlay::hasKeyboard() const {
    const HWND fg = GetForegroundWindow();
    return std::any_of(screens_.begin(), screens_.end(), [fg](const auto& s) { return s->hwnd == fg; });
}

void CaptureOverlay::focus() {
    if (!open_ || mode_ != Mode::Live) return;
    const int si = std::max(0, screenAt(cursor_));
    if (si >= (int)screens_.size() || !screens_[si]->hwnd) return;
    activateWindowNow(screens_[si]->hwnd);
    if (hasKeyboard()) {
        if (!keyboardTaken_) TLOG("screenshot: live keyboard taken%s", wantKeyboard_ ? " (after a mouse event)" : "");
        keyboardTaken_ = true;
        wantKeyboard_ = false;
        return;
    }
    if (wantKeyboard_) return;
    // Windows отдаёт клавиатуру процессу, которому пришло последнее событие ввода; сочетание снимка из хука таким не
    // считается (впереди — прежняя программа). Курсор — над замёрзшим экраном: «пустое» движение мыши (0, 0) приходит нашему
    // окну, и с его WM_MOUSEMOVE клавиатура забирается (onMessage); не вышло — с первым настоящим движением
    wantKeyboard_ = true;
    TLOG("screenshot: live keyboard not given yet - asking with the mouse");
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dwExtraInfo=kTahoePointerReplay;
    in.mi.dwFlags = MOUSEEVENTF_MOVE;
    SendInput(1, &in, sizeof(in));
}

void CaptureOverlay::liveMouse(UINT msg, POINT p) {
    using Tool = MarkupDoc::Tool;
    const Tool tool = doc_.tool();
    const int under = screenAt(p);
    const float scale = under >= 0 ? screens_[under]->scale : 1.0f;
    switch (msg) {
    case WM_MOUSEMOVE: {
        cursor_ = p;
        if (docPress_) {
            doc_.drag(toDoc(p));
            break;
        }
        if (drag_ != Drag::None) {
            if (drag_ == Drag::New && newClick_) {
                // [≈ Kadr] 3 точки — уже протяжка (иначе отпустили — щелчок: окно или монитор)
                if (std::max(std::abs(p.x - press_.x), std::abs(p.y - press_.y)) < (LONG)std::lround(3 * scale)) break;
                newClick_ = false;
            }
            dragTo(p);
            break;
        }
        if (!hasSel_) {
            // Выделения нет — подсвечено окно под курсором (по рабочему столу — монитор)
            const int w = windowAt(p), sc = w < 0 ? under : -1;
            if (w != hotWindow_ || sc != hotScreen_) {
                hotWindow_ = w;
                hotScreen_ = sc;
                const RECT t = hoverTarget();
                const auto& sp = env_.cfg->motion().island.captureHover;
                if (!hoverShown_) {
                    hoverL_.snap(t.left), hoverT_.snap(t.top), hoverR_.snap(t.right), hoverB_.snap(t.bottom);
                    hoverShown_ = true;
                } else {
                    hoverL_.setTarget(t.left, sp), hoverT_.setTarget(t.top, sp), hoverR_.setTarget(t.right, sp), hoverB_.setTarget(t.bottom, sp);
                }
                invalidate();
            }
        }
        if (loupeOn()) invalidate();
        break;
    }
    case WM_LBUTTONDOWN: {
        // Открыто окошко плашки — закрывается, а нажатие идёт дальше: рисовать можно сразу [пользователь 05.11: «нужно,
        // чтобы можно было сразу рисовать, даже если развёрнуто окно выбора цвета»; у Kadr нажатие только закрывает его]
        if (onLivePress) onLivePress();
        pressed_ = true;
        press_ = p;
        cursor_ = p;
        // Рисуют, а выделения ещё нет — окно под курсором (или монитор) становится выделением, и сразу рисуем
        if (!hasSel_ && tool != Tool::Select) ensureSelection();
        // Разметка — первой: на выделении рисуют, «Выбором» берут фигуру; мимо выделения инструмент рисования молчит [≈ Kadr]
        if (hasSel_ && docScreen_ >= 0) {
            if (doc_.press(toDoc(p), docArea())) {
                docPress_ = true;
                SetCapture(screens_[docScreen_]->hwnd);
                break;
            }
            if (tool != Tool::Select) {
                pressed_ = false;
                break;
            }
        }
        // «Выбор»: края — растянуть, внутри своей области — сдвинуть, мимо (и внутри окна или монитора) — новая область,
        // щелчок — окно или монитор
        grabbed_ = sel_;
        grabbedHas_ = hasSel_;
        dragMoved_ = true; // протяжку ждёт newClick_ (порог 3 точки)
        grip_ = hasSel_ ? gripAt(p) : 0;
        int capture = selScreen_;
        if (grip_) {
            drag_ = Drag::Resize;
        } else if (hasSel_ && !selAuto_ && PtInRect(&sel_, p)) {
            drag_ = Drag::Move;
        } else {
            pressScreen_ = under;
            if (pressScreen_ < 0) {
                pressed_ = false;
                break;
            }
            drag_ = Drag::New;
            newClick_ = true;
            pressWindow_ = windowAt(p);
            capture = pressScreen_;
        }
        if (capture >= 0 && capture < (int)screens_.size()) SetCapture(screens_[capture]->hwnd);
        invalidate();
        break;
    }
    case WM_LBUTTONUP: {
        if (!pressed_) break;
        pressed_ = false;
        if (docPress_) {
            docPress_ = false;
            doc_.release(toDoc(p));
            if (GetCapture()) ReleaseCapture();
            liveChanged();
            break;
        }
        if (drag_ == Drag::None) break;
        const Drag was = drag_;
        const bool click = was == Drag::New && newClick_;
        if (!click) dragTo(p);
        drag_ = Drag::None;
        newClick_ = false;
        if (GetCapture()) ReleaseCapture();
        if (click) {
            // Щелчок: окно под точкой — выделено, по рабочему столу — монитор
            const int si = pressScreen_;
            selAuto_ = true;
            if (pressWindow_ >= 0 && pressWindow_ < (int)windows_.size())
                select(intersect(windows_[pressWindow_].rect, screens_[si]->frame.rect), si, windows_[pressWindow_].hwnd, windows_[pressWindow_].corner);
            else select(screens_[si]->frame.rect, si, nullptr, 0);
            break;
        }
        const bool big = sel_.right - sel_.left >= 4 && sel_.bottom - sel_.top >= 4;
        if (!big) {
            // Полоска в пару точек — как было до нажатия
            hasSel_ = grabbedHas_;
            sel_ = grabbed_;
            liveChanged();
            break;
        }
        // Своя область (протянули, растянули, сдвинули) — уже не окно: двигается и без скруглённых углов
        selAuto_ = false;
        select(sel_, selScreen_, nullptr, 0);
        break;
    }
    case WM_LBUTTONDBLCLK:
        // [≈ Kadr, ShareX] двойной щелчок «Выбором» внутри выделения — скопировать и закрыть
        if (tool == Tool::Select && hasSel_ && PtInRect(&sel_, p) && !doc_.hitTest(toDoc(p)) && onLiveKey) {
            pressed_ = false;
            drag_ = Drag::None;
            if (GetCapture()) ReleaseCapture();
            onLiveKey(VK_RETURN, false, false);
        } else {
            liveMouse(WM_LBUTTONDOWN, p);
        }
        break;
    case WM_RBUTTONUP:
        // [≈ Kadr] правая кнопка — один шаг Esc
        if (onLiveKey) onLiveKey(VK_ESCAPE, false, false);
        break;
    default: break;
    }
}

bool CaptureOverlay::liveKey(UINT msg, WPARAM wp) {
    const bool ctrl = GetKeyState(VK_CONTROL) < 0, shift = GetKeyState(VK_SHIFT) < 0;
    if (msg == WM_CHAR) {
        liveChar((wchar_t)wp, ctrl);
        return true;
    }
    if (msg == WM_KEYUP) return true;
    if (msg != WM_KEYDOWN && msg != WM_SYSKEYDOWN) return false;
    return liveKeyDown((UINT)wp, ctrl, shift);
}

void CaptureOverlay::liveChar(wchar_t c, bool ctrl) {
    if (!ctrl || c == 22) doc_.character(c); // Ctrl+буква — не текст (кроме Ctrl+V)
}

bool CaptureOverlay::liveKeyDown(UINT vk, bool ctrl, bool shift) {
    using Tool = MarkupDoc::Tool;
    if (doc_.editingText()) {
        // [≈ Kadr] набор текста: Return — закончить (следующий — скопировать), Shift+Return — новая строка; Esc и Ctrl+S —
        // закончить и дальше (App); остальное — тексту (WM_CHAR)
        if (vk == VK_RETURN && !shift) {
            doc_.finishText();
            liveChanged();
            return true;
        }
        if (vk == VK_ESCAPE || (ctrl && vk == 'S')) {
            doc_.finishText();
            liveChanged();
            return onLiveKey ? onLiveKey(vk, ctrl, shift) : true;
        }
        doc_.keyDown(vk, ctrl, shift);
        return true;
    }
    if (ctrl && vk == 'A') return selectMonitorUnderCursor();
    // Отмена, повтор, удалить фигуру, [ ] — разметке
    if (hasSel_ && doc_.keyDown(vk, ctrl, shift)) {
        liveChanged();
        return true;
    }
    // Esc, Return, Ctrl+C/S/… — App (сначала окошки острова, потом шаги Esc)
    if (vk == VK_ESCAPE || vk == VK_RETURN || ctrl) return onLiveKey ? onLiveKey(vk, ctrl, shift) : false;
    // Стрелки [≈ Kadr]: выделение — на точку (Shift — на 10)
    if (hasSel_ && (vk == VK_LEFT || vk == VK_RIGHT || vk == VK_UP || vk == VK_DOWN) && selScreen_ >= 0) {
        const LONG step = shift ? 10 : 1;
        const LONG dx = vk == VK_LEFT ? -step : vk == VK_RIGHT ? step : 0, dy = vk == VK_UP ? -step : vk == VK_DOWN ? step : 0;
        const RECT& m = screens_[selScreen_]->frame.rect;
        const LONG w = sel_.right - sel_.left, h = sel_.bottom - sel_.top;
        const LONG x = std::clamp(sel_.left + dx, m.left, m.right - w), y = std::clamp(sel_.top + dy, m.top, m.bottom - h);
        selAuto_ = false;
        select(RECT{x, y, x + w, y + h}, selScreen_, nullptr, 0);
        return true;
    }
    if (vk == 'C' && !shift) {
        key('C'); // цвет точки под лупой — в буфер
        return true;
    }
    // Инструменты [≈ Kadr: V A L R O P M G T N B E U I X; маркер — H]
    struct K {
        UINT vk;
        Tool t;
        int blur;
    };
    static const K keys[] = {{'V', Tool::Select, -1}, {'A', Tool::Arrow, -1},  {'L', Tool::Line, -1},  {'R', Tool::Rect, -1},
                             {'O', Tool::Oval, -1},   {'P', Tool::Pen, -1},    {'M', Tool::Eraser, -1}, {'G', Tool::Loupe, -1},
                             {'T', Tool::Text, -1},   {'N', Tool::Step, -1},   {'B', Tool::Blur, 0},    {'E', Tool::Blur, 1},
                             {'U', Tool::Blur, 2},    {'I', Tool::Blur, 3},    {'X', Tool::Hide, -1},   {'H', Tool::Highlighter, -1}};
    for (const K& k : keys)
        if (k.vk == vk) {
            if (k.blur >= 0) doc_.setBlurKind((MarkupDoc::BlurKind)k.blur);
            setTool(k.t);
            return true;
        }
    // Цвета 1–6 и прочее — App (палитра острова)
    return onLiveKey ? onLiveKey(vk, ctrl, shift) : false;
}

// ───────────────────────── вырезка ─────────────────────────

bool CaptureOverlay::crop(const RECT& want, float corner, std::vector<uint8_t>& bgra, UINT& w, UINT& h) const {
    std::vector<const FrozenScreen*> frames;
    for (const auto& s : screens_) frames.push_back(&s->frame);
    return cropFrozen(frames, want, corner, bgra, w, h);
}

void CaptureOverlay::raise() {
    // Остров — наверх, мы — сразу под него (ни одного кадра, где мы над ним)
    if (env_.raiseAbove) env_.raiseAbove();
    for (auto& s : screens_)
        if (s->shown) SetWindowPos(s->hwnd, insertAfter(), 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

// ───────────────────────── самопроверка ─────────────────────────

void CaptureOverlay::testMove(POINT at) { mouse(WM_MOUSEMOVE, at); }

void CaptureOverlay::testDrag(POINT from, POINT to) {
    mouse(WM_MOUSEMOVE, from);
    mouse(WM_LBUTTONDOWN, from);
    mouse(WM_MOUSEMOVE, POINT{(from.x + to.x) / 2, (from.y + to.y) / 2});
    mouse(WM_LBUTTONUP, to);
}

void CaptureOverlay::testClick(POINT at) {
    mouse(WM_MOUSEMOVE, at);
    mouse(WM_LBUTTONDOWN, at);
    mouse(WM_LBUTTONUP, at);
}

bool CaptureOverlay::testShown() const {
    return open_ && std::all_of(screens_.begin(), screens_.end(), [](const auto& s) { return s->shown && IsWindowVisible(s->hwnd); });
}

bool CaptureOverlay::testPixel(POINT p, uint8_t out[4]) const {
    for (const auto& s : screens_) {
        if (!PtInRect(&s->frame.rect, p)) continue;
        const size_t x = (size_t)(p.x - s->frame.rect.left), y = (size_t)(p.y - s->frame.rect.top);
        if (x >= s->frame.width || y >= s->frame.height) return false;
        memcpy(out, s->frame.bgra.data() + (y * s->frame.width + x) * 4, 4);
        return true;
    }
    return false;
}

} // namespace tahoe
