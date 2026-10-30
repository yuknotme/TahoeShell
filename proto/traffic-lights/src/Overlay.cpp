#include "Overlay.h"

#include <climits>
#include <cmath>
#include <mutex>

using Microsoft::WRL::ComPtr;

namespace tl {

// Числа — из config/theme.json: кнопка 14, шаг 23, центр первой в 16.5 от края окна (desktopWindows), цвета —
// settings.traffic*, серые у неактивного окна — prefs trafficInactive (тёмный заголовок: белый 0.19 / кромка 0.215,
// светлый: чёрный 0.146 / 0.162). Подложка вокруг светофора слева — 5 от кнопок
constexpr float kD = 14.0f, kPitch = 23.0f, kInset = 16.5f, kPad = 5.0f;
static const Color kLights[3] = {{0.984f, 0.357f, 0.369f, 1}, {0.980f, 0.792f, 0.263f, 1}, {0.290f, 0.784f, 0.353f, 1}};
static const Color kRims[3] = {{0.984f, 0.267f, 0.267f, 1}, {0.965f, 0.749f, 0.259f, 1}, {0.286f, 0.729f, 0.125f, 1}};

constexpr UINT WM_APP_DONE = WM_APP + 50;
constexpr UINT_PTR kTimerSample = 1, kTimerAction = 2, kTimerReprobe = 3, kTimerReprobeLate = 4;

static thread_local Overlay* t_self = nullptr;

static ID2D1Factory* d2d() {
    static ID2D1Factory* f = [] {
        ID2D1Factory* p = nullptr;
        D2D1_FACTORY_OPTIONS o{};
        D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, __uuidof(ID2D1Factory), &o, (void**)&p);
        return p;
    }();
    return f;
}

static const wchar_t* kClass = L"TLProtoOverlay";

UINT Overlay::testMessage() {
    static UINT m = RegisterWindowMessageW(L"TrafficLightsProto.Test");
    return m;
}

Overlay::Overlay(HWND target, OverlayOptions opt) : target_(target), opt_(opt) {
    POINT none{INT_MIN, INT_MIN};
    lastLights_ = lastMask_ = none;
}

Overlay::~Overlay() {
    stop();
    join();
}

void Overlay::start() { th_ = std::thread([this] { threadMain(); }); }

void Overlay::stop() {
    quit_ = true;
    if (DWORD t = tid_) PostThreadMessageW(t, WM_QUIT, 0, 0);
}

void Overlay::join() {
    if (th_.joinable()) th_.join();
}

std::vector<MoveRecord> Overlay::moves() {
    std::lock_guard lk(mx_);
    return moves_;
}

Buttons Overlay::buttons() {
    std::lock_guard lk(mx_);
    return buttons_;
}

std::wstring Overlay::summary() {
    std::lock_guard lk(mx_);
    wchar_t buf[160];
    swprintf_s(buf, L" фон #%02X%02X%02X", (int)lround(bg_.r * 255), (int)lround(bg_.g * 255), (int)lround(bg_.b * 255));
    return name_ + L": " + describe(buttons_) + buf;
}

POINT Overlay::redCenterScreen() {
    RECT wr;
    GetWindowRect(target_, &wr);
    std::lock_guard lk(mx_);
    const Geo& g = geo_;
    const float s = g.scale;
    if (opt_.side == Side::Right) {
        const float frameRight = (float)wr.right - g.frameRightInset;
        return POINT{(LONG)lround(frameRight - kInset * s - 2 * kPitch * s), (LONG)lround(wr.top + g.cyRel)};
    }
    return POINT{(LONG)lround(wr.left + g.frameLeftInset + kInset * s), (LONG)lround(wr.top + g.cyRel)};
}

void Overlay::Canvas::ensure(int nw, int nh) {
    if (dc && nw == w && nh == h) return;
    release();
    w = std::max(1, nw), h = std::max(1, nh);
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = w;
    bi.bmiHeader.biHeight = -h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    dc = CreateCompatibleDC(nullptr);
    bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    old = SelectObject(dc, bmp);
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                                                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    d2d()->CreateDCRenderTarget(&props, &rt);
}

void Overlay::Canvas::release() {
    rt.Reset();
    if (dc) {
        SelectObject(dc, old);
        DeleteObject(bmp);
        DeleteDC(dc);
    }
    dc = nullptr, bmp = nullptr, bits = nullptr, w = h = 0;
}

bool Overlay::waitOrQuit(DWORD ms) {
    const double end = nowMs() + ms;
    for (;;) {
        if (quit_) return false;
        const double left = end - nowMs();
        if (left <= 0) return true;
        if (MsgWaitForMultipleObjects(0, nullptr, FALSE, (DWORD)left + 1, QS_ALLINPUT) == WAIT_OBJECT_0) {
            MSG m;
            while (PeekMessageW(&m, nullptr, 0, 0, PM_REMOVE)) {
                if (m.message == WM_QUIT) return false;
                DispatchMessageW(&m);
            }
        }
    }
}

void Overlay::threadMain() {
    t_self = this;
    tid_ = GetCurrentThreadId();
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
    targetTid_ = GetWindowThreadProcessId(target_, &targetPid_);
    {
        wchar_t buf[600];
        swprintf_s(buf, L"%s «%.60s» [%s] %p", baseName(exeOfWindow(target_)).c_str(), titleOf(target_).c_str(), classOf(target_).c_str(),
                   (void*)target_);
        name_ = buf;
    }
    // Окно могло только что появиться и ещё не нарисовать заголовок — несколько попыток
    Buttons b;
    for (int attempt = 0; attempt < 4 && !quit_; ++attempt) {
        b = probeAll(target_, opt_.allowUia);
        if (b.any() || b.source == L"hung" || !IsWindow(target_)) break;
        if (!waitOrQuit(500)) break;
    }
    {
        std::lock_guard lk(mx_);
        buttons_ = b;
    }
    logf(L"[%p] опрос: %s", (void*)target_, (name_ + L": " + describe(b)).c_str());
    if (!b.any() || quit_) {
        state_ = 2;
    } else {
        zoomed_ = IsZoomed(target_) != 0;
        computeGeometry();
        createWindows();
        if (!lightsWnd_) {
            logf(L"[%p] окно-накладку создать не вышло: %lu", (void*)target_, GetLastError());
            state_ = 2;
        } else {
            sampleBackground();
            active_ = false;
            updateActive();
            render();
            place();
            installHooks();
            state_ = 1;
            MSG m;
            while (!quit_ && GetMessageW(&m, nullptr, 0, 0) > 0) {
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
            for (HWINEVENTHOOK h : hooks_) UnhookWinEvent(h);
            hooks_.clear();
            if (maskWnd_ && IsWindow(maskWnd_)) DestroyWindow(maskWnd_);
            if (lightsWnd_ && IsWindow(lightsWnd_)) DestroyWindow(lightsWnd_);
            state_ = 3;
        }
    }
    lightsCanvas_.release();
    maskCanvas_.release();
    CoUninitialize();
    if (opt_.notifyThread) PostThreadMessageW(opt_.notifyThread, WM_APP_DONE, 0, (LPARAM)target_);
    t_self = nullptr;
}

void Overlay::computeGeometry() {
    Buttons b;
    {
        std::lock_guard lk(mx_);
        b = buttons_;
    }
    Geo g;
    const RECT u = b.unionRect();
    g.relUnion = RECT{u.left - b.window.right, u.top - b.window.top, u.right - b.window.right, u.bottom - b.window.top};
    g.cyRel = (u.top + u.bottom) * 0.5f - b.window.top;
    g.frameLeftInset = b.frame.left - b.window.left;
    g.frameRightInset = b.window.right - b.frame.right;
    g.frameTopInset = b.frame.top - b.window.top;
    g.zoomed = IsZoomed(target_) != 0;
    const UINT dpi = GetDpiForWindow(target_);
    g.scale = dpi ? dpi / 96.0f : 1.0f;
    g.dpi = dpi;
    const float s = g.scale;
    const int groupH = (int)lround((kD + 2 * kPad) * s);
    if (opt_.side == Side::Right) {
        // Светофор — у правого края окна, как у Mac слева: зелёная в 16.5 от края. Родные кнопки уже группы (у окна только
        // «закрыть») — подложка шире влево
        const int need = (int)lround((kInset + 2 * kPitch + kD / 2 + kPad) * s) - g.frameRightInset - g.relUnion.right;
        if (g.relUnion.right - g.relUnion.left < need) g.relUnion.left = g.relUnion.right - need;
        if (g.relUnion.bottom - g.relUnion.top < groupH) {
            const int c = (int)lround(g.cyRel);
            g.relUnion.top = c - groupH / 2, g.relUnion.bottom = g.relUnion.top + groupH;
        }
        g.lightsSize = SIZE{g.relUnion.right - g.relUnion.left, g.relUnion.bottom - g.relUnion.top};
    } else {
        g.lightsSize = SIZE{(LONG)lround((2 * kPitch + kD + 2 * kPad) * s), groupH};
        g.maskSize = SIZE{g.relUnion.right - g.relUnion.left, g.relUnion.bottom - g.relUnion.top};
    }
    std::lock_guard lk(mx_);
    geo_ = g;
}

LRESULT CALLBACK Overlay::staticWndProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) SetWindowLongPtrW(w, GWLP_USERDATA, (LONG_PTR)((CREATESTRUCTW*)lp)->lpCreateParams);
    auto* self = (Overlay*)GetWindowLongPtrW(w, GWLP_USERDATA);
    return self ? self->wndProc(w, msg, wp, lp) : DefWindowProcW(w, msg, wp, lp);
}

void Overlay::createWindows() {
    static std::once_flag once;
    std::call_once(once, [] {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = staticWndProc;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.lpszClassName = kClass;
        RegisterClassExW(&wc);
    });
    DWORD ex = WS_EX_LAYERED | WS_EX_NOACTIVATE | WS_EX_TOOLWINDOW, st = WS_POPUP;
    if (GetWindowLongW(target_, GWL_EXSTYLE) & WS_EX_TOPMOST) ex |= WS_EX_TOPMOST;
    if (opt_.child) st = WS_CHILD | WS_CLIPSIBLINGS, ex = WS_EX_LAYERED | WS_EX_NOACTIVATE;
    const Geo g = geo_;
    // Владелец — окно программы: накладка всегда прямо над ним и уходит вместе с ним при сворачивании
    lightsWnd_ = CreateWindowExW(ex, kClass, L"TL lights", st, 0, 0, g.lightsSize.cx, g.lightsSize.cy, target_, nullptr,
                                 GetModuleHandleW(nullptr), this);
    if (lightsWnd_ && opt_.side == Side::Left)
        maskWnd_ = CreateWindowExW(ex, kClass, L"TL mask", st, 0, 0, g.maskSize.cx, g.maskSize.cy, target_, nullptr,
                                   GetModuleHandleW(nullptr), this);
    if (opt_.child && lightsWnd_) SetWindowPos(lightsWnd_, HWND_TOP, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
}

void Overlay::installHooks() {
    auto add = [&](DWORD a, DWORD b, DWORD pid) {
        if (HWINEVENTHOOK h = SetWinEventHook(a, b, nullptr, staticWinEvent, pid, 0, WINEVENT_OUTOFCONTEXT)) hooks_.push_back(h);
    };
    if (opt_.follow) add(EVENT_OBJECT_LOCATIONCHANGE, EVENT_OBJECT_LOCATIONCHANGE, opt_.hookGlobal ? 0 : targetPid_);
    add(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, 0);
    add(EVENT_SYSTEM_MOVESIZESTART, EVENT_SYSTEM_MOVESIZEEND, 0);
    add(EVENT_SYSTEM_MINIMIZESTART, EVENT_SYSTEM_MINIMIZEEND, 0);
    add(EVENT_OBJECT_DESTROY, EVENT_OBJECT_HIDE, 0);
    add(EVENT_OBJECT_CLOAKED, EVENT_OBJECT_UNCLOAKED, 0);
}

void CALLBACK Overlay::staticWinEvent(HWINEVENTHOOK, DWORD ev, HWND h, LONG obj, LONG child, DWORD, DWORD) {
    if (t_self) t_self->onEvent(ev, h, obj, child);
}

void Overlay::onEvent(DWORD ev, HWND h, LONG obj, LONG child) {
    if (ev == EVENT_SYSTEM_FOREGROUND) {
        updateActive();
        return;
    }
    if (h != target_ || obj != OBJID_WINDOW || child != CHILDID_SELF) return;
    switch (ev) {
    case EVENT_OBJECT_LOCATIONCHANGE: place(qpcNow()); break;
    case EVENT_SYSTEM_MOVESIZESTART: inMoveSize_ = true; break;
    case EVENT_SYSTEM_MOVESIZEEND:
        inMoveSize_ = false;
        place();
        break;
    case EVENT_SYSTEM_MINIMIZESTART: updateVisibility(); break;
    case EVENT_SYSTEM_MINIMIZEEND:
        updateVisibility();
        SetTimer(lightsWnd_, kTimerReprobe, 150, nullptr);
        SetTimer(lightsWnd_, kTimerReprobeLate, 700, nullptr);
        break;
    case EVENT_OBJECT_DESTROY: PostQuitMessage(0); break;
    case EVENT_OBJECT_SHOW:
    case EVENT_OBJECT_HIDE:
    case EVENT_OBJECT_CLOAKED:
    case EVENT_OBJECT_UNCLOAKED: updateVisibility(); break;
    }
}

void Overlay::updateVisibility() {
    if (!lightsWnd_) return;
    const bool vis = IsWindow(target_) && IsWindowVisible(target_) && !IsIconic(target_) && !isCloaked(target_) && !coversMonitor(target_);
    if (vis == visible_) return;
    visible_ = vis;
    if (vis) {
        lastLights_ = lastMask_ = POINT{INT_MIN, INT_MIN};
        place();
    }
    for (HWND w : {lightsWnd_, maskWnd_})
        if (w) ShowWindow(w, vis ? SW_SHOWNOACTIVATE : SW_HIDE);
}

void Overlay::place(int64_t eventQpc) {
    if (!lightsWnd_) return;
    RECT wr;
    if (!GetWindowRect(target_, &wr)) return;
    const bool z = IsZoomed(target_) != 0;
    const UINT dpi = GetDpiForWindow(target_);
    if (z != zoomed_ || (dpi && dpi != geo_.dpi)) {
        zoomed_ = z;
        geo_.dpi = dpi; // новый опрос — после того как программа перестроит заголовок
        SetTimer(lightsWnd_, kTimerReprobe, 120, nullptr);
        SetTimer(lightsWnd_, kTimerReprobeLate, 700, nullptr); // Electron перестраивает заголовок не сразу — ещё раз позже
    }
    if (!visible_) {
        updateVisibility();
        if (!visible_) return;
    } else if (coversMonitor(target_)) {
        updateVisibility();
        return;
    }
    const Geo& g = geo_;
    const float s = g.scale;
    POINT lp, mp{};
    if (opt_.side == Side::Right) {
        lp = POINT{wr.right + g.relUnion.left, wr.top + g.relUnion.top};
    } else {
        lp = POINT{(LONG)lround(wr.left + g.frameLeftInset + kInset * s - kD * s / 2 - kPad * s),
                   (LONG)lround(wr.top + g.cyRel - g.lightsSize.cy / 2.0f)};
        mp = POINT{wr.right + g.relUnion.left, wr.top + g.relUnion.top};
    }
    if (opt_.child) {
        MapWindowPoints(nullptr, target_, &lp, 1);
        MapWindowPoints(nullptr, target_, &mp, 1);
    }
    const UINT flags = SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE | SWP_NOOWNERZORDER;
    const bool moveL = lp.x != lastLights_.x || lp.y != lastLights_.y;
    const bool moveM = maskWnd_ && (mp.x != lastMask_.x || mp.y != lastMask_.y);
    if (moveL && moveM) {
        HDWP dw = BeginDeferWindowPos(2);
        if (dw) dw = DeferWindowPos(dw, lightsWnd_, nullptr, lp.x, lp.y, 0, 0, flags);
        if (dw) dw = DeferWindowPos(dw, maskWnd_, nullptr, mp.x, mp.y, 0, 0, flags);
        if (dw) EndDeferWindowPos(dw);
    } else if (moveL) {
        SetWindowPos(lightsWnd_, nullptr, lp.x, lp.y, 0, 0, flags);
    } else if (moveM) {
        SetWindowPos(maskWnd_, nullptr, mp.x, mp.y, 0, 0, flags);
    }
    lastLights_ = lp, lastMask_ = mp;
    if (opt_.logMoves && eventQpc) {
        std::lock_guard lk(mx_);
        moves_.push_back(MoveRecord{eventQpc, qpcNow(), (int)wr.left, (int)wr.top});
    }
}

void Overlay::updateActive() {
    HWND fg = GetForegroundWindow();
    const bool a = fg && (fg == target_ || GetAncestor(fg, GA_ROOTOWNER) == target_);
    if (a && !sharedQueueLogged_ && lightsWnd_) {
        // Общая ли у нас с программой очередь ввода: активное окно «нашей» очереди — её окно
        GUITHREADINFO gi{sizeof(gi)};
        GetGUIThreadInfo(tid_, &gi);
        logf(L"[%p] очередь ввода с программой: %s", (void*)target_, gi.hwndActive == target_ ? L"общая (как AttachThreadInput)" : L"своя");
        sharedQueueLogged_ = true;
    }
    if (a == active_) return;
    active_ = a;
    render();
    // Заголовок перекрашивается у программы чуть позже события — цвет подложки берём ещё раз
    if (lightsWnd_) SetTimer(lightsWnd_, kTimerSample, 160, nullptr);
}

static bool readPixels3x3(HDC src, int x, int y, Color& out) {
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = 3;
    bi.bmiHeader.biHeight = -3;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HDC mem = CreateCompatibleDC(src);
    HBITMAP bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    HGDIOBJ old = SelectObject(mem, bmp);
    const bool ok = BitBlt(mem, 0, 0, 3, 3, src, x - 1, y - 1, SRCCOPY) != 0;
    if (ok) {
        float r = 0, g = 0, b = 0;
        const uint8_t* p = (const uint8_t*)bits;
        for (int i = 0; i < 9; ++i) b += p[i * 4], g += p[i * 4 + 1], r += p[i * 4 + 2];
        out = Color{r / 9 / 255, g / 9 / 255, b / 9 / 255, 1};
    }
    SelectObject(mem, old);
    DeleteObject(bmp);
    DeleteDC(mem);
    return ok;
}

void Overlay::sampleBackground() {
    RECT wr;
    if (!GetWindowRect(target_, &wr)) return;
    const Geo g = geo_;
    // Пустое место заголовка левее родных кнопок, на середине их ряда
    POINT p{wr.right + g.relUnion.left - (LONG)lround(6 * g.scale), (LONG)lround(wr.top + g.cyRel)};
    Color c;
    bool ok = false;
    const wchar_t* how = L"";
    HWND at = WindowFromPoint(p);
    if (at && GetAncestor(at, GA_ROOT) == target_) {
        HDC scr = GetDC(nullptr);
        ok = readPixels3x3(scr, p.x, p.y, c);
        ReleaseDC(nullptr, scr);
        how = L"экран";
    }
    if (!ok) {
        // Место закрыто другим окном — картинку самого окна просим у Windows (DWM отдаёт и окна DirectX)
        const int w = wr.right - wr.left, h = std::min<int>(wr.bottom - wr.top, g.relUnion.bottom + 16);
        BITMAPINFO bi{};
        bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
        bi.bmiHeader.biWidth = w;
        bi.bmiHeader.biHeight = -h;
        bi.bmiHeader.biPlanes = 1;
        bi.bmiHeader.biBitCount = 32;
        void* bits = nullptr;
        HDC mem = CreateCompatibleDC(nullptr);
        HBITMAP bmp = CreateDIBSection(mem, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        HGDIOBJ old = SelectObject(mem, bmp);
        if (bmp && PrintWindow(target_, mem, PW_RENDERFULLCONTENT)) ok = readPixels3x3(mem, p.x - wr.left, p.y - wr.top, c);
        SelectObject(mem, old);
        DeleteObject(bmp);
        DeleteDC(mem);
        how = L"PrintWindow";
    }
    if (!ok) return;
    const bool changed = std::fabs(c.r - bg_.r) + std::fabs(c.g - bg_.g) + std::fabs(c.b - bg_.b) > 0.01f;
    {
        std::lock_guard lk(mx_);
        bg_ = c;
    }
    if (changed)
        logf(L"[%p] фон заголовка #%02X%02X%02X (%s, %s)", (void*)target_, (int)lround(c.r * 255), (int)lround(c.g * 255),
             (int)lround(c.b * 255), how, active_ ? L"активно" : L"неактивно");
}

static D2D1_COLOR_F d2c(Color c) { return D2D1::ColorF(c.r, c.g, c.b, c.a); }

void Overlay::drawLights(ID2D1RenderTarget* rt, float ox, float oy) {
    const float s = geo_.scale, d = kD * s, pitch = kPitch * s, rw = std::max(1.0f, s);
    const bool lit = active_ || hover_ || testActive_ || testHover_ || opt_.forceActive || opt_.forceHover || press_ >= 0;
    const bool glyphs = hover_ || testHover_ || opt_.forceHover || press_ >= 0;
    const bool dark = luma(bg_) < 0.5f;
    const Color k = dark ? Color{1, 1, 1, 1} : Color{0, 0, 0, 1};
    for (int i = 0; i < 3; ++i) {
        const float cx = ox + i * pitch, cy = oy;
        const bool enabled = buttons_.has[i];
        Color mid, rim;
        if (lit && enabled) {
            mid = kLights[i], rim = kRims[i];
            if (press_ == i) mid = mix(mid, Color{0, 0, 0, 1}, 0.18f), rim = mix(rim, Color{0, 0, 0, 1}, 0.18f);
        } else {
            mid = mix(bg_, k, dark ? 0.19f : 0.146f), rim = mix(bg_, k, dark ? 0.215f : 0.162f);
        }
        ComPtr<ID2D1SolidColorBrush> br;
        rt->CreateSolidColorBrush(d2c(rim), &br);
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), d / 2, d / 2), br.Get());
        br->SetColor(d2c(mid));
        rt->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), d / 2 - rw, d / 2 - rw), br.Get());
        if (!glyphs || !enabled || !lit) continue;
        br->SetColor(D2D1::ColorF(0, 0, 0, 0.55f));
        const float q = d * 0.22f, sw = std::max(1.0f, 1.1f * s);
        if (i == 0) {
            rt->DrawLine(D2D1::Point2F(cx - q, cy - q), D2D1::Point2F(cx + q, cy + q), br.Get(), sw);
            rt->DrawLine(D2D1::Point2F(cx - q, cy + q), D2D1::Point2F(cx + q, cy - q), br.Get(), sw);
        } else {
            rt->DrawLine(D2D1::Point2F(cx - q * 1.2f, cy), D2D1::Point2F(cx + q * 1.2f, cy), br.Get(), sw);
            if (i == 2) rt->DrawLine(D2D1::Point2F(cx, cy - q * 1.2f), D2D1::Point2F(cx, cy + q * 1.2f), br.Get(), sw);
        }
    }
}

void Overlay::renderWindow(HWND w, Canvas& c, bool lights, bool mask) {
    if (!w) return;
    const Geo& g = geo_;
    const SIZE sz = w == lightsWnd_ ? g.lightsSize : g.maskSize;
    c.ensure(sz.cx, sz.cy);
    if (!c.rt) return;
    RECT rc{0, 0, c.w, c.h};
    c.rt->BindDC(c.dc, &rc);
    c.rt->BeginDraw();
    c.rt->Clear(D2D1::ColorF(0, 0, 0, 0));
    ComPtr<ID2D1SolidColorBrush> br;
    c.rt->CreateSolidColorBrush(d2c(bg_), &br);
    if (mask) {
        // Подложка — по форме окна: скруглённый угол Windows 11 (8 пикс при 100 %) и рамка 1 пикс остаются видны
        // (прямоугольная подложка срезала угол окна квадратом поверх обоев)
        const float s = g.scale;
        const float inset = g.zoomed ? 0.0f : std::max(1.0f, s);
        const float radius = g.zoomed ? 0.0f : 8.0f * s - inset;
        const float right = (float)(-g.frameRightInset - g.relUnion.left) - inset;
        const float top = (float)(g.frameTopInset - g.relUnion.top) + inset;
        ComPtr<ID2D1RoundedRectangleGeometry> geo;
        d2d()->CreateRoundedRectangleGeometry(D2D1::RoundedRect(D2D1::RectF(-1000.0f, top, right, top + 1000.0f), radius, radius), &geo);
        if (geo) c.rt->FillGeometry(geo.Get(), br.Get());
    }
    if (lights) {
        const float s = g.scale;
        float ox, oy;
        if (opt_.side == Side::Right) {
            // Зелёная — в 16.5 от видимого правого края окна
            const float frameRightInWnd = (float)(-g.frameRightInset - g.relUnion.left);
            ox = frameRightInWnd - kInset * s - 2 * kPitch * s;
            oy = g.cyRel - g.relUnion.top;
        } else {
            ox = kPad * s + kD * s / 2;
            oy = c.h / 2.0f;
            // Подложка цвета заголовка закрывает то, что программа нарисовала под светофором; без неё — почти прозрачная,
            // только чтобы наведение не терялось между кнопками
            if (!opt_.leftPatch) br->SetColor(D2D1::ColorF(bg_.r, bg_.g, bg_.b, 1.0f / 255));
            c.rt->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(0, 0, (float)c.w, (float)c.h), c.h / 2.0f, c.h / 2.0f), br.Get());
        }
        drawLights(c.rt.Get(), ox, oy);
    }
    c.rt->EndDraw();
    POINT src{0, 0};
    SIZE size{c.w, c.h};
    BLENDFUNCTION bf{AC_SRC_OVER, 0, 255, AC_SRC_ALPHA};
    UpdateLayeredWindow(w, nullptr, nullptr, &size, c.dc, &src, 0, &bf, ULW_ALPHA);
}

void Overlay::render() {
    if (!lightsWnd_) return;
    renderWindow(lightsWnd_, lightsCanvas_, true, opt_.side == Side::Right);
    if (maskWnd_) renderWindow(maskWnd_, maskCanvas_, false, true);
}

int Overlay::lightAt(HWND w, int x, int y) {
    if (w != lightsWnd_) return -1;
    const Geo& g = geo_;
    const float s = g.scale;
    float ox, oy;
    if (opt_.side == Side::Right) {
        ox = (float)(-g.frameRightInset - g.relUnion.left) - kInset * s - 2 * kPitch * s;
        oy = g.cyRel - g.relUnion.top;
    } else {
        ox = kPad * s + kD * s / 2, oy = g.lightsSize.cy / 2.0f;
    }
    for (int i = 0; i < 3; ++i)
        if (std::hypot(x - (ox + i * kPitch * s), y - oy) <= kD * s / 2 + 2 * s) return i;
    return -1;
}

void Overlay::act(int k) {
    if (k < 0 || k > 2 || !buttons_.has[k]) return;
    static const wchar_t* names[3] = {L"закрыть", L"свернуть", L"развернуть/вернуть"};
    pendingWasZoomed_ = IsZoomed(target_) != 0;
    WPARAM cmd = k == BtnClose ? SC_CLOSE : k == BtnMin ? SC_MINIMIZE : pendingWasZoomed_ ? SC_RESTORE : SC_MAXIMIZE;
    const BOOL ok = PostMessageW(target_, WM_SYSCOMMAND, cmd, 0);
    logf(L"[%p] щелчок «%s» → WM_SYSCOMMAND 0x%04X: %s", (void*)target_, names[k], (unsigned)cmd, ok ? L"отправлено" : L"не отправилось");
    pendingAct_ = k;
    SetTimer(lightsWnd_, kTimerAction, k == BtnClose ? 1500 : 700, nullptr);
}

void Overlay::checkAction() {
    const int k = pendingAct_;
    pendingAct_ = -1;
    if (k < 0) return;
    if (k == BtnClose) {
        const bool gone = !IsWindow(target_) || !IsWindowVisible(target_);
        logf(L"[%p] итог «закрыть»: %s", (void*)target_, gone ? L"окно закрылось/спряталось" : L"окно на месте (вопрос о сохранении?)");
    } else if (k == BtnMin) {
        if (IsIconic(target_) || !IsWindowVisible(target_)) {
            logf(L"[%p] итог «свернуть»: свернулось", (void*)target_);
        } else {
            ShowWindowAsync(target_, SW_MINIMIZE);
            logf(L"[%p] итог «свернуть»: WM_SYSCOMMAND не сработал → ShowWindowAsync", (void*)target_);
        }
    } else {
        const bool z = IsZoomed(target_) != 0;
        if (z != pendingWasZoomed_) {
            logf(L"[%p] итог «развернуть»: %s", (void*)target_, z ? L"развёрнуто" : L"возвращено");
        } else {
            ShowWindowAsync(target_, pendingWasZoomed_ ? SW_RESTORE : SW_MAXIMIZE);
            logf(L"[%p] итог «развернуть»: WM_SYSCOMMAND не сработал → ShowWindowAsync", (void*)target_);
        }
    }
}

void Overlay::reprobe() {
    if (!IsWindow(target_) || IsIconic(target_)) return;
    Buttons b = probeAll(target_, opt_.allowUia);
    if (!b.any()) {
        logf(L"[%p] новый опрос: кнопок нет — оставляю прежние", (void*)target_);
        return;
    }
    {
        std::lock_guard lk(mx_);
        buttons_ = b;
    }
    computeGeometry();
    lastLights_ = lastMask_ = POINT{INT_MIN, INT_MIN};
    render();
    place();
    sampleBackground();
    render();
    logf(L"[%p] новый опрос (%s): %s", (void*)target_, zoomed_ ? L"развёрнуто" : L"обычное", describe(b).c_str());
}

LRESULT Overlay::wndProc(HWND w, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == testMessage()) {
        if (wp <= 2) act((int)wp);
        else if (wp == 10) testHover_ = !testHover_, render();
        else if (wp == 11) testActive_ = !testActive_, render();
        return 1;
    }
    switch (msg) {
    case WM_MOUSEACTIVATE: return MA_NOACTIVATE;
    case WM_MOUSEMOVE: {
        if (w != lightsWnd_) return 0;
        const int x = (short)LOWORD(lp);
        bool h = true;
        if (opt_.side == Side::Right) {
            const float s = geo_.scale;
            const float ox = (float)(-geo_.frameRightInset - geo_.relUnion.left) - kInset * s - 2 * kPitch * s;
            h = x >= ox - kD * s / 2 - 4 * s && x <= ox + 2 * kPitch * s + kD * s / 2 + 4 * s;
        }
        if (h != hover_) hover_ = h, render();
        TRACKMOUSEEVENT t{sizeof(t), TME_LEAVE, w, 0};
        TrackMouseEvent(&t);
        return 0;
    }
    case WM_MOUSELEAVE:
        if (hover_ && press_ < 0) hover_ = false, render();
        return 0;
    case WM_LBUTTONDOWN: {
        const int k = lightAt(w, (short)LOWORD(lp), (short)HIWORD(lp));
        if (k >= 0 && buttons_.has[k]) {
            press_ = k;
            SetCapture(w);
            render();
        }
        return 0;
    }
    case WM_LBUTTONUP: {
        if (press_ < 0) return 0;
        const int was = press_;
        press_ = -1;
        ReleaseCapture();
        const int k = lightAt(w, (short)LOWORD(lp), (short)HIWORD(lp));
        render();
        if (k == was) act(k);
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (press_ >= 0) press_ = -1, render();
        return 0;
    case WM_TIMER:
        KillTimer(w, wp);
        if (wp == kTimerSample) sampleBackground(), render();
        else if (wp == kTimerAction) checkAction();
        else if (wp == kTimerReprobe || wp == kTimerReprobeLate) reprobe();
        return 0;
    case WM_SETTINGCHANGE:
        if (w == lightsWnd_) SetTimer(w, kTimerSample, 250, nullptr);
        break;
    case WM_DESTROY:
        // Окно программы закрылось — Windows уничтожает и окна, которыми оно владеет
        if (w == lightsWnd_) {
            lightsWnd_ = nullptr;
            PostQuitMessage(0);
        } else if (w == maskWnd_) {
            maskWnd_ = nullptr;
        }
        return 0;
    }
    return DefWindowProcW(w, msg, wp, lp);
}

} // namespace tl
