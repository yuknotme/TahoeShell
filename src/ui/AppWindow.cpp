// Каркас окна-приложения (ui/AppWindow.h): окно и тень, стекло, слои с эффектом края, светофор, поиск, «‹ ›», полосы
// прокрутки, листы, такт, снимок и замер. Ввод — AppWindowInput.cpp
#include "ui/AppWindow.h"
#include "ui/FramePlacement.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "platform/AppleIcons.h"
#include "platform/CaptureVisibility.h"
#include "render/ColorLab.h"
#include "render/Draw2D.h"
#include "render/Snapshot.h"

#include <d2d1effects.h>
#include <propkey.h>
#include <propvarutil.h>

namespace tahoe {

namespace {

constexpr ULONGLONG kAppearWaitMs = 160; // окно ждёт картинку для стекла не дольше, мс

Color withA(Color c, float k) {
    c.a *= k;
    return c;
}

Color mixC(Color a, Color b, float t) {
    return Color{a.r + (b.r - a.r) * t, a.g + (b.g - a.g) * t, a.b + (b.b - a.b) * t, a.a + (b.a - a.a) * t};
}

std::wstring lowerW(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}

// Значок файла (exe, ico) в BGRA с честной прозрачностью — и у старых значков с маской вместо альфы: рисуем его на
// чёрном и на белом, разница даёт непрозрачность. Размер — ближайший к size, что есть в файле
bool fileIconPixels(const std::wstring& path, int size, std::vector<uint8_t>& px, int& w, int& h) {
    HICON icon = nullptr;
    if (SHDefExtractIconW(path.c_str(), 0, 0, &icon, nullptr, MAKELONG(size, 0)) != S_OK || !icon) return false;
    w = h = size;
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
    auto render = [&](uint32_t background, std::vector<uint8_t>& out) {
        void* bits = nullptr;
        HDC dc = CreateCompatibleDC(nullptr);
        HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib || !bits) {
            DeleteDC(dc);
            return false;
        }
        HGDIOBJ old = SelectObject(dc, dib);
        std::fill_n(static_cast<uint32_t*>(bits), (size_t)w * h, background);
        DrawIconEx(dc, 0, 0, icon, w, h, 0, nullptr, DI_NORMAL);
        GdiFlush();
        out.assign(static_cast<uint8_t*>(bits), static_cast<uint8_t*>(bits) + (size_t)w * h * 4);
        SelectObject(dc, old);
        DeleteObject(dib);
        DeleteDC(dc);
        return true;
    };
    std::vector<uint8_t> onBlack, onWhite;
    const bool ok = render(0xFF000000, onBlack) && render(0xFFFFFFFF, onWhite);
    DestroyIcon(icon);
    if (!ok) return false;
    px.resize((size_t)w * h * 4);
    bool any = false;
    for (size_t i = 0; i < (size_t)w * h; ++i) {
        // На чёрном — цвет × непрозрачность, на белом — плюс (1 − непрозрачность) × 255; цвет отдаём без умножения
        const int a = std::clamp(255 - ((int)onWhite[i * 4 + 1] - (int)onBlack[i * 4 + 1]), 0, 255);
        any |= a > 0;
        for (int c = 0; c < 3; ++c) px[i * 4 + c] = a ? (uint8_t)std::min(255, onBlack[i * 4 + c] * 255 / a) : 0;
        px[i * 4 + 3] = (uint8_t)a;
    }
    if (!any) px.clear();
    return any;
}

} // namespace

// ───────────────────────────── окно ─────────────────────────────

LRESULT CALLBACK AppWindow::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto self = reinterpret_cast<AppWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self || self->hwnd_ != hwnd) return DefWindowProcW(hwnd, msg, wp, lp);
    return self->onMessage(msg, wp, lp);
}

LRESULT CALLBACK AppWindow::shadowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool AppWindow::create(const Env& env, const MonitorInfo& monitor) {
    env_ = env;
    monitor_ = monitor;
    scale_=scaleOn(monitor);
    HINSTANCE inst = GetModuleHandleW(nullptr);
    // Классы окна и тени — свои у каждого приложения (Spec): регистрируются один раз на процесс
    WNDCLASSEXW known{sizeof(known)};
    if (!GetClassInfoExW(inst, spec_.windowClass, &known)) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = wndProc;
        wc.hInstance = inst;
        wc.lpszClassName = spec_.windowClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.style = CS_DBLCLKS;
        RegisterClassExW(&wc);
        wc.lpfnWndProc = shadowProc;
        wc.lpszClassName = spec_.shadowClass;
        wc.style = 0;
        RegisterClassExW(&wc);
    }
    const auto& T = this->T();
    int w = (int)std::ceil(T.windowWidth * scale_);
    const int workH = monitor.work.bottom - monitor.work.top;
    int h = std::min((int)std::ceil(T.windowHeight * scale_), workH - (int)std::round(24 * scale_));
    // [M] Mac открывает окно по центру по горизонтали, чуть выше середины
    int x = (monitor.work.left + monitor.work.right) / 2 - w / 2;
    int y = monitor.work.top + std::max(0, (workH - h) * 2 / 5);
    // Место и размер с прошлого раза (Spec.statePath) — на том мониторе, где окно было, если он ещё есть
    RECT saved{};
    MonitorInfo savedMon;
    if (loadState(saved, savedMon)) {
        monitor_ = savedMon;
        scale_=scaleOn(savedMon);
        x = saved.left;
        y = saved.top;
        w = saved.right - saved.left;
        h = saved.bottom - saved.top;
    }
    rect_=appframe::fit({x,y,x+w,y+h},monitor_.work,scale_,T.windowMinWidth,T.windowMinHeight);
    x=rect_.left;y=rect_.top;w=rect_.right-x;h=rect_.bottom-y;
    // П10 (Spec.snapFrame): рамка, которую Windows умеет привязывать и разворачивать, — без своей рисовки (WM_NCCALCSIZE → 0)
    DWORD style = WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU;
    if (spec_.snapFrame) style |= WS_THICKFRAME | WS_MAXIMIZEBOX;
    hwnd_ = CreateWindowExW(WS_EX_APPWINDOW | WS_EX_NOREDIRECTIONBITMAP, spec_.windowClass, lang::tr(spec_.title).c_str(), style, x, y, w, h,
                            nullptr, nullptr, inst, this);
    if (!hwnd_) return false;
    if (spec_.snapFrame) {
        // Рамку и её тень DWM не рисует (тень — своё окно-спутник), цветной кромки Windows 11 нет. Размер окна — тот, что
        // задали: WM_NCCALCSIZE уже отдал всё окно содержимому (рамки нет), а SWP_FRAMECHANGED применяет это сразу
        const DWMNCRENDERINGPOLICY nc = DWMNCRP_DISABLED;
        DwmSetWindowAttribute(hwnd_, DWMWA_NCRENDERING_POLICY, &nc, sizeof(nc));
        const COLORREF none = DWMWA_COLOR_NONE;
        DwmSetWindowAttribute(hwnd_, DWMWA_BORDER_COLOR, &none, sizeof(none));
        SetWindowPos(hwnd_, nullptr, x, y, w, h, SWP_NOZORDER | SWP_NOACTIVATE | SWP_FRAMECHANGED);
    }
    // Своё приложение в Dock и Alt+Tab (не TahoeShell): AppUserModelID окна и команда перезапуска
    {
        ComPtr<IPropertyStore> store;
        if (SUCCEEDED(SHGetPropertyStoreForWindow(hwnd_, IID_PPV_ARGS(&store)))) {
            PROPVARIANT pv;
            if (SUCCEEDED(InitPropVariantFromString(spec_.appId, &pv))) {
                store->SetValue(PKEY_AppUserModel_ID, pv);
                PropVariantClear(&pv);
            }
            store->Commit();
        }
    }
    // Углы, тень и анимации окна — свои (DWM их не рисует)
    DWM_WINDOW_CORNER_PREFERENCE corner = DWMWCP_DONOTROUND;
    DwmSetWindowAttribute(hwnd_, DWMWA_WINDOW_CORNER_PREFERENCE, &corner, sizeof(corner));
    BOOL noTransitions = TRUE;
    DwmSetWindowAttribute(hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED, &noTransitions, sizeof(noTransitions));
    // Тень — окно-спутник: принадлежит окну (сворачивается и прячется вместе с ним), прозрачно для мыши
    shadowMargin_ = std::ceil((std::max(T.shadowRadius, T.shadowInactiveRadius) * 2 + std::abs(T.shadowOffsetY) + 4) * scale_);
    const int m = (int)shadowMargin_;
    shadow_ = CreateWindowExW(WS_EX_LAYERED | WS_EX_TRANSPARENT | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP,
                              spec_.shadowClass, L"", WS_POPUP, x - m, y - m, w + 2 * m, h + 2 * m, hwnd_, nullptr, inst, nullptr);
    if (shadow_) {
        SetLayeredWindowAttributes(shadow_, 0, 255, LWA_ALPHA);
        DwmSetWindowAttribute(shadow_, DWMWA_TRANSITIONS_FORCEDISABLED, &noTransitions, sizeof(noTransitions));
        shadowSurface_.create(*env_.dev, shadow_, w + 2 * m, h + 2 * m);
    }
    width_ = (float)w;
    height_ = (float)h;
    if (!surface_.create(*env_.dev, hwnd_, w, h)) return false;
    env_.dev->d2d->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 1), &brush_);
    sideScroll_.jumpTo(0);
    scroll_.jumpTo(0);
    onCreated();
    updateBackdrop();
    return true;
}

void AppWindow::destroy() {
    if (destroyed_) return;
    destroyed_ = true;
    for(auto& [background,id]:regions_) if(background) background->removeRegion(id);
    forgetBackdrops();
    hideLayers();
    layers_.tile.destroy();
    layers_.right.destroy();
    layers_.bottom.destroy();
    layers_.clip.Reset();
    surface_.destroy();
    shadowSurface_.destroy();
    if (shadow_) DestroyWindow(shadow_);
    if (hwnd_) DestroyWindow(hwnd_);
    shadow_ = hwnd_ = nullptr;
}

void AppWindow::showWindow() {
    if (!hwnd_) return;
    // Окно уже на экране (открыли другую страницу) — только вывести вперёд
    const auto& m = env_.cfg->motion().windowTransition;
    if (appearing_ == Appear::Closing) {
        // Окно ещё закрывается (⌘W и сразу щелчок по значку в Dock): закрытие поворачивается вспять с того же места —
        // раньше оно доигрывало, и приложение выходило вместе с только что запрошенной страницей. Закрытие при k
        // (масштаб 1 − (1 − s)·k, прозрачность 1 − k) — то же, что открытие при 1 − k
        const double k = std::clamp(appear_.value(), 0.0, 1.0);
        appearing_ = Appear::Opening;
        appearAge_ = 0;
        reopening_ = true;
        appear_.snap(1 - k);
        appear_.setTarget(1, m.spring);
        if (env_.requestFrame) env_.requestFrame();
    }
    const bool appear = animateShowClose && m.enabled && !IsWindowVisible(hwnd_);
    if (appear) {
        // [M] Первые кадры окна — ещё без окон под ним: стекло видит одни обои и светлее, чем через 8 мс (запись по кадрам). Окно уже на
        // экране, но пустое, пока стекло не получит картинку (Surface::setContentVisible)
        appearing_ = Appear::Waiting;
        appearRenders_ = 0;
        appearSince_ = GetTickCount64();
        surface_.setContentVisible(false);
        setAppearance((float)m.scale, 1);
    }
    const bool activateNow = activateOnShow || IsWindowVisible(hwnd_);
    activateOnShow = true; // только первый показ
    ShowWindow(hwnd_, activateNow ? SW_SHOW : SW_SHOWNOACTIVATE);
    if (shadow_ && !appear) ShowWindow(shadow_, SW_SHOWNOACTIVATE);
    if (activateNow) {
        activate();
    } else if (HWND fg = GetForegroundWindow(); fg && fg != hwnd_) {
        // Под окном на переднем плане: пользователь работает в нём. Не под окном «поверх всех» (встали бы в их слой) и не
        // под рабочим столом и своими окнами
        DWORD pid = 0;
        GetWindowThreadProcessId(fg, &pid);
        wchar_t cls[64]{};
        GetClassNameW(fg, cls, (int)std::size(cls));
        const bool desktop = wcscmp(cls, L"Progman") == 0 || wcscmp(cls, L"WorkerW") == 0;
        if (pid != GetCurrentProcessId() && !desktop && !(GetWindowLongW(fg, GWL_EXSTYLE) & WS_EX_TOPMOST))
            SetWindowPos(hwnd_, fg, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE);
    }
    invalidate();
}

void AppWindow::setAppearance(float scale, float opacity) {
    surface_.setAppearance(scale, opacity);
    shadowSurface_.setAppearance(scale, opacity);
}

void AppWindow::startAppear(Appear what) {
    const auto& m = env_.cfg->motion().windowTransition;
    appearing_ = what;
    appearAge_ = 0;
    reopening_ = false;
    appear_.setEpsilon(0.0005);
    appear_.snap(0);
    appear_.setTarget(1, m.spring);
    if (what == Appear::Opening) {
        appear_.step(m.openSkip);
        surface_.setContentVisible(true);
    }
    if (env_.requestFrame) env_.requestFrame();
}

void AppWindow::closeNow() {
    saveState(); // место и размер — до того, как окно спрячется
    appearing_ = Appear::None;
    ShowWindow(hwnd_, SW_HIDE);
    if (shadow_) ShowWindow(shadow_, SW_HIDE);
    if (onClosed) onClosed();
}

void AppWindow::activate() {
    if (!hwnd_) return;
    if (IsIconic(hwnd_)) ShowWindow(hwnd_, SW_RESTORE);
    // [M] Открытое приложение сразу активно: первый же щелчок в окне работает. Право выйти вперёд нам обычно передаёт
    // запустивший процесс (оболочка, повторный запуск), но Windows отбирает его при любом вводе пользователя за время
    // запуска. Без права — известный обход (как у рабочего стола в DesktopMenu): Alt зажат на время SetForegroundWindow,
    // система при Alt разрешает смену окна; отпускание приходит уже нам (меню по Alt у окна нет — WM_SYSCOMMAND)
    if (GetForegroundWindow() != hwnd_ && !AllowSetForegroundWindow(GetCurrentProcessId())) {
        INPUT in[2]{};
        in[0].type = in[1].type = INPUT_KEYBOARD;
        in[0].ki.wVk = in[1].ki.wVk = VK_MENU;
        in[1].ki.dwFlags = KEYEVENTF_KEYUP;
        SendInput(1, &in[0], sizeof(INPUT));
        SetForegroundWindow(hwnd_);
        SendInput(1, &in[1], sizeof(INPUT));
    } else {
        SetForegroundWindow(hwnd_);
    }
    BringWindowToTop(hwnd_);
}

void AppWindow::profAdd(int slot, LARGE_INTEGER since) const {
    if (!prof_) return;
    LARGE_INTEGER now, f;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&f);
    prof_[slot] += double(now.QuadPart - since.QuadPart) * 1000.0 / double(f.QuadPart);
}

void AppWindow::setRect(RECT r, bool moveShadow) {
    const bool resized = (r.right - r.left) != (rect_.right - rect_.left) || (r.bottom - r.top) != (rect_.bottom - rect_.top);
    rect_ = r;
    const int w = r.right - r.left, h = r.bottom - r.top;
    const int m = (int)shadowMargin_;
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    HDWP dwp = BeginDeferWindowPos(2);
    dwp = DeferWindowPos(dwp, hwnd_, nullptr, r.left, r.top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    if (shadow_ && moveShadow) dwp = DeferWindowPos(dwp, shadow_, nullptr, r.left - m, r.top - m, w + 2 * m, h + 2 * m,
                                                   SWP_NOZORDER | SWP_NOACTIVATE);
    EndDeferWindowPos(dwp);
    profAdd(kProfWindowPos, t);
    if (resized) {
        width_ = (float)w;
        height_ = (float)h;
        QueryPerformanceCounter(&t);
        surface_.resize(w, h);
        profAdd(kProfSurfaceResize, t);
        QueryPerformanceCounter(&t);
        if (shadow_) shadowSurface_.resize(w + 2 * m, h + 2 * m);
        profAdd(kProfShadowResize, t);
        shadowDirty_ = true;
        QueryPerformanceCounter(&t);
        layoutContent();
        for (auto& s : sheets_) layoutSheet(*s);
        profAdd(kProfLayout, t);
    }
    QueryPerformanceCounter(&t);
    updateBackdrop();
    profAdd(kProfBackdrop, t);
    invalidate();
}

void AppWindow::displaysChanged() {
    monitor_.handle = nullptr; // монитор окна — заново (его место на рабочем столе могло смениться)
    updateBackdrop();
    invalidate();
}

void AppWindow::finishMove() {
    if(pendingRectSet_) {
        auto latest=pendingRect_;
        pendingRectSet_=false;
        setRect(latest);
    }
    if(!IsIconic(hwnd_) && !IsZoomed(hwnd_)) {
        const auto& t=T();
        auto r=appframe::fit(rect_,monitor_.work,scale_,t.windowMinWidth,t.windowMinHeight);
        if(!EqualRect(&rect_,&r)) setRect(r);
    }
    saveState();
}

float AppWindow::scaleOn(const MonitorInfo& m) const {
    const auto& t=T();
    return appframe::scale(m.work,env_.cfg->scaleFor(m.scale),
        spec_.resizeWidth?t.windowMinWidth:t.windowWidth,t.windowMinHeight);
}

void AppWindow::updateBackdrop() {
    if(destroyed_ || !env_.backdropFor || changingMonitor_) return;
    HMONITOR hm=MonitorFromRect(&rect_,MONITOR_DEFAULTTONEAREST);
    if(drag_==Drag::Window && !ignoreRealMouse_) {
        POINT pointer{};
        if(GetCursorPos(&pointer)) hm=MonitorFromPoint(pointer,MONITOR_DEFAULTTONEAREST);
    }
    if(hm!=monitor_.handle) {
        for(const MonitorInfo& m:enumerateMonitors()) if(m.handle==hm) {
            changingMonitor_=true;
            const auto& t=T();
            const float old=std::max(.01f,scale_);
            const float next=scaleOn(m);
            monitor_=m;
            RECT r=rect_;
            const bool resizing=std::abs(old-next)>.001f;
            float logical=contentScroll()/old,sideLogical=sideScroll_.value()/old;
            if(resizing) {
                scale_=next;
                shadowMargin_=std::ceil((std::max(t.shadowRadius,t.shadowInactiveRadius)*2+std::abs(t.shadowOffsetY)+4)*scale_);
                LONG w=LONG(std::lround((spec_.resizeWidth?width_/old:t.windowWidth)*next));
                LONG h=LONG(std::lround(height_/old*next));
                if(drag_==Drag::Window) {
                    // Keep the same point on the title bar under the cursor
                    // when changing DPI, including on monitors to the left.
                    LONG dx=LONG(std::lround((dragStart_.x-dragRect_.left)*(1-next/old)));
                    LONG dy=LONG(std::lround((dragStart_.y-dragRect_.top)*(1-next/old)));
                    OffsetRect(&dragRect_,dx,dy);OffsetRect(&r,dx,dy);
                }
                r.right=r.left+w;r.bottom=r.top+h;
                contentLayer_.Reset();sideLayer_.Reset();
            }
            if(!IsZoomed(hwnd_)) r=appframe::fit(r,m.work,next,t.windowMinWidth,t.windowMinHeight,drag_!=Drag::Window);
            else r=m.work;
            if(!IsIconic(hwnd_) && (resizing || !EqualRect(&rect_,&r))) setRect(r);
            if(resizing) {
                scroll_.jumpTo(std::clamp(logical*next,0.f,scroll_.max()));
                sideScroll_.jumpTo(std::clamp(sideLogical*next,0.f,sideScroll_.max()));
                frameScaleChanged(old);
            }
            changingMonitor_=false;
            break;
        }
    }
    Backdrop* b = env_.backdropFor(hm);
    if (backdrop_ && backdrop_ != b && regions_.count(backdrop_)) backdrop_->setRegionRect(regions_[backdrop_], RECT{});
    if (backdrop_ != b) forgetWindowAverage(); // другой монитор — средний цвет заново, с его фона
    backdrop_ = b;
    if (!backdrop_) return;
    if (!regions_.count(backdrop_)) {
        regions_[backdrop_] = backdrop_->addRegion([this] {
            fillDirty_ = true;
            avg_.dirty = true;
            invalidate();
        });
        backdrop_->setRegionOwner(regions_[backdrop_], hwnd_); // само окно — слой для меню над ним, но не для себя
    }
    // Область фона — окно с полем под тень: снимок окна с тенью видит и фон вокруг (стекло берёт его со сдвигом)
    RECT rel = rect_;
    InflateRect(&rel, (int)shadowMargin_, (int)shadowMargin_);
    OffsetRect(&rel, -monitor_.rect.left, -monitor_.rect.top);
    backdrop_->setRegionRect(regions_[backdrop_], rel);
    backdrop_->update();
}

void AppWindow::invalidate() {
    dirty_ = true;
    if (env_.requestFrame) env_.requestFrame();
}

Spring& AppWindow::anim(const std::string& key, double initial) {
    auto it = anims_.find(key);
    if (it == anims_.end()) {
        it = anims_.emplace(key, Spring(initial)).first;
        it->second.setEpsilon(0.002);
    }
    return it->second;
}

float AppWindow::animTo(const std::string& key, double target, const SpringParams& p) {
    auto it = anims_.find(key);
    if (it == anims_.end()) {
        it = anims_.emplace(key, Spring(target)).first;
        it->second.setEpsilon(0.002);
    } else if (it->second.target() != target) {
        // Состояние поменялось (щелчок, клавиша, система) — элемент доезжает пружиной, кадры идут, пока она движется
        it->second.setTarget(target, p);
        invalidate();
    }
    return (float)it->second.value();
}

// ───────────────────────────── поиск ─────────────────────────────

void AppWindow::setQuery(std::wstring q) {
    query_ = std::move(q);
    if (searchEdit_.text() != query_) searchEdit_.set(query_);
    blink_.restart();
    onQueryChanged();
}

void AppWindow::searchEdited(TextEdit::Result res) {
    if (res == TextEdit::Result::Ignored) return;
    blink_.restart(); // пока печатают и водят курсор, он не мигает
    if (searchEdit_.text() != query_) setQuery(searchEdit_.text());
    else invalidate();
}

void AppWindow::updateBlink() {
    if ((searchFocused_ || textFieldFocused()) && active_ && hwnd_) {
        if (!blink_.running()) blink_.start(hwnd_, kCaretTimer, env_.cfg->motion().caretBlink);
    } else {
        blink_.stop();
    }
}

// ───────────────────────────── рисование ─────────────────────────────

ID2D1SolidColorBrush* AppWindow::brush(Color c, float alpha) {
    c.a *= alpha;
    brush_->SetColor(toD2D(c));
    return brush_.Get();
}

Font AppWindow::font(float sizePt, DWRITE_FONT_WEIGHT w, TextAlign a) { return design().font(sizePt, scale_, w, a); }

ComPtr<IDWriteTextLayout> AppWindow::wrapped(const Font& f, const std::wstring& text, float width, float lineHeightPx) {
    auto lay = design().layout(f, text, std::max(1.0f, width), 10000);
    if (!lay) return lay;
    lay->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    lay->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    if (lineHeightPx > 0) lay->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, lineHeightPx, lineHeightPx * 0.8f);
    return lay;
}

void AppWindow::drawSoftShadow(ID2D1DeviceContext* d2d, RectF r, float radius, float sigma, float peak, float dy) {
    // Кольца-«ступеньки» от 3σ снаружи до 2.5σ внутри: в каждом — доля, чтобы сумма слоёв повторяла
    // peak · ½·erfc(d / (σ√2)) от края сдвинутой фигуры
    if (sigma <= 0.5f || peak <= 0) return;
    r.y += dy;
    constexpr int kSteps = 22;
    const float e0 = 3.0f * sigma, e1 = -std::min(2.5f * sigma, std::min(r.w, r.h) * 0.5f - 1.0f);
    auto f = [&](float d) { return peak * 0.5f * (float)std::erfc(d / (sigma * 1.41421356f)); };
    float prev = 0;
    for (int i = 0; i <= kSteps; ++i) {
        const float e = e0 + (e1 - e0) * (float)i / kSteps;
        const float target = f(e + (e1 - e0) * 0.5f / kSteps); // середина ступеньки
        const float a = prev >= 0.999f ? 0 : std::clamp(1.0f - (1.0f - target) / (1.0f - prev), 0.0f, 1.0f);
        prev = target;
        if (a <= 0.0005f) continue;
        fillRound(d2d, RectF{r.x - e, r.y - e, r.w + e * 2, r.h + e * 2}, std::max(0.0f, radius + e), Color{0, 0, 0, a});
    }
}

void AppWindow::fillRound(ID2D1DeviceContext* d2d, RectF r, float radius, Color c) {
    if (c.a <= 0.001f || r.w <= 0 || r.h <= 0) return;
    if (radius <= 0.01f) {
        d2d->FillRectangle(toD2D(r), brush(c));
        return;
    }
    if (radius >= std::min(r.w, r.h) * 0.5f - 0.01f) {
        const float rr = std::min(r.w, r.h) * 0.5f;
        d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(r), rr, rr), brush(c));
        return;
    }
    auto geo = makeContinuousRect(env_.dev->d2dFactory.Get(), toD2D(r), radius, env_.cfg->theme().cornerExponent);
    if (geo) d2d->FillGeometry(geo.Get(), brush(c));
}

float AppWindow::pushButtonWidth(const std::wstring& title) {
    const auto& t = T();
    return std::ceil(design().measure(font(t.buttonTextSize), title)) + pt(t.buttonPadH) * 2;
}

void AppWindow::drawPushButton(ID2D1DeviceContext* d2d, RectF c, const std::wstring& title, bool pressed, bool enabled, bool primary,
                               bool hover,bool destructive,float opacity) {
    const auto& T = this->T();
    const PrefsColors& C = this->C();
    const float a = opacity*(enabled ? 1.0f : 0.45f);
    // Окно не в фокусе: основная кнопка — как обычная (без синего) [M]
    if (!isActive()) primary = false;
    Color fill = primary ? C.buttonDefault : (pressed ? C.buttonPressed : C.button);
    if(primary && destructive) fill={.83f,.16f,.16f,1};
    if (primary && pressed) fill = mixC(fill, Color{0, 0, 0, 1}, 0.15f);
    (void)hover;
    // [M] c-00.24.43, s8: кнопки Tahoe — 24 pt с «непрерывным» углом 7 (не капсулы), заливка — фон, затемнённый на ~9 %
    if (auto geo = makeContinuousRect(device()->d2dFactory.Get(), toD2D(c), std::min(pt(T.buttonRadius), c.h / 2),
                                      config()->theme().cornerExponent))
        d2d->FillGeometry(geo.Get(), brush(fill, a));
    else
        fillRound(d2d, c, pt(T.buttonRadius), withA(fill, a));
    design().drawText(d2d, font(T.buttonTextSize, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center), title, toD2D(c),
                      brush(primary ? C.buttonDefaultText : C.buttonText, a));
}

void AppWindow::drawIcon(ID2D1DeviceContext* d2d, const Icon& icon, RectF r, float alpha) {
    if (!icon.apple.empty()) {
        // Значок Apple из выгрузки с Mac: видимый сквиркл — во весь прямоугольник значка, как у Mac (20 pt — холст 24 px
        // с полями сетки). Есть картинка ровно такого холста — 1:1 на целых пикселях, иначе ближайшая большая, уменьшенная
        float canvas = 0;
        const std::wstring path = appleicons::icon(icon.apple, appleicons::styleFrom(env_.cfg->theme().iconAppearance, env_.cfg->isDark()),
                                                   (int)std::lround(std::max(r.w, r.h)), &canvas);
        if (ID2D1Bitmap* bmp = path.empty() ? nullptr : pngBitmap(path)) {
            float x = r.cx() - canvas * 0.5f, y = r.cy() - canvas * 0.5f;
            if (std::fabs(canvas - (float)bmp->GetPixelSize().width) < 0.01f) x = std::round(x), y = std::round(y);
            d2d->DrawBitmap(bmp, D2D1::RectF(x, y, x + canvas, y + canvas), alpha, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);
            return;
        }
    }
    switch (icon.type) {
    case Icon::Type::None: return;
    case Icon::Type::Dot:
        d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(r.cx(), r.cy()), r.w * 0.5f, r.h * 0.5f), brush(icon.tint, alpha));
        return;
    case Icon::Type::Plain:
        if (icon.symbol.rfind("tahoe.", 0) == 0) drawCustomGlyph(d2d, icon.symbol, brush(icon.glyph, alpha), r.cx(), r.cy(), r.h);
        else design().drawSymbol(d2d, icon.symbol, D2D1::Point2F(r.cx(), r.cy()), r.h * icon.glyphScale, brush(icon.glyph, alpha));
        return;
    case Icon::Type::Image:
    case Icon::Type::Avatar: {
        ID2D1Bitmap* bmp = imageFor(icon.image);
        if (!bmp) requestImage(icon.image);
        if (icon.type == Icon::Type::Avatar && (!bmp || stockAvatars_.count(icon.image))) {
            // Без фото (или со стандартным серым силуэтом Windows) — монограмма, как у Mac: серый круг с градиентом и
            // белые инициалы; без имени — силуэт
            const PrefsColors& c = C();
            D2D1_GRADIENT_STOP stops[2] = {{0, toD2D(withA(c.avatarTop, alpha))}, {1, toD2D(withA(c.avatarBottom, alpha))}};
            ComPtr<ID2D1GradientStopCollection> coll;
            ComPtr<ID2D1LinearGradientBrush> grad;
            if (SUCCEEDED(d2d->CreateGradientStopCollection(stops, 2, &coll)) &&
                SUCCEEDED(d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, r.y), D2D1::Point2F(0, r.bottom())),
                                                         coll.Get(), &grad)))
                d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(r.cx(), r.cy()), r.w * 0.5f, r.h * 0.5f), grad.Get());
            if (!icon.text.empty())
                design().drawText(d2d, design().font(r.h / scale_ * T().avatarTextScale, scale_, DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Center),
                                  icon.text, toD2D(r), brush(c.avatarText, alpha), false);
            else
                design().drawSymbol(d2d, "person.fill", D2D1::Point2F(r.cx(), r.cy() + r.h * 0.06f), r.h * 0.6f, brush(c.avatarText, alpha));
            return;
        }
        if (!bmp) {
            // Картинка не загрузилась (файла нет, у программы нет значка) — серый значок приложения, а не пустое место
            if (images_.count(icon.image) && !icon.image.empty()) {
                Icon fb = Icon::sym("macwindow", Color{0.56f, 0.56f, 0.58f, 1}, Color{1, 1, 1, 1}, 0.56f);
                drawIcon(d2d, fb, r, alpha);
            }
            return;
        }
        if (icon.type == Icon::Type::Avatar) {
            ComPtr<ID2D1EllipseGeometry> circle;
            env_.dev->d2dFactory->CreateEllipseGeometry(D2D1::Ellipse(D2D1::Point2F(r.cx(), r.cy()), r.w * 0.5f, r.h * 0.5f), &circle);
            ComPtr<ID2D1Layer> layer;
            d2d->CreateLayer(&layer);
            d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), circle.Get()), layer.Get());
            d2d->DrawBitmap(bmp, toD2D(r), alpha, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);
            d2d->PopLayer();
        } else {
            d2d->DrawBitmap(bmp, toD2D(r), alpha, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr, nullptr);
        }
        return;
    }
    case Icon::Type::Symbol:
    case Icon::Type::Bluetooth: {
        // Цветной сквиркл с лёгким градиентом сверху вниз и белым символом — значки разделов «Системных настроек»
        if (!squircle_) squircle_ = makeSquircle(env_.dev->d2dFactory.Get(), 1.0f);
        D2D1_MATRIX_3X2_F base;
        d2d->GetTransform(&base);
        const auto& t = T();
        // Светлый значок («AirDrop» [M] s3): сверху белый, к низу светло-серый (255 → 226), с тонкой кромкой — иначе он
        // сливается с группой
        const bool light = icon.tint.r * 0.3f + icon.tint.g * 0.59f + icon.tint.b * 0.11f > 0.85f;
        const Color top = light ? Color{1, 1, 1, icon.tint.a} : mixC(icon.tint, Color{1, 1, 1, icon.tint.a}, t.iconTopLight),
                    bottom = light ? mixC(icon.tint, Color{0, 0, 0, icon.tint.a}, t.iconLightBottomDark)
                                   : mixC(icon.tint, Color{0, 0, 0, icon.tint.a}, t.iconBottomDark);
        D2D1_GRADIENT_STOP stops[3] = {{0, toD2D(withA(top, alpha))}, {t.iconBottomAt, toD2D(withA(bottom, alpha))}, {1, toD2D(withA(bottom, alpha))}};
        ComPtr<ID2D1GradientStopCollection> coll;
        ComPtr<ID2D1LinearGradientBrush> grad;
        d2d->SetTransform(D2D1::Matrix3x2F::Scale(r.w, r.h) * D2D1::Matrix3x2F::Translation(r.x, r.y) * base);
        if (squircle_ && SUCCEEDED(d2d->CreateGradientStopCollection(stops, 3, &coll)) &&
            SUCCEEDED(d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(0, 1)), coll.Get(), &grad)))
            d2d->FillGeometry(squircle_.Get(), grad.Get());
        if (light && squircle_) d2d->DrawGeometry(squircle_.Get(), brush(Color{0, 0, 0, t.iconLightRim}, alpha), 1.0f / std::max(1.0f, r.w));
        d2d->SetTransform(base);
        if (icon.type == Icon::Type::Bluetooth)
            drawBluetoothRune(d2d, env_.dev->d2dFactory.Get(), brush(icon.glyph, alpha), r.cx(), r.cy(), r.h * 0.62f);
        else if (icon.symbol == "tahoe.gear")
            drawSettingsGear(d2d, env_.dev->d2dFactory.Get(), brush(icon.glyph, alpha), r.cx(), r.cy(), r.h);
        else if (icon.symbol.rfind("tahoe.", 0) == 0)
            drawCustomGlyph(d2d, icon.symbol, brush(icon.glyph, alpha), r.cx(), r.cy(), r.h);
        else
            design().drawSymbol(d2d, icon.symbol, D2D1::Point2F(r.cx(), r.cy()), r.h * icon.glyphScale, brush(icon.glyph, alpha),
                                DWRITE_FONT_WEIGHT_MEDIUM);
        return;
    }
    }
}

ID2D1Bitmap* AppWindow::pngBitmap(const std::wstring& path) {
    auto it = pngs_.find(path);
    if (it != pngs_.end()) return it->second.Get();
    // Маленькие PNG (16…256 px) читаются сразу, без фонового потока; цвета — sRGB, как у всего окна
    ComPtr<ID2D1Bitmap> bmp;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    IWICImagingFactory* wic = env_.dev->wic.Get();
    if (wic && SUCCEEDED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec)) &&
        SUCCEEDED(dec->GetFrame(0, &frame)) && SUCCEEDED(wic->CreateFormatConverter(&conv)) &&
        SUCCEEDED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        env_.dev->d2d->CreateBitmapFromWicBitmap(conv.Get(), nullptr, &bmp);
    pngs_[path] = bmp; // и неудачу — чтобы не читать файл снова
    return bmp.Get();
}

ID2D1Bitmap* AppWindow::imageFor(const std::wstring& path) {
    auto it = images_.find(path);
    return it == images_.end() ? nullptr : it->second.Get();
}

void AppWindow::requestImage(const std::wstring& path) {
    if (path.empty() || imagesPending_.count(path) || images_.count(path)) return;
    imagesPending_.insert(path);
    HWND target = hwnd_;
    // Значок/картинка — в фоновом потоке (IShellItemImageFactory бывает медленным), в окно — сообщением
    std::thread([path, target, tag = spec_.logTag] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        std::vector<uint8_t> px;
        int w = 0, h = 0;
        ComPtr<IShellItemImageFactory> f;
        HRESULT hr = SHCreateItemFromParsingName(path.c_str(), nullptr, IID_PPV_ARGS(&f));
        if (SUCCEEDED(hr)) {
            HBITMAP hb = nullptr;
            hr = f->GetImage(SIZE{256, 256}, SIIGBF_RESIZETOFIT | SIIGBF_BIGGERSIZEOK, &hb);
            if (SUCCEEDED(hr) && hb) {
                BITMAP bm{};
                GetObjectW(hb, sizeof(bm), &bm);
                w = bm.bmWidth;
                h = std::abs(bm.bmHeight);
                BITMAPINFO bi{};
                bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
                px.resize((size_t)w * h * 4);
                HDC dc = GetDC(nullptr);
                GetDIBits(dc, hb, 0, h, px.data(), &bi, DIB_RGB_COLORS);
                ReleaseDC(nullptr, dc);
                DeleteObject(hb);
                // Картинки без альфы (фото) — непрозрачными. У значка программы без альфы шелл отдаёт маленький старый
                // значок на чёрном поле — такой берём сами, с маской (fileIconPixels)
                bool anyAlpha = false;
                for (size_t i = 3; i < px.size(); i += 4) anyAlpha |= px[i] != 0;
                std::wstring ext = path.size() > 4 ? lowerW(path.substr(path.size() - 4)) : L"";
                if (!anyAlpha && (ext == L".exe" || ext == L".ico" || ext == L".dll")) px.clear();
                else if (!anyAlpha)
                    for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
            }
        }
        // Картинка не готова (E_PENDING у программ, у которых только маленькие старые значки) — значок самого файла
        if (px.empty() && fileIconPixels(path, 64, px, w, h)) hr = S_OK;
        CoUninitialize();
        if (px.empty()) TLOG("%s: image failed 0x%08X %s", tag, (unsigned)hr, narrow(path).c_str());
        auto* msg = new std::tuple<std::wstring, std::vector<uint8_t>, int, int>(path, std::move(px), w, h);
        if (!PostMessageW(target, WM_APP_ICON_READY, 0, (LPARAM)msg)) delete msg;
    }).detach();
}

void AppWindow::imageArrived(const std::wstring& path, std::vector<uint8_t> bgra, int w, int h) {
    imagesPending_.erase(path);
    ComPtr<ID2D1Bitmap> bmp;
    if (w > 0 && h > 0 && bgra.size() >= (size_t)w * h * 4) {
        // Стандартный аватар Windows: только серые тона, почти всё — светлый фон или средне-серый силуэт
        bool gray = true;
        size_t twoTone = 0;
        const size_t n = (size_t)w * h;
        for (size_t i = 0; i < n && gray; ++i) {
            const int b = bgra[i * 4], g = bgra[i * 4 + 1], r = bgra[i * 4 + 2];
            if (std::max({r, g, b}) - std::min({r, g, b}) > 8) gray = false;
            const int l = (r + g + b) / 3;
            if ((l >= 115 && l <= 180) || l >= 215) ++twoTone;
        }
        if (gray && twoTone >= n * 97 / 100) stockAvatars_.insert(path);
        // Премультиплицированная альфа
        for (size_t i = 0; i + 3 < bgra.size(); i += 4) {
            const float a = bgra[i + 3] / 255.0f;
            bgra[i] = (uint8_t)std::lround(bgra[i] * a);
            bgra[i + 1] = (uint8_t)std::lround(bgra[i + 1] * a);
            bgra[i + 2] = (uint8_t)std::lround(bgra[i + 2] * a);
        }
        env_.dev->d2d->CreateBitmap(D2D1::SizeU(w, h), bgra.data(), w * 4,
                                    D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                                    &bmp);
    }
    images_[path] = bmp;
    invalidate();
}

void AppWindow::ensureLayers() {
    auto* d2d = env_.dev->d2d.Get();
    const auto& t = T();
    const UINT cw = (UINT)std::max(1.0f, std::ceil(width_ - pt(t.sidebarInset + t.sidebarWidth)));
    const UINT ch = (UINT)std::max(1.0f, std::ceil(height_));
    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (!contentLayer_ || contentLayer_->GetPixelSize().width != cw || contentLayer_->GetPixelSize().height != ch) {
        contentLayer_.Reset();
        d2d->CreateBitmap(D2D1::SizeU(cw, ch), nullptr, 0, &props, &contentLayer_);
    }
    const UINT sw = (UINT)std::ceil(pt(t.sidebarWidth)), sh = (UINT)std::max(1.0f, std::ceil(height_ - pt(t.sidebarInset) * 2));
    if (!sideLayer_ || sideLayer_->GetPixelSize().width != sw || sideLayer_->GetPixelSize().height != sh) {
        sideLayer_.Reset();
        d2d->CreateBitmap(D2D1::SizeU(sw, sh), nullptr, 0, &props, &sideLayer_);
    }
    if (!blur_) {
        d2d->CreateEffect(CLSID_D2D1GaussianBlur, &blur_);
        d2d->CreateEffect(CLSID_D2D1Crop, &crop_);
        if (blur_) blur_->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
    }
}

void AppWindow::ensureColorManagement() {
    // Профиль монитора, на котором окно (theme.colorProfiles) — render/ColorProfile.h
    if (cmKnown_ && monitor_.device == cmDevice_) return;
    cmKnown_ = true;
    cmDevice_ = monitor_.device;
    // Стекло — в шейдере, если профиль — матрица с гаммой (без лишнего прохода по кадру); иначе — эффектом по всему кадру
    // до содержимого. Содержимое D2D — через свой слой (colorLayer_)
    displayTxOn_ = makeDisplayTransform(*env_.cfg, monitor_.device, displayTx_);
    ComPtr<ID2D1Effect> fx = displayTxOn_ ? nullptr : makeColorManagement(*env_.dev, *env_.cfg, monitor_.device);
    if (displayTxOn_ || fx)
        TLOG("%s: color management for %s (%s)", spec_.logTag, narrow(monitor_.device).c_str(), displayTxOn_ ? "glass shader" : "frame effect");
    surface_.setColorManagement(std::move(fx));
    colorLayer_.setMonitor(*env_.dev, *env_.cfg, monitor_.device);
}


bool AppWindow::prepareSidebarBackdrop(const Color& color, float sigmaPx) {
    if (!backdrop_ || !regions_.count(backdrop_)) return false;
    ID3D11Texture2D* src = backdrop_->regionTexture(regions_[backdrop_]);
    if (!src) return false;
    Device& dev = *env_.dev;
    ID2D1DeviceContext* d2d = dev.d2d.Get();
    D3D11_TEXTURE2D_DESC sd{};
    src->GetDesc(&sd);
    D3D11_TEXTURE2D_DESC fd{};
    if (fillSrc_) fillSrc_->GetDesc(&fd);
    if (!fillSrc_ || fd.Width != sd.Width || fd.Height != sd.Height) {
        fillSrc_.Reset();
        fillOut_.Reset();
        fillSrcRtv_.Reset();
        fillOutSrv_.Reset();
        fillSrcBitmap_.Reset();
        fillOutBitmap_.Reset();
        // Без mip: D2D берёт текстуру только с одним уровнем
        D3D11_TEXTURE2D_DESC td{};
        td.Width = sd.Width;
        td.Height = sd.Height;
        td.MipLevels = td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        auto bitmap = [&](ID3D11Texture2D* t, D2D1_BITMAP_OPTIONS o, ComPtr<ID2D1Bitmap1>& out) {
            ComPtr<IDXGISurface> s;
            const D2D1_BITMAP_PROPERTIES1 bp =
                D2D1::BitmapProperties1(o, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
            return SUCCEEDED(t->QueryInterface(IID_PPV_ARGS(&s))) && SUCCEEDED(d2d->CreateBitmapFromDxgiSurface(s.Get(), &bp, &out));
        };
        if (FAILED(dev.d3d->CreateTexture2D(&td, nullptr, &fillSrc_)) || FAILED(dev.d3d->CreateTexture2D(&td, nullptr, &fillOut_)) ||
            FAILED(dev.d3d->CreateRenderTargetView(fillSrc_.Get(), nullptr, &fillSrcRtv_)) ||
            FAILED(dev.d3d->CreateShaderResourceView(fillOut_.Get(), nullptr, &fillOutSrv_)) ||
            !bitmap(fillSrc_.Get(), D2D1_BITMAP_OPTIONS_NONE, fillSrcBitmap_) || !bitmap(fillOut_.Get(), D2D1_BITMAP_OPTIONS_TARGET, fillOutBitmap_)) {
            fillSrc_.Reset();
            return false;
        }
        fillDirty_ = true;
    }
    if (!fillBorder_ && SUCCEEDED(d2d->CreateEffect(CLSID_D2D1Border, &fillBorder_))) {
        // За краем области — продолжение края (как фон за краем экрана у macOS)
        fillBorder_->SetValue(D2D1_BORDER_PROP_EDGE_MODE_X, D2D1_BORDER_EDGE_MODE_CLAMP);
        fillBorder_->SetValue(D2D1_BORDER_PROP_EDGE_MODE_Y, D2D1_BORDER_EDGE_MODE_CLAMP);
    }
    if (!fillBlur_ && SUCCEEDED(d2d->CreateEffect(CLSID_D2D1GaussianBlur, &fillBlur_)))
        fillBlur_->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_HARD);
    if (!fillBorder_ || !fillBlur_) return false;
    // Окно в координатах области (область — окно с полем под тень)
    const LONG m = (LONG)shadowMargin_;
    RECT win{m, m, m + (LONG)std::lround(width_), m + (LONG)std::lround(height_)};
    const RECT all{0, 0, (LONG)sd.Width, (LONG)sd.Height};
    IntersectRect(&win, &win, &all);
    if (!fillDirty_ && EqualRect(&win, &fillRect_) && color.r == fillColor_.r && color.g == fillColor_.g && color.b == fillColor_.b &&
        sigmaPx == fillSigma_)
        return true;
    ComPtr<ID3D11DeviceContext1> ctx1;
    if (FAILED(dev.ctx.As(&ctx1))) return false;
    dev.ctx->CopySubresourceRegion(fillSrc_.Get(), 0, 0, 0, 0, src, 0, nullptr);
    if (!IsRectEmpty(&win)) {
        const float c[4] = {color.r, color.g, color.b, 1};
        const D3D11_RECT r{win.left, win.top, win.right, win.bottom};
        ctx1->ClearView(fillSrcRtv_.Get(), c, &r, 1);
    }
    ComPtr<ID2D1Image> prevTarget;
    d2d->GetTarget(&prevTarget);
    d2d->SetTarget(fillOutBitmap_.Get());
    d2d->BeginDraw();
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    fillBorder_->SetInput(0, fillSrcBitmap_.Get());
    fillBlur_->SetInputEffect(0, fillBorder_.Get());
    fillBlur_->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, std::max(0.0f, sigmaPx));
    d2d->DrawImage(fillBlur_.Get(), D2D1::Point2F(0, 0), D2D1::RectF(0, 0, (float)sd.Width, (float)sd.Height), D2D1_INTERPOLATION_MODE_LINEAR,
                   D2D1_COMPOSITE_MODE_SOURCE_COPY);
    const HRESULT hr = d2d->EndDraw();
    d2d->SetTarget(prevTarget.Get());
    fillBorder_->SetInput(0, nullptr);
    fillBlur_->SetInput(0, nullptr);
    if (FAILED(hr)) return false;
    fillDirty_ = false;
    fillRect_ = win;
    fillColor_ = color;
    fillSigma_ = sigmaPx;
    return true;
}

void AppWindow::forgetWindowAverage() {
    for (auto& r : avg_.rb) r.cancel();
    avg_.have = false;
    avg_.dirty = true;
    avg_.asked = RECT{};
    avg_.valueSeq = 0;
}

bool AppWindow::windowAveragePending() const {
    for (const auto& r : avg_.rb)
        if (r.pending()) return true;
    return false;
}

bool AppWindow::windowAverage(const RECT& on, float rgb[3], bool sync) {
    const int region = regions_[backdrop_];
    if (sync || !avg_.have) {
        // С ожиданием GPU: снимок (как раньше, попиксельно) и самый первый кадр окна (до него значения нет)
        if (!backdrop_->regionAverage(region, on, rgb, 64, true)) return false;
        std::copy(rgb, rgb + 3, avg_.rgb);
        for (auto& r : avg_.rb) r.cancel();
        avg_.have = true;
        avg_.dirty = false;
        avg_.asked = on;
        avg_.valueSeq = avg_.nextSeq++;
        return true;
    }
    // Готовые копии: самая свежая из тех, что GPU уже сделал, — в значение; более старые больше не нужны
    Device& dev = *env_.dev;
    int order[3] = {0, 1, 2};
    std::sort(order, order + 3, [&](int a, int b) { return avg_.seq[a] > avg_.seq[b]; });
    for (int k : order) {
        if (!avg_.rb[k].pending() || avg_.seq[k] <= avg_.valueSeq) continue;
        float v[3];
        if (!avg_.rb[k].read(dev, [&](const uint8_t* data, UINT pitch, UINT w, UINT h) { Backdrop::averagePixels(data, pitch, w, h, true, v); }))
            continue;
        std::copy(v, v + 3, avg_.rgb);
        avg_.valueSeq = avg_.seq[k];
        for (int j = 0; j < 3; ++j)
            if (avg_.seq[j] < avg_.valueSeq) avg_.rb[j].cancel();
        break;
    }
    // Фон или место окна сменились — новая копия (прочитается кадром-двумя позже)
    if (avg_.dirty || !EqualRect(&on, &avg_.asked)) {
        ID3D11Texture2D* tex = nullptr;
        UINT level = 0;
        D3D11_BOX box{};
        if (backdrop_->regionMip(region, on, 64, tex, level, box) && avg_.rb[avg_.next].copy(dev, tex, level, box)) {
            avg_.seq[avg_.next] = avg_.nextSeq++;
            avg_.copied[avg_.next] = on;
            avg_.next = (avg_.next + 1) % 3;
            avg_.asked = on;
            avg_.dirty = false;
        }
    }
    std::copy(avg_.rgb, avg_.rgb + 3, rgb);
    return true;
}

void AppWindow::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg) {
    const auto& t = T();
    BackdropView glassBg = bg; // фон, который размывает стекло (у боковой панели — с залитым окном, prepareSidebarBackdrop)
    auto shape = [&](const GlassStyle& style, RectF r, float radius, const RectF* clip, float exponent, RectF edgeRect = {}, float fadeX = 0,
                     float fadeSigma = 0) {
        GlassShape s;
        s.edgeRect = edgeRect;
        s.fadeX = fadeX;
        s.fadeSigma = fadeSigma;
        s.rect = r;
        s.radius = radius;
        s.cornerExponent = exponent;
        s.opacity = 1;
        s.refractionOverride = style.refraction;
        if (clip) s.clip = RECT{(LONG)std::floor(clip->x), (LONG)std::floor(clip->y), (LONG)std::ceil(clip->right()), (LONG)std::ceil(clip->bottom())};
        s.toDisplay = displayTxOn_ ? &displayTx_ : nullptr;
        env_.glass->draw(rtv, w, h, glassBg, style, s, scale_, GlassDebug::Off);
    };
    const float n = env_.cfg->theme().cornerExponent;
    const bool dark = env_.cfg->isDark();
    // Всё стекло окна — в sRGB, как у macOS; в цвета монитора его пересчитывает сам шейдер (ensureColorManagement).
    // [M] Подбор — tools/compare/fitsrgb.py: 9 несжатых снимков Mac (тестовые обои settings-corners в 4 местах экрана,
    // светлое и тёмное; обои пользователя Monterey, Тахо днём, жёлтые лучи), цели — снимки, переведённые из цветов
    // монитора в sRGB
    // 1) Само окно: непрозрачный фон окна (стиль окна без линзы и тени), «непрерывные» углы
    GlassStyle win = columnGlass(active_);
    float avg[3] = {0, 0, 0};
    bool haveAvg = false;
    if (backdrop_ && regions_.count(backdrop_)) {
        // Окно внутри области фона — со сдвигом на поле под тень; часть за краем монитора не считается
        RECT on = rect_;
        IntersectRect(&on, &on, &monitor_.rect);
        OffsetRect(&on, -rect_.left + (LONG)shadowMargin_, -rect_.top + (LONG)shadowMargin_);
        LARGE_INTEGER tc;
        QueryPerformanceCounter(&tc);
        haveAvg = !IsRectEmpty(&on) && windowAverage(on, avg, !snapshotPath_.empty() || avgSync_);
        profAdd(kProfWindowColor, tc);
    }
    // «Оттенять фон окон цветом обоев» [M] 7 снимков тёмного окна: фон окна внутри однородный и зависит от среднего
    // цвета обоев под всем окном (в линейном свете) — в CIELAB светлота 10.9 + 0.087·L, цвет — 24 % хромы обоев
    // (glass.prefsWindow): обои окрашивают фон втрое сильнее, чем осветляют. Ошибка 1 из 255 по всем семи; прежняя
    // смесь 10 % среднего цвета была вдвое бледнее Mac над фиолетовыми и жёлтыми обоями. Окно не в фокусе — так же
    const Lab avgLab = haveAvg ? toLab(Color{avg[0], avg[1], avg[2], 1}) : Lab{50, 0, 0}; // обоев не видно — как над серыми
    const GlassStyle& wm = windowGlass();
    Color winColor = C().windowGlass;
    if (haveAvg && t.windowTintOn > 0.5f && wm.labScale > 0)
        winColor = fromLab(Lab{wm.labScale * avgLab.L + wm.labOffset, wm.labChroma * avgLab.a + wm.labTintA, wm.labChroma * avgLab.b + wm.labTintB});
    winColor.a = 1;
    windowColor_ = winColor;
    const Lab winLab = toLab(winColor);
    // Тёмное [M]: колонка и неактивная боковая панель идут за фоном окна — сдвиги материала (labOffset, labTintA/B) — от
    // фона окна. У окна не в фокусе колонка — ровно фон окна, панель — он же чуть бледнее (c-00.23.18, 24.38)
    auto followWindow = [&](GlassStyle& s) {
        s.labOffset += winLab.L - s.labScale * avgLab.L;
        s.labTintA += winLab.a - s.labChroma * avgLab.a;
        s.labTintB += winLab.b - s.labChroma * avgLab.b;
    };
    win.tint = winColor;
    win.labScale = 0;
    win.refraction = 0;
    win.rim = win.specular = 0;
    win.shadowOpacity = 0;
    win.outline = Color{0, 0, 0, 0};
    shape(win, RectF{0, 0, width_, height_}, pt(t.windowRadius), nullptr, n);
    // 2) Колонка под боковой панелью — материал окна Tahoe: размытые обои и окна под окном, сжатые в светлый/тёмный тон
    // [M] s3/s7: справа от панели уже фон окна (белый, в тёмном — тёмный) с мягкой тенью панели, стекло видно только
    // слева, сверху и снизу от неё
    // [M] несжатые c-00.24.53/24.43 (окно над красными обоями): справа колонка не обрезана по краю панели, а гаснет по
    // гауссу — над панелью и под ней тон обоев сходит на нет от −14 до +30 px от её края (середина в columnFadeOffset
    // правее, σ = columnFadeSigma); резкий срез давал «ступеньку» у верхнего и нижнего края окна
    const float colW = pt(t.sidebarInset + t.sidebarWidth);
    GlassStyle col = columnGlass(active_);
    col.shadowOpacity = 0;
    // [M] тёмное: колонка у Mac — тона фона окна над любыми обоями (над тестовыми 44 и 44, над обоями пользователя 31 и
    // 32, над Monterey — тот же фиолетовый, что и фон окна). Без этого над тёмными обоями поле вокруг панели было светлее
    // фона справа на 8–10 из 255
    if (dark && t.columnFollowsWindow > 0.5f && col.labScale > 0) followWindow(col);
    const float fadeX = colW + pt(t.columnFadeOffset), fadeSigma = pt(t.columnFadeSigma);
    const RectF colClip{0, 0, fadeX + fadeSigma * 3.5f, height_};
    shape(col, RectF{0, 0, width_, height_}, pt(t.windowRadius), &colClip, n, RectF{0, 0, width_, height_}, fadeX, fadeSigma);
    // 3) Плавающая боковая панель — своё стекло с тенью
    const RectF sb{pt(t.sidebarInset), pt(t.sidebarInset), pt(t.sidebarWidth), height_ - pt(t.sidebarInset) * 2};
    GlassStyle side = sidebarGlass(active_);
    // Стекло панели размывает то, что под ним у Mac: собственный фон окна (непрозрачный, окрашенный обоями) и обои с
    // окнами только вокруг окна — гауссово размытие σ = blur стиля (prepareSidebarBackdrop), материал — Lab стиля. [M]
    // Середина панели — материал над фоном окна: над Monterey фиолетовая, как фон окна (с постоянной серой серединой
    // ошибка там была 5.2 из 255); у края — цвет обоев за краем окна, а не под ним: окно над границей красного и серого
    // (c-00.25.27) у Mac у левого края красное 74/34/34, с размытием всех обоев выходило 56/45/43. Окно не в фокусе —
    // ровный цвет от фона окна
    if (dark && !active_ && t.columnFollowsWindow > 0.5f && side.labScale > 0) followWindow(side);
    if (active_ && bg.srv && prepareSidebarBackdrop(winColor, side.blur * scale_)) {
        glassBg.srv = fillOutSrv_.Get();
        side.blur = 0; // уже размыто
    }
    // [M] несжатые c-00.24.53/23.30: тень панели видна только под ней — полоса под панелью темнее поля слева на 12 у панели
    // и на 6 у края окна; справа от панели затемнение даёт мягкий край колонки (отдельная тень там делала край вдвое
    // темнее Mac). Тень рисуется отдельно, под панелью, и гаснет вправо так же, как колонка; сама панель — без тени
    if (side.shadowOpacity > 0) {
        const RectF below{0, sb.bottom(), width_, height_ - sb.bottom()};
        shape(side, sb, pt(t.sidebarRadius), &below, n, RectF{0, 0, width_, height_}, fadeX, fadeSigma);
    }
    side.shadowOpacity = 0;
    shape(side, sb, pt(t.sidebarRadius), nullptr, n, RectF{0, 0, width_, height_});
}

// Перетаскивание края: буферы окна и тени — сразу на всю высоту рабочей области (пересоздавать их на каждом шаге —
// около 2 мс); после — снова ровно по окну
void AppWindow::reserveForResize(bool on) {
    resizing_ = on; // слои — после, всё окно и так меняется каждый кадр
    const int m = (int)shadowMargin_;
    // Окно с шириной за край — запас и по ширине (вся рабочая область)
    const UINT w = spec_.resizeWidth ? (UINT)std::max<LONG>(rect_.right - rect_.left, monitor_.work.right - monitor_.work.left)
                                     : (UINT)(rect_.right - rect_.left),
               h = spec_.resizeWidth ? (UINT)std::max<LONG>(rect_.bottom - rect_.top, monitor_.work.bottom - monitor_.work.top)
                                     : (UINT)std::max<LONG>(0, monitor_.work.bottom - monitor_.work.top);
    surface_.reserve(on ? w : 0, on ? h : 0);
    if (shadow_) shadowSurface_.reserve(on ? w + 2 * m : 0, on ? h + 2 * m : 0);
    shadowDirty_ = true; // буферы новые — тень и окно рисуются заново
    invalidate();
}

void AppWindow::render() {
    LARGE_INTEGER t;
    if (pendingRectSet_) {
        pendingRectSet_ = false;
        setRect(pendingRect_);
    }
    QueryPerformanceCounter(&t);
    if (shadowDirty_) renderShadow();
    profAdd(kProfShadow, t);
    gpuMark(kProfShadow);
    if (!dirty_ && !scrollDirty_) return;
    if (!hwnd_ || !surface_.hwnd() || IsIconic(hwnd_)) {
        dirty_ = scrollDirty_ = false;
        scrollSeen_ = scroll_.value();
        return;
    }
    // Слои (Spec.layeredContent): основа без прокручиваемого — только когда в ней что-то сменилось; сменилась одна прокрутка
    // — сдвиг полотна и две узкие полосы (AppWindowLayers.cpp). Поверхности слоёв — до основы: не создались — кадр полностью
    bool layered = layeredWanted();
    if (layered && !layersPrepare()) layered = false;
    const bool layersOff = !layered && layers_.on;
    if (layersOff || (layered && !layers_.on)) dirty_ = true; // основа — снова со всем / без прокручиваемого
    // Слоёв нет и не будет (лист, scroll max 0, дробный край колонки, слои не создались), а пришла одна прокрутка
    // (invalidateScroll без смены значения: ползунок тянут вбок или за край) — кадр полный. Иначе ветка «одна прокрутка»
    // ниже снова положила бы полотно и полосу поверх основы, где строки уже есть, — двойной текст и полоса прокрутки
    // (ревью 03.12.2026, проба P1: 5185 px, до 64 из 255)
    if (!layered && scrollDirty_) dirty_ = true;
    // Темп монитора окна (Surface::paced) — и у кадра одной прокрутки: на мониторе медленнее часов кадры не чаще его
    // обновления. Основа не готова — ничего не трогать: слои убирает только тот кадр, что выводит основу со всем (иначе
    // до него на экране — список без строк: проверка ревью 03.12.2026, 75 Гц при часах 240 Гц — 2 такта из 3)
    if (!(noPace_ ? surface_.waitReady(0) : surface_.ready())) return;
    if (!dirty_) {
        surface_.markFrame();
        scrollDirty_ = false;
        scrollSeen_ = scroll_.value();
        renderLayers(false);
        ++presented_;
        return;
    }
    dirty_ = scrollDirty_ = false;
    scrollSeen_ = scroll_.value();
    layerBase_ = layered;
    colorLayer_.setExact(spec_.layeredContent);
    ensureColorManagement();
    ensureLayers();
    auto* d2d = env_.dev->d2d.Get();
    const UINT W = surface_.width(), H = surface_.height();
    ID3D11RenderTargetView* rtv = surface_.beginFrame();
    BackdropView bg;
    if (backdrop_ && regions_.count(backdrop_)) {
        const int r = regions_[backdrop_];
        const SIZE s = backdrop_->regionSize(r);
        bg = BackdropView{backdrop_->regionSrv(r), (UINT)s.cx, (UINT)s.cy, shadowMargin_, shadowMargin_};
    }
    QueryPerformanceCounter(&t);
    drawGlass(rtv, W, H, bg);
    surface_.finish(); // стекло (если не в шейдере) — из sRGB в профиль монитора; содержимое ляжет поверх уже в его цветах
    profAdd(kProfGlass, t);
    gpuMark(kProfGlass);

    // Слои эффекта края: содержимое и список боковой панели
    QueryPerformanceCounter(&t);
    d2d->SetTarget(contentLayer_.Get());
    d2d->BeginDraw();
    d2d->Clear(D2D1::ColorF(0, 0, 0, 0));
    drawContent(d2d);
    // Полоса прокрутки содержимого — справа, во всю высоту под панелью инструментов (у страницы с шапкой — под линией).
    // Слой содержимого начинается у края боковой панели
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    if (!layerBase_) {
        RectF track = contentScrollTrack();
        track.x -= pt(T().sidebarInset + T().sidebarWidth);
        drawScrollbar(d2d, track, scroll_.value(), scroll_.max(), height_, contentBar_);
    }
    d2d->EndDraw();
    d2d->SetTarget(sideLayer_.Get());
    d2d->BeginDraw();
    d2d->Clear(D2D1::ColorF(0, 0, 0, 0));
    drawSidebarList(d2d);
    d2d->EndDraw();
    profAdd(kProfLayers, t);
    gpuMark(kProfLayers);

    // Всё нарисованное D2D — в свой слой и через пересчёт цвета поверх стекла (оно уже в цветах монитора), как у macOS
    QueryPerformanceCounter(&t);
    colorLayer_.begin(d2d, surface_.d2dTarget());
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    drawChrome(d2d);
    drawSheets(d2d);
    if (layerBase_) {
        // Места полос слоёв — в основе пусто: там всё (строки, полоса прокрутки, кромка) рисуют сами полосы
        RectF tr, rr, br;
        layersGeometry(tr, rr, br);
        d2d->SetTransform(D2D1::Matrix3x2F::Identity());
        for (const RectF& r : {rr, br}) {
            if (r.w < 1 || r.h < 1) continue;
            d2d->PushAxisAlignedClip(toD2D(r), D2D1_ANTIALIAS_MODE_ALIASED);
            d2d->Clear(D2D1::ColorF(0, 0, 0, 0));
            d2d->PopAxisAlignedClip();
        }
    }
    colorLayer_.end(d2d, surface_.d2dTarget());
    profAdd(kProfChrome, t);
    gpuMark(kProfChrome);
    d2d->SetTarget(nullptr);
    if (!snapshotPath_.empty()) {
        ComPtr<ID3D11Resource> res;
        rtv->GetResource(&res);
        ComPtr<ID3D11Texture2D> tex;
        res.As(&tex);
        saveSnapshot(tex.Get());
        snapshotPath_.clear();
        if (snapshotDone_) {
            auto done = std::move(snapshotDone_);
            snapshotDone_ = nullptr;
            done();
        }
    }
    QueryPerformanceCounter(&t);
    surface_.present();
    ++presented_;
    ++baseFrames_;
    // Слои — прочь тем же Commit, что и основа со всем (deferCommit: один на кадр). Основа не дошла до композитора (повтор
    // из ready) — слои остаются, следующий кадр снова полностью
    if (layersOff) {
        if (surface_.delivered()) hideLayers();
        else dirty_ = true;
    }
    layers_.bareBase = layerBase_;
    layerBase_ = false;
    // Окно появляется готовым: нарисован второй кадр и стекло видит, что под окном, или ждать дольше незачем (tick)
    if (appearing_ == Appear::Waiting && ++appearRenders_ >= 2 && bg.srv) startAppear(Appear::Opening);
    profAdd(kProfPresent, t);
    gpuMark(kProfPresent);
    if (layered) renderLayers(true);
    // Средний цвет фона ещё в пути (windowAverage) — кадр, когда он придёт (в простое копий нет — и кадров нет)
    if (windowAveragePending()) invalidate();
}

namespace {

using WaitForCompositorClockFn = DWORD(WINAPI*)(UINT, const HANDLE*, DWORD);

// Квантиль (ближайший ранг) отсортированного ряда
double quantile(const std::vector<double>& sorted, double q) {
    if (sorted.empty()) return 0;
    const size_t k = (size_t)std::ceil(q * (double)sorted.size());
    return sorted[std::min(sorted.size() - 1, k > 0 ? k - 1 : 0)];
}

} // namespace

std::string AppWindow::bench() {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    auto now = [&] {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        return double(t.QuadPart) * 1000.0 / double(f.QuadPart);
    };
    // Такт — по часам композитора, как у FrameClock в работе: кадры идут в ритме экрана, ожидание такта в замер не входит
    static const auto waitClock =
        reinterpret_cast<WaitForCompositorClockFn>(GetProcAddress(GetModuleHandleW(L"dcomp.dll"), "DCompositionWaitForCompositorClock"));
    auto waitTick = [&] {
        if (waitClock) waitClock(0, nullptr, 100);
        else DwmFlush();
    };
    double periodMs = 1000.0 / 60;
    std::string out;
    {
        DEVMODEW dm{};
        dm.dmSize = sizeof(dm);
        if (EnumDisplaySettingsW(monitor_.device.c_str(), ENUM_CURRENT_SETTINGS, &dm) && dm.dmDisplayFrequency > 1)
            periodMs = 1000.0 / dm.dmDisplayFrequency;
        char b[160];
        snprintf(b, sizeof(b), "display %.0f Hz (period %.2f ms), window %d x %d", 1000.0 / periodMs, periodMs, (int)width_, (int)height_);
        out += b;
        out += (describeContent().empty() ? std::string() : ", " + describeContent()) + "\n";
    }
    GpuFrameTimer gpu;
    const bool haveGpu = gpu.init(*env_.dev);
    if (!haveGpu) out += "gpu timestamps: not available\n";
    static const char* kParts[kProfSlots] = {"window pos",    "surface resize",  "shadow resize",    "layout",         "backdrop", "shadow (all)",
                                             "glass+color",   "content layers",  "chrome+color",     "present",        "  shadow d2d",
                                             "  shadow present", "  window color", "commit", "content strips", "right band",
                                             "  rows: layouts", "  rows: text", "  rows: shapes", "  rows: icons", "  toolbar",
                                             "  sidebar", "  content+edge", "  header etc", "  band: content", "  band: mask+rim",
                                             "  band: effect", "  band: deliver"};
    struct Frame {
        double cpu = 0, change = 0, gap = 0, gpu = -1, gpuSpan = -1;
        double parts[kProfSlots]{}, gpuParts[kProfSlots]{};
    };
    // Сценарий: n кадров; change(i) — изменение кадра i (прокрутка, размер), в том же такте — такт окна, рисование и Commit.
    // Кадр, который поверхность не приняла (темп монитора), рисуется в следующий такт тем же шагом
    auto run = [&](const char* title, int n, const std::function<void(int)>& change) {
        std::vector<Frame> frames;
        frames.reserve(n);
        std::vector<int> attemptFrame; // попытка (метки GPU) → кадр; −1 — не нарисован
        std::vector<GpuFrameTimer::Result> gres;
        double parts[kProfSlots];
        int notReady = 0;
        double lastStart = -1;
        const double dt = periodMs / 1000.0;
        // Разогрев: первый кадр сценария (буферы, раскладка) — не в счёт; замер — с шага 1 (шаг 0 у разогрева, повтор его был
        // бы почти пустым кадром)
        prof_ = nullptr;
        gpuProf_ = nullptr;
        waitTick();
        change(0);
        tick(dt);
        if (needsRender()) render();
        env_.dev->flushCommit();
        prof_ = parts;
        bool retry = false;
        for (int i = 0; i < n;) {
            waitTick();
            const double t0 = now();
            std::fill(parts, parts + kProfSlots, 0.0);
            Frame fr;
            if (!retry) change(i + 1);
            tick(dt);
            fr.change = now() - t0;
            const int attempt = (int)attemptFrame.size();
            if (haveGpu) {
                gpuProf_ = &gpu;
                gpu.begin(attempt);
            }
            // Рисуется то, что сменилось (как в работе: AppHost::frame), — не «всё заново»
            const uint64_t before = presented_;
            const bool need = needsRender();
            if (need) render();
            const bool drawn = !need || presented_ != before;
            LARGE_INTEGER tc;
            QueryPerformanceCounter(&tc);
            env_.dev->flushCommit();
            profAdd(kProfCommit, tc);
            if (haveGpu) {
                gpu.end();
                gpuProf_ = nullptr;
            }
            fr.cpu = now() - t0;
            attemptFrame.push_back(drawn ? (int)frames.size() : -1);
            if (haveGpu) gpu.collect(gres, false);
            if (!drawn) {
                ++notReady;
                retry = true;
                continue;
            }
            retry = false;
            fr.gap = lastStart < 0 ? periodMs : t0 - lastStart;
            lastStart = t0;
            std::copy(parts, parts + kProfSlots, fr.parts);
            frames.push_back(fr);
            ++i;
        }
        prof_ = nullptr;
        if (haveGpu) gpu.collect(gres, true);
        int gpuFrames = 0;
        for (const auto& r : gres) {
            if (r.frame < 0 || r.frame >= (int)attemptFrame.size() || attemptFrame[r.frame] < 0) continue;
            Frame& fr = frames[attemptFrame[r.frame]];
            fr.gpu = r.total;
            fr.gpuSpan = r.span;
            std::copy(r.parts.begin(), r.parts.end(), fr.gpuParts);
            ++gpuFrames;
        }
        // Отчёт
        char b[256];
        std::string s;
        snprintf(b, sizeof(b), "== %s: %d frames\n", title, n);
        s += b;
        auto row = [&](const char* name, std::vector<double> v, int measured) {
            std::sort(v.begin(), v.end());
            const int over = (int)std::count_if(v.begin(), v.end(), [&](double x) { return x > periodMs; });
            snprintf(b, sizeof(b), "  %-4s p50 %5.2f  p95 %5.2f  p99 %5.2f  max %5.2f ms   over %.2f ms: %d of %d\n", name, quantile(v, 0.5),
                     quantile(v, 0.95), quantile(v, 0.99), v.empty() ? 0.0 : v.back(), periodMs, over, measured);
            s += b;
        };
        std::vector<double> cpu, gpuT, spanT;
        int missed = 0, hitch = 0;
        for (size_t k = 0; k < frames.size(); ++k) {
            cpu.push_back(frames[k].cpu);
            if (frames[k].gpu >= 0) gpuT.push_back(frames[k].gpu);
            if (frames[k].gpuSpan >= 0) spanT.push_back(frames[k].gpuSpan);
            if (k > 0 && frames[k].gap > periodMs * 1.5) ++missed;
            if (k > 0 && frames[k].gap > periodMs * 2.5) ++hitch;
        }
        row("cpu", cpu, (int)cpu.size());
        if (haveGpu) {
            row("gpu", gpuT, (int)gpuT.size());
            row("span", spanT, (int)spanT.size()); // GPU от начала кадра до конца — с простоем, пока процессор пишет команды
        }
        snprintf(b, sizeof(b), "  ticks: missed %d (gap > 1.5 periods), hitch %d (gap > 2.5 periods); surface not ready %d; gpu disjoint %d, waits %d\n",
                 missed, hitch, notReady, haveGpu ? gpu.disjoint() : 0, haveGpu ? gpu.waits() : 0);
        s += b;
        s += "  part                 cpu avg    p95   gpu avg    p95\n";
        auto partRow = [&](const char* name, auto cpuOf, auto gpuOf) {
            std::vector<double> c, g;
            for (const Frame& fr : frames) {
                c.push_back(cpuOf(fr));
                if (fr.gpu >= 0) g.push_back(gpuOf(fr));
            }
            std::sort(c.begin(), c.end());
            std::sort(g.begin(), g.end());
            double ca = 0, ga = 0;
            for (double x : c) ca += x;
            for (double x : g) ga += x;
            ca /= std::max<size_t>(1, c.size());
            ga /= std::max<size_t>(1, g.size());
            if (ca < 0.0005 && ga < 0.0005) return;
            if (g.empty() || ga < 0.0005)
                snprintf(b, sizeof(b), "    %-18s %6.3f %6.3f\n", name, ca, quantile(c, 0.95));
            else
                snprintf(b, sizeof(b), "    %-18s %6.3f %6.3f   %6.3f %6.3f\n", name, ca, quantile(c, 0.95), ga, quantile(g, 0.95));
            s += b;
        };
        partRow("change + tick", [](const Frame& fr) { return fr.change; }, [](const Frame&) { return 0.0; });
        for (int p = 0; p < kProfSlots; ++p)
            partRow(kParts[p], [p](const Frame& fr) { return fr.parts[p]; }, [p](const Frame& fr) { return fr.gpuParts[p]; });
        out += s;
    };

    // 1. Прокрутка рывками: до конца и обратно за 120 кадров, дважды — у длинного списка каждый кадр другие строки
    scroll_.setMax(contentH_ - height_);
    const float maxS = std::max(0.0f, scroll_.max());
    run("scroll jumps", 240, [&](int i) { scroll_.jumpTo(maxS * (0.5f - 0.5f * std::cos(i / 120.0f * 2 * 3.14159265f))); });
    // 2. Плавная прокрутка: 10 pt за кадр (2400 pt/с на 240 Гц) — вниз 240 кадров и обратно; у короткой страницы — от края
    // до края туда-обратно
    {
        const float v = pt(10);
        run("scroll smooth", 480, [&](int i) {
            float p = v * (float)(i < 240 ? i : 480 - i);
            if (maxS > 0) {
                p = std::fmod(p, 2 * maxS);
                if (p > maxS) p = 2 * maxS - p;
            } else {
                p = 0;
            }
            scroll_.jumpTo(p);
        });
    }
    scroll_.jumpTo(0);
    // 3. Высота окна: 6 px за шаг, 60 шагов и обратно, дважды. Растёт, если ему есть куда в рабочей области монитора, иначе
    // уменьшается: за край рабочей области окно не тянут, а буферы с запасом (reserveForResize) — только до него
    {
        const RECT base = rect_;
        const int dir = base.bottom + 360 <= monitor_.work.bottom ? 1 : -1;
        reserveForResize(true);
        run("height", 240, [&](int i) {
            RECT r = base;
            const int k = i % 120;
            r.bottom += dir * (k < 60 ? k : 120 - k) * 6;
            setRect(r);
        });
        setRect(base);
        reserveForResize(false);
    }
    // 4. Ширина окна (Spec.resizeWidth): так же (растёт вправо или уменьшается)
    if (spec_.resizeWidth) {
        const RECT base = rect_;
        const int dir = base.right + 360 <= monitor_.work.right ? 1 : -1;
        reserveForResize(true);
        run("width", 240, [&](int i) {
            RECT r = base;
            const int k = i % 120;
            r.right += dir * (k < 60 ? k : 120 - k) * 6;
            setRect(r);
        });
        setRect(base);
        reserveForResize(false);
    }
    prof_ = nullptr;
    gpuProf_ = nullptr;
    invalidate();
    return out;
}

namespace {

bool readTex(Device& dev, ID3D11Texture2D* tex, std::vector<uint8_t>& out, UINT& w, UINT& h) {
    if (!tex) return false;
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    w = d.Width;
    h = d.Height;
    D3D11_TEXTURE2D_DESC sd = d;
    sd.MipLevels = sd.ArraySize = 1;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> st;
    if (FAILED(dev.d3d->CreateTexture2D(&sd, nullptr, &st))) return false;
    dev.ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, tex, 0, nullptr);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(dev.ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    out.resize((size_t)w * h * 4);
    for (UINT y = 0; y < h; ++y) memcpy(out.data() + (size_t)y * w * 4, (const uint8_t*)m.pData + (size_t)y * m.RowPitch, (size_t)w * 4);
    dev.ctx->Unmap(st.Get(), 0);
    return true;
}

} // namespace

void AppWindow::saveSnapshot(ID3D11Texture2D* windowTex) {
    // Как на экране: фон под окном (с полем под тень), тень, само окно — непрозрачная картинка
    std::vector<uint8_t> bg, sh, win;
    UINT bw = 0, bh = 0, sw = 0, shh = 0, ww = 0, wh = 0;
    ID3D11Texture2D* bgTex = backdrop_ && regions_.count(backdrop_) ? backdrop_->regionTexture(regions_[backdrop_]) : nullptr;
    readTex(*env_.dev, bgTex, bg, bw, bh);
    // Тень — заново в свою картинку: буфер окна-спутника после показа на экране прочитать нельзя
    {
        const int mm = (int)shadowMargin_;
        const D2D1_SIZE_U ssz = D2D1::SizeU((UINT)std::ceil(width_) + 2 * mm, (UINT)std::ceil(height_) + 2 * mm);
        auto* d2d = env_.dev->d2d.Get();
        ComPtr<ID2D1Bitmap1> tgt, cpu;
        D2D1_BITMAP_PROPERTIES1 tp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        D2D1_BITMAP_PROPERTIES1 cp = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_CPU_READ | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
                                                             D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        ComPtr<ID2D1Image> prevTarget;
        d2d->GetTarget(&prevTarget);
        if (SUCCEEDED(d2d->CreateBitmap(ssz, nullptr, 0, &tp, &tgt)) && SUCCEEDED(d2d->CreateBitmap(ssz, nullptr, 0, &cp, &cpu))) {
            drawShadow(d2d, tgt.Get(), ssz);
            if (SUCCEEDED(cpu->CopyFromBitmap(nullptr, tgt.Get(), nullptr))) {
                D2D1_MAPPED_RECT mr{};
                if (SUCCEEDED(cpu->Map(D2D1_MAP_OPTIONS_READ, &mr))) {
                    sw = ssz.width;
                    shh = ssz.height;
                    sh.resize((size_t)sw * shh * 4);
                    for (UINT y = 0; y < shh; ++y) memcpy(sh.data() + (size_t)y * sw * 4, mr.bits + (size_t)y * mr.pitch, (size_t)sw * 4);
                    cpu->Unmap();
                }
            }
        }
        d2d->SetTarget(prevTarget.Get());
    }
    readTex(*env_.dev, windowTex, win, ww, wh);
    const int m = (int)shadowMargin_;
    const UINT W = ww + 2 * m, H = wh + 2 * m;
    std::vector<uint8_t> out((size_t)W * H * 4, 0);
    for (UINT y = 0; y < H; ++y)
        for (UINT x = 0; x < W; ++x) {
            float c[3] = {40, 40, 40};
            if (!bg.empty() && x < bw && y < bh) {
                const size_t j = ((size_t)y * bw + x) * 4;
                c[0] = bg[j];
                c[1] = bg[j + 1];
                c[2] = bg[j + 2];
            }
            auto over = [&](const std::vector<uint8_t>& src, UINT sw2, UINT sh2, int ox, int oy) {
                const int sx = (int)x - ox, sy = (int)y - oy;
                if (src.empty() || sx < 0 || sy < 0 || sx >= (int)sw2 || sy >= (int)sh2) return;
                const size_t j = ((size_t)sy * sw2 + sx) * 4;
                const float a = src[j + 3] / 255.0f;
                for (int k = 0; k < 3; ++k) c[k] = src[j + k] + c[k] * (1 - a);
            };
            over(sh, sw, shh, 0, 0);
            over(win, ww, wh, m, m);
            const size_t i = ((size_t)y * W + x) * 4;
            for (int k = 0; k < 3; ++k) out[i + k] = (uint8_t)std::clamp((int)std::lround(c[k]), 0, 255);
            out[i + 3] = 255;
        }
    writePngFile(*env_.dev, out, W, H, snapshotPath_);
}

void AppWindow::setHeight(int h) {
    RECT r = rect_;
    r.bottom = r.top + std::max(h, (int)std::ceil(T().windowMinHeight * scale_));
    setRect(r);
}

void AppWindow::setWidth(int w) {
    if (!spec_.resizeWidth) return;
    RECT r = rect_;
    r.right = r.left + std::max(w, (int)std::ceil(T().windowMinWidth * scale_));
    setRect(r);
}

bool AppWindow::loadState(RECT& r, MonitorInfo& mon) const {
    if (spec_.statePath.empty()) return false;
    bool ok = false;
    const Json st = Json::parse(readFileUtf8(spec_.statePath, &ok));
    if(!ok || !st.isObject() || !(std::abs(st["x"].num())<100000 && std::abs(st["y"].num())<100000 &&
        st["w"].num()>0 && st["w"].num()<=32768 && st["h"].num()>0 && st["h"].num()<=32768 &&
        st["scale"].num(1)>=.1 && st["scale"].num(1)<=6)) return false;
    const RECT was{(LONG)st["x"].num(), (LONG)st["y"].num(), (LONG)(st["x"].num() + st["w"].num()), (LONG)(st["y"].num() + st["h"].num())};
    // Монитор, где было окно; его нет (отключили) — ближайший. Размер — тот же в pt (масштаб мог смениться)
    HMONITOR hm = MonitorFromRect(&was, MONITOR_DEFAULTTONEAREST);
    bool found = false;
    for (const MonitorInfo& m : enumerateMonitors())
        if (m.handle == hm) {
            mon = m;
            found = true;
        }
    if (!found) return false;
    const auto& T = this->T();
    const float s=scaleOn(mon);
    const float k=s/float(st["scale"].num(1));
    LONG w=spec_.resizeWidth?LONG(std::lround((was.right-was.left)*k)):LONG(std::ceil(T.windowWidth*s));
    LONG h=LONG(std::lround((was.bottom-was.top)*k));
    r=appframe::fit({was.left,was.top,was.left+w,was.top+h},mon.work,s,T.windowMinWidth,T.windowMinHeight);
    return true;
}

void AppWindow::saveState() const {
    if (onPlaceChanged) onPlaceChanged();
    // Свёрнутое и развёрнутое Windows окно (Win+↑, П10) — не своё место: остаётся записанное раньше
    if (spec_.statePath.empty() || !hwnd_ || IsIconic(hwnd_) || IsZoomed(hwnd_)) return;
    Json st = Json::object();
    st.set("x", Json((double)rect_.left));
    st.set("y", Json((double)rect_.top));
    st.set("w", Json((double)(rect_.right - rect_.left)));
    st.set("h", Json((double)(rect_.bottom - rect_.top)));
    st.set("scale", Json((double)scale_));
    writeFileUtf8(spec_.statePath, st.dump(2));
}

void AppWindow::moveTo(int x, int y) {
    RECT r = rect_;
    OffsetRect(&r, x - r.left, y - r.top);
    setRect(r);
}

void AppWindow::renderShadow() {
    shadowDirty_ = false;
    if (!shadow_ || !shadowSurface_.hwnd() || !shadowSurface_.ready()) {
        shadowDirty_ = !!shadow_;
        return;
    }
    shadowActive_ = active_;
    auto* d2d = env_.dev->d2d.Get();
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    shadowSurface_.beginFrame();
    drawShadow(d2d, shadowSurface_.d2dTarget(), shadowSurface_.d2dTarget()->GetPixelSize());
    profAdd(kProfShadowD2D, t);
    QueryPerformanceCounter(&t);
    shadowSurface_.present();
    profAdd(kProfShadowPresent, t);
}

void AppWindow::drawShadow(ID2D1DeviceContext* d2d, ID2D1Image* target, D2D1_SIZE_U sz) {
    const auto& t = T();
    d2d->SetTarget(target);
    d2d->BeginDraw();
    d2d->Clear(D2D1::ColorF(0, 0, 0, 0));
    const float m = shadowMargin_;
    const float radius = pt(active_ ? t.shadowRadius : t.shadowInactiveRadius);
    const bool dark = env_.cfg->isDark();
    const float opacity = active_ ? (dark ? t.shadowOpacityDark : t.shadowOpacity) : (dark ? t.shadowInactiveOpacityDark : t.shadowInactiveOpacity);
    const float dy = pt(active_ ? t.shadowOffsetY : t.shadowInactiveOffsetY);
    const D2D1_RECT_F wr = D2D1::RectF(m, m, m + width_, m + height_);
    auto shape = makeContinuousRect(env_.dev->d2dFactory.Get(), wr, pt(t.windowRadius), env_.cfg->theme().cornerExponent);
    // Мягкая тень: фигура окна, размытая эффектом «Тень» D2D, со сдвигом вниз; плюс тонкий тёмный контур у края.
    // Маска — по окну с полем, а не по всей поверхности: у перетаскивания края поверхность с запасом, размытие — по маске.
    // [M] Картинка маски и эффекты — с прошлого раза (создавать их на каждом шаге перетаскивания края стоило ~0.4 мс): маска
    // не меньше нужного, размытию — ровно её нужная часть (Crop), как прежде картинка своего размера
    D2D1_BITMAP_PROPERTIES1 props =
        D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    const D2D1_SIZE_U maskSize = D2D1::SizeU(std::min(sz.width, (UINT)std::ceil(width_ + 2 * m)), std::min(sz.height, (UINT)std::ceil(height_ + 2 * m)));
    if (shadowMask_ && (shadowMask_->GetPixelSize().width < maskSize.width || shadowMask_->GetPixelSize().height < maskSize.height))
        shadowMask_.Reset();
    if (!shadowMask_) d2d->CreateBitmap(maskSize, nullptr, 0, &props, &shadowMask_);
    if (!shadowFx_ && SUCCEEDED(d2d->CreateEffect(CLSID_D2D1Shadow, &shadowFx_)) && SUCCEEDED(d2d->CreateEffect(CLSID_D2D1Crop, &shadowCrop_)))
        shadowFx_->SetInputEffect(0, shadowCrop_.Get());
    if (shape && shadowMask_) {
        d2d->SetTarget(shadowMask_.Get());
        d2d->PushAxisAlignedClip(D2D1::RectF(0, 0, (float)maskSize.width, (float)maskSize.height), D2D1_ANTIALIAS_MODE_ALIASED);
        d2d->Clear(D2D1::ColorF(0, 0, 0, 0));
        d2d->PopAxisAlignedClip();
        d2d->FillGeometry(shape.Get(), brush(Color{0, 0, 0, 1}));
        d2d->SetTarget(target);
        if (shadowFx_ && shadowCrop_) {
            shadowCrop_->SetInput(0, shadowMask_.Get());
            shadowCrop_->SetValue(D2D1_CROP_PROP_RECT, D2D1::Vector4F(0, 0, (float)maskSize.width, (float)maskSize.height));
            shadowFx_->SetValue(D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, radius / 2.5f);
            shadowFx_->SetValue(D2D1_SHADOW_PROP_COLOR, D2D1::Vector4F(0, 0, 0, opacity));
            d2d->DrawImage(shadowFx_.Get(), D2D1::Point2F(0, dy));
            shadowCrop_->SetInput(0, nullptr);
        }
        // Контур 1 px целиком снаружи окна [M] s3, s7, s8: в светлом — фон темнее на ~20 %, в тёмном — чёрная линия
        {
            const float px = std::max(1.0f, std::round(pt(1)));
            if (auto outer = makeContinuousRect(env_.dev->d2dFactory.Get(), D2D1::RectF(wr.left - px / 2, wr.top - px / 2, wr.right + px / 2, wr.bottom + px / 2),
                                                pt(t.windowRadius) + px / 2, env_.cfg->theme().cornerExponent))
                d2d->DrawGeometry(outer.Get(), brush(active_ ? C().windowOutline : C().windowOutlineInactive), px);
        }
        // Внутри фигуры — пусто: прозрачные углы окна показывают тень только снаружи
        d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
        d2d->FillGeometry(shape.Get(), brush(Color{0, 0, 0, 0}));
        d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    }
    d2d->EndDraw();
    d2d->SetTarget(nullptr);
}

// Эффект края под панелью инструментов [M] s8 (тёмное — кадры 10230, 20250, 24930: яркость текста и края группы по
// строкам; светлое — 33030): содержимое у края почти не размывается, а растворяется в фоне окна. Видимость
// V(y) = tail + (1 − tail)·L((y − center) / scale), L — логистика (тёмное: 50 % у низа панели, 15 % и 85 % — в 9 pt выше
// и ниже, выше — ничего; светлое мягче, выше остаётся ~15 %). Чем меньше видно, тем больше в смеси размытого (edgeBlur).
// Гаснет само содержимое (маска прозрачности) — под ним настоящий фон окна, без подмешанного цвета, поэтому полосы с
// краем нет. amount — насколько эффект проявился (0 — содержимое под панель не ушло, слой рисуется как есть)
void AppWindow::drawEdgeFade(ID2D1DeviceContext* d2d, ID2D1Bitmap1* layer, RectF dst, float center, float scale, float tail, float sigma,
                                float amount) {
    scale = std::max(0.1f, scale);
    const float yc = dst.y + center, y0 = yc - scale * 4, y1 = yc + scale * 4; // выше y0 — хвост, ниже y1 — как есть
    if (amount <= 0.001f) {
        d2d->DrawBitmap(layer, toD2D(dst), 1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
        return;
    }
    d2d->PushAxisAlignedClip(D2D1::RectF(dst.x, y1, dst.right(), dst.bottom()), D2D1_ANTIALIAS_MODE_ALIASED);
    d2d->DrawBitmap(layer, toD2D(dst), 1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
    d2d->PopAxisAlignedClip();
    // Выше y1: резкое с долей V·(1 − w) / (1 − V·w), поверх него размытое с долей V·w — вместе V содержимого (резкого
    // (1 − w), размытого w), остальное — фон окна
    constexpr int kStops = 9;
    D2D1_GRADIENT_STOP sharpStops[kStops], blurStops[kStops];
    for (int i = 0; i < kStops; ++i) {
        const float f = (float)i / (kStops - 1);
        const float l = 1.0f / (1.0f + std::exp(-(y0 + (y1 - y0) * f - yc) / scale));
        const float v = 1.0f - amount * (1.0f - (tail + (1.0f - tail) * l));
        const float w = amount * (1.0f - l);
        const float a2 = v * w, a1 = a2 < 0.999f ? v * (1.0f - w) / (1.0f - a2) : 0.0f;
        sharpStops[i] = {f, D2D1::ColorF(0, 0, 0, std::clamp(a1, 0.0f, 1.0f))};
        blurStops[i] = {f, D2D1::ColorF(0, 0, 0, std::clamp(a2, 0.0f, 1.0f))};
    }
    auto masked = [&](const D2D1_GRADIENT_STOP* stops, auto draw) {
        ComPtr<ID2D1GradientStopCollection> coll;
        ComPtr<ID2D1LinearGradientBrush> mask;
        if (FAILED(d2d->CreateGradientStopCollection(stops, kStops, &coll)) ||
            FAILED(d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, y0), D2D1::Point2F(0, y1)), coll.Get(),
                                                  &mask)))
            return;
        ComPtr<ID2D1Layer> lay;
        d2d->CreateLayer(&lay);
        d2d->PushLayer(D2D1::LayerParameters(D2D1::RectF(dst.x, dst.y, dst.right(), y1), nullptr, D2D1_ANTIALIAS_MODE_ALIASED,
                                             D2D1::IdentityMatrix(), 1.0f, mask.Get()),
                       lay.Get());
        draw();
        d2d->PopLayer();
    };
    masked(sharpStops, [&] { d2d->DrawBitmap(layer, toD2D(dst), 1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR); });
    if (blur_ && crop_ && sigma > 0.1f)
        masked(blurStops, [&] {
            crop_->SetInput(0, layer);
            crop_->SetValue(D2D1_CROP_PROP_RECT, D2D1::Vector4F(0, 0, dst.w, y1 - dst.y + sigma * 3));
            blur_->SetInputEffect(0, crop_.Get());
            blur_->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, sigma);
            d2d->DrawImage(blur_.Get(), D2D1::Point2F(dst.x, dst.y));
        });
}

void AppWindow::drawChrome(ID2D1DeviceContext* d2d) {
    const auto& t = T();
    const PrefsColors& c = C();
    // Содержимое (слой) с эффектом края под панелью инструментов; слой — от края боковой панели
    const float colW = pt(t.sidebarInset + t.sidebarWidth);
    const RectF contentDst{colW, 0, width_ - colW, height_};
    LARGE_INTEGER tp;
    QueryPerformanceCounter(&tp);
    {
        ComPtr<ID2D1Layer> layer;
        d2d->CreateLayer(&layer);
        d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), windowShape()), layer.Get());
        // [M] светлое растворяет мягче и с меньшим размытием (s8 33030), чем тёмное (10230) — свои значения
        const bool dark = env_.cfg->isDark();
        drawEdgeFade(d2d, contentLayer_.Get(), contentDst, pt(t.toolbarHeight + (dark ? t.edgeCenter : t.edgeCenterLight)),
                     pt(dark ? t.edgeScale : t.edgeScaleLight), c.edgeTail.a, pt(dark ? t.edgeBlur : t.edgeBlurLight), (float)edgeShown_.value());
        // Линия под неподвижной шапкой [M] «Обои» s4: 1 px во всю ширину колонки
        if (heroLine_ >= 0)
            d2d->FillRectangle(D2D1::RectF(pt(t.sidebarInset + t.sidebarWidth), heroLine_, width_, heroLine_ + std::max(1.0f, std::round(pt(1)))),
                               brush(c.heroSeparator));
        d2d->PopLayer();
    }
    profAdd(kProfEdge, tp);
    QueryPerformanceCounter(&tp);
    drawToolbar(d2d);
    profAdd(kProfToolbar, tp);
    QueryPerformanceCounter(&tp);
    drawSidebar(d2d);
    profAdd(kProfSidebar, tp);
    drawRim(d2d);
}

ID2D1Geometry* AppWindow::windowShape() {
    const float r = pt(T().windowRadius), n = env_.cfg->theme().cornerExponent;
    ShapeCache& c = shapes_;
    if (!c.window || c.w != width_ || c.h != height_ || c.radius != r || c.exponent != n) {
        c.window = makeContinuousRect(env_.dev->d2dFactory.Get(), D2D1::RectF(0, 0, width_, height_), r, n);
        c.rim.Reset();
        c.w = width_;
        c.h = height_;
        c.radius = r;
        c.exponent = n;
    }
    return c.window.Get();
}

ID2D1Geometry* AppWindow::rimShape() {
    windowShape(); // размер и числа — те же
    ShapeCache& c = shapes_;
    const float in = pt(0.5f);
    if (!c.rim || c.inset != in) {
        c.rim = makeContinuousRect(env_.dev->d2dFactory.Get(), D2D1::RectF(in, in, width_ - in, height_ - in), c.radius - in, c.exponent);
        c.inset = in;
    }
    return c.rim.Get();
}

void AppWindow::drawRim(ID2D1DeviceContext* d2d, const std::vector<RectF>&) {
    const auto& t = T();
    const PrefsColors& c = C();
    // Кромка окна: светлая линия 1 px внутри (в тёмном — заметная, в светлом — едва). [M] несжатые снимки: по верху она
    // ярче (тёмное: 104 по верху, 86–89 по бокам и низу на фоне 45) — к концу верхних углов сходит к боковой
    if (ID2D1Geometry* rim = rimShape()) {
        // [M] c-00.23.18, 24.38: у окна не в фокусе кромка тусклее — по верху 103 вместо 107, по бокам +37 вместо +44
        const float dim = active_ ? 1.0f : t.windowRimInactive;
        Color top = c.windowRimTop, side = c.windowRimColor.r > 0.5f ? c.windowRimColor : c.windowRimTop;
        top.a *= dim;
        side.a *= dim;
        const D2D1_GRADIENT_STOP st[3] = {{0.0f, toD2D(top)},
                                          {std::min(0.5f, pt(t.windowRadius) / std::max(1.0f, height_)), toD2D(side)},
                                          {1.0f, toD2D(side)}};
        ComPtr<ID2D1GradientStopCollection> coll;
        ComPtr<ID2D1LinearGradientBrush> gb;
        if (SUCCEEDED(d2d->CreateGradientStopCollection(st, 3, &coll)) &&
            SUCCEEDED(d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(0, height_)),
                                                     coll.Get(), &gb)))
            d2d->DrawGeometry(rim, gb.Get(), std::max(1.0f, pt(t.windowRim)));
        else
            d2d->DrawGeometry(rim, brush(side), std::max(1.0f, pt(t.windowRim)));
    }
}

void AppWindow::drawSidebar(ID2D1DeviceContext* d2d) {
    const auto& t = T();
    const PrefsColors& c = C();
    const RectF sb{pt(t.sidebarInset), pt(t.sidebarInset), pt(t.sidebarWidth), height_ - pt(t.sidebarInset) * 2};
    // Список разделов (слой) — уезжает под поиск и светофор с размытием и растворением
    {
        auto clip = makeContinuousRect(env_.dev->d2dFactory.Get(), toD2D(sb), pt(t.sidebarRadius), env_.cfg->theme().cornerExponent);
        // [M] s8 (кадр 26520): под полем поиска прокрученного списка не видно вовсе — поле такое же, как без прокрутки,
        // а резкие строки начинаются сразу под ним. Список не рисуется в капсуле поиска, размытие кончается по её низу
        const RectF sr{sb.x + pt(t.searchInset), sb.y + pt(t.searchTop), sb.w - pt(t.searchInset) * 2, pt(t.searchHeight)};
        ComPtr<ID2D1RoundedRectangleGeometry> field;
        env_.dev->d2dFactory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(toD2D(sr), sr.h / 2, sr.h / 2), &field);
        ComPtr<ID2D1PathGeometry> listClip;
        if (spec_.searchInSidebar && clip && field && SUCCEEDED(env_.dev->d2dFactory->CreatePathGeometry(&listClip))) {
            ComPtr<ID2D1GeometrySink> sink;
            if (SUCCEEDED(listClip->Open(&sink))) {
                clip->CombineWithGeometry(field.Get(), D2D1_COMBINE_MODE_EXCLUDE, nullptr, sink.Get());
                sink->Close();
            }
        }
        ComPtr<ID2D1Layer> layer;
        d2d->CreateLayer(&layer);
        d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), listClip ? (ID2D1Geometry*)listClip.Get() : clip.Get()), layer.Get());
        // [M] s8 26520/26550/27300 (список прокручен): над полем поиска от строк остаётся лишь размытый «призрак» (+9 к фону
        // там, где у нас без поправки было +19), под полем строки резкие и срезаны его краем. Растворяется сам список — под
        // ним настоящее стекло панели, без подмешанного цвета (над другими обоями заданный цвет давал полосу)
        // Переход — целиком под полем (его середина), чтобы над полем не было резкой полоски строк
        // Поиска в боковой панели нет (он на панели инструментов) — список растворяется под светофором
        const float fadeCenter = spec_.searchInSidebar ? pt(t.searchTop + t.searchHeight / 2) : pt(toolbarTheme().sideFadeNoSearch);
        drawEdgeFade(d2d, sideLayer_.Get(), sb, fadeCenter, pt(1), c.sideEdgeTail.a, pt(t.sideEdgeBlur), (float)sideEdge_.value());
        d2d->PopLayer();
    }
    // Кромка панели — светлая линия 1 px; у окна не в фокусе её нет [M] c-00.24.38/24.59 (панель — ровная серая). В тёмном
    // её рисует само стекло панели — «плюсом» из своего цвета (glass.prefsSidebar.dark: rimPlus), здесь — только светлое
    if (auto rim = !active_ || c.sidebarRim.a <= 0 ? nullptr : makeContinuousRect(env_.dev->d2dFactory.Get(),
                                      D2D1::RectF(sb.x + pt(0.5f), sb.y + pt(0.5f), sb.right() - pt(0.5f), sb.bottom() - pt(0.5f)),
                                      pt(t.sidebarRadius) - pt(0.5f), env_.cfg->theme().cornerExponent))
        d2d->DrawGeometry(rim.Get(), brush(c.sidebarRim), std::max(1.0f, pt(1)));

    // Светофор: серый, пока окно не в фокусе; × − + — при наведении на любую из кнопок
    const auto& S = env_.cfg->theme().settings;
    const Color lights[3] = {S.trafficRed, S.trafficYellow, S.trafficGreen};
    const Color rims[3] = {S.trafficRedRim, S.trafficYellowRim, S.trafficGreenRim};
    const float d = pt(t.trafficSize);
    const bool sheet = !sheets_.empty();
    for (int i = 0; i < 3; ++i) {
        const float cx = sb.x + pt(t.trafficX) + i * pt(t.trafficPitch), cy = sb.y + pt(t.trafficY);
        // [M] s8: с открытым листом закрыть окно нельзя — красная серая, жёлтая и зелёная работают
        const bool lit = (active_ || trafficHover_) && !(sheet && i == 0);
        Color col = lit ? lights[i] : c.trafficInactive, rim = lit ? rims[i] : c.trafficInactiveRim;
        if (pressTraffic_ == i) col = mixC(col, Color{0, 0, 0, 1}, 0.2f), rim = mixC(rim, Color{0, 0, 0, 1}, 0.2f);
        // [M] снимки Mac: кромка 1 px по самому краю — насыщеннее середины; у серой (окно не в фокусе) — полупрозрачная, как
        // и середина: обе рисуются в слое с прозрачностью кромки, чтобы кромка не ложилась поверх середины дважды
        const float rw = std::max(1.0f, pt(1.0f));
        const float la = std::max(col.a, rim.a);
        ComPtr<ID2D1Layer> layer;
        const bool useLayer = la < 0.999f && SUCCEEDED(d2d->CreateLayer(&layer));
        if (useLayer) d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE,
                                                           D2D1::IdentityMatrix(), la), layer.Get());
        const float ka = useLayer ? 1.0f / la : 1.0f;
        // [M] несжатые снимки (попиксельно): крайний ряд пикселей кнопки — сплошная кромка (у красной зелёный канал 0, а
        // не смесь с серединой, как у штриха поверх неё): круг цвета кромки, поверх — середина на rw меньше, замещением
        // (у полупрозрачной серой середина не ложится на кромку, а сменяет её; край между ними сглажен без шва)
        d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), d / 2, d / 2), brush(Color{rim.r, rim.g, rim.b, std::min(1.0f, rim.a * ka)}));
        d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_COPY);
        d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), d / 2 - rw, d / 2 - rw), brush(Color{col.r, col.g, col.b, std::min(1.0f, col.a * ka)}));
        d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
        if (useLayer) d2d->PopLayer();
        if (!trafficHover_ || (sheet && i == 0)) continue;
        ID2D1SolidColorBrush* g = brush(Color{0, 0, 0, 0.55f});
        const float k = d * 0.21f, sw = std::max(1.0f, pt(1.1f));
        if (i == 0) {
            d2d->DrawLine(D2D1::Point2F(cx - k, cy - k), D2D1::Point2F(cx + k, cy + k), g, sw);
            d2d->DrawLine(D2D1::Point2F(cx - k, cy + k), D2D1::Point2F(cx + k, cy - k), g, sw);
        } else if (i == 1) {
            d2d->DrawLine(D2D1::Point2F(cx - k * 1.25f, cy), D2D1::Point2F(cx + k * 1.25f, cy), g, sw);
        } else {
            // «Развернуть» — два треугольника в углы (Tahoe: Заполнить экран)
            const float q = d * 0.25f, s = d * 0.33f;
            ComPtr<ID2D1PathGeometry> geo;
            env_.dev->d2dFactory->CreatePathGeometry(&geo);
            ComPtr<ID2D1GeometrySink> sink;
            if (geo && SUCCEEDED(geo->Open(&sink))) {
                const D2D1_POINT_2F tl[3] = {{cx - q, cy - q}, {cx - q + s, cy - q}, {cx - q, cy - q + s}};
                const D2D1_POINT_2F br[3] = {{cx + q, cy + q}, {cx + q - s, cy + q}, {cx + q, cy + q - s}};
                for (const D2D1_POINT_2F* tr : std::initializer_list<const D2D1_POINT_2F*>{tl, br}) {
                    sink->BeginFigure(tr[0], D2D1_FIGURE_BEGIN_FILLED);
                    sink->AddLines(tr + 1, 2);
                    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
                }
                sink->Close();
                d2d->FillGeometry(geo.Get(), g);
            }
        }
    }

    // Полоса прокрутки списка
    if (!spec_.searchInSidebar) {
        if (sideContentH_ > sb.h + 1) drawScrollbar(d2d, sideScrollTrack(), sideScroll_.value(), sideScroll_.max(), sb.h, sideBar_);
        return; // поиск — на панели инструментов (drawToolbarSearch)
    }
    // Поиск: капсула на стекле, лупа, подсказка или текст, курсор ввода; в фокусе — кольцо цвета акцента
    const RectF sr{sb.x + pt(t.searchInset), sb.y + pt(t.searchTop), sb.w - pt(t.searchInset) * 2, pt(t.searchHeight)};
    const float sf = 1.0f - c.sidebarSheetFade.a * sheetShown();
    fillRound(d2d, sr, sr.h / 2, withA(c.searchFill, sf));
    if (searchFocused_ && active_) {
        const float e = pt(t.searchFocusRing) * 0.5f;
        const RectF fr{sr.x - e, sr.y - e, sr.w + e * 2, sr.h + e * 2};
        d2d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(fr), fr.h / 2, fr.h / 2), brush(c.focusRing), pt(t.searchFocusRing));
    }
    design().drawSymbol(d2d, "magnifyingglass", D2D1::Point2F(sr.x + pt(t.searchIconX), sr.cy() + pt(t.searchIconDy)), pt(t.searchIcon), brush(c.searchText, sf),
                        DWRITE_FONT_WEIGHT_MEDIUM);
    const Font body = font(t.itemTextSize);
    const float tx = sr.x + pt(t.searchTextX), tr = sr.right() - pt(24);
    if (searchEdit_.empty()) design().drawText(d2d, body, L"Поиск", D2D1::RectF(tx, sr.y, tr, sr.bottom()), brush(c.searchText, sf));
    {
        // Набранное: курсор где угодно, выделение, длинный запрос прокручивается за курсором (ui/TextEdit.h)
        const Palette& pal = env_.cfg->palette();
        TextEdit::Style st;
        st.text = toD2D(c.label);
        st.selection = toD2D(active_ ? pal.textSelection : pal.textSelectionInactive);
        Color caret = c.focusRing;
        caret.a = std::min(1.0f, caret.a * 2);
        st.caret = toD2D(caret);
        st.caretWidth = std::max(1.0f, pt(1.5f));
        st.caretTop = sr.cy() - pt(15) / 2;
        st.caretBottom = sr.cy() + pt(15) / 2;
        st.emptyCaretDx = st.caretWidth * 0.5f;
        st.endPad = pt(2);
        st.focused = searchFocused_;
        st.caretOn = active_ && blink_.on();
        searchEdit_.draw(d2d, brush(c.label), body, RectF{tx, sr.y, tr - tx, sr.h}, st);
    }
    if (!query_.empty())
        design().drawSymbol(d2d, "xmark.circle.fill", D2D1::Point2F(sr.right() - pt(13), sr.cy()), pt(13), brush(c.searchText));

    // Полоса прокрутки списка
    if (sideContentH_ > sb.h + 1) drawScrollbar(d2d, sideScrollTrack(), sideScroll_.value(), sideScroll_.max(), sb.h, sideBar_);
}

RectF AppWindow::navRect() const {
    const auto& t = T();
    // [M] в 8 от правого края плавающей боковой панели и 8 от верха окна
    return RectF{pt(t.sidebarInset + t.sidebarWidth + t.navX), pt(t.navY), pt(t.navWidth), pt(t.navHeight)};
}

void AppWindow::drawGlassCapsule(ID2D1DeviceContext* d2d, RectF nav) {
    const auto& t = T();
    const PrefsColors& c = C();
    // Капсула «‹ ›» — кнопка-стекло панели инструментов. Тень [M] несжатые снимки: широкая и едва заметная, от
    // прямоугольника меньше капсулы на spread, сдвинутого вниз; спадает как A·(1 − d/R)². Рисуется вложенными кольцами
    // ровно по одному уровню яркости фона (тоньше — округлится в ноль): граница кольца — где тень набирает пол-уровня.
    // Окно не в фокусе [M] c-00.24.38/24.59: капсула плоская — без тени и кромки. Группы элементов справа и поле поиска
    // на панели инструментов — такие же капсулы
    if (active_) {
        const float R = pt(t.navShadowRadius), A = env_.cfg->isDark() ? t.navShadowOpacityDark : t.navShadowOpacity;
        const float spread = pt(t.navShadowSpread);
        const Color& bg = windowColor_;
        const float level = 1.0f / (255.0f * std::max(0.05f, bg.r * 0.2126f + bg.g * 0.7152f + bg.b * 0.0722f));
        const int rings = std::max(1, (int)std::lround(A / level));
        const float a = A / rings;
        for (int j = 1; j <= rings; ++j) {
            const float g = R * (1.0f - std::sqrt((j - 0.5f) * a / A)) - spread;
            const RectF s{nav.x - g, nav.y - g + pt(t.navShadowOffsetY), nav.w + g * 2, nav.h + g * 2};
            if (s.w > 0 && s.h > 0) fillRound(d2d, s, s.h / 2, Color{0, 0, 0, a});
        }
    }
    fillRound(d2d, nav, nav.h / 2, active_ ? c.navFill : c.navFillInactive);
    if (active_ && c.navRim.a > 0.001f) {
        // Кромка 1 px внутри капсулы (в тёмном оформлении [M] s7 — светлая)
        const float in = std::max(1.0f, pt(0.5f)) * 0.5f;
        const RectF rr{nav.x + in, nav.y + in, nav.w - in * 2, nav.h - in * 2};
        d2d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(rr), rr.h / 2, rr.h / 2), brush(c.navRim), in * 2);
    }
}

void AppWindow::drawToolbar(ID2D1DeviceContext* d2d) {
    const auto& t = T();
    const PrefsColors& c = C();
    const RectF nav = navRect();
    drawGlassCapsule(d2d, nav);
    const RectF b{nav.x, nav.y, nav.w / 2, nav.h}, f{nav.cx(), nav.y, nav.w / 2, nav.h};
    for (int dir : {-1, 1}) {
        const RectF& r = dir < 0 ? b : f;
        const bool can = dir < 0 ? canGoBack() : canGoForward();
        // Центры стрелок [M] s3: «‹» в 18.25 от левого края капсулы, «›» в 54.25 (не зеркально — у Apple так)
        const D2D1_POINT_2F at = D2D1::Point2F(nav.x + pt(dir < 0 ? t.navBackX : t.navForwardX), r.cy());
        if (can && (pressNav_ == dir || hoverNav_ == dir)) {
            const float dd = std::min(r.w, r.h) - pt(6);
            d2d->FillEllipse(D2D1::Ellipse(at, dd / 2, dd / 2), brush(pressNav_ == dir ? c.navPress : c.navHover));
        }
        design().drawSymbol(d2d, dir < 0 ? "chevron.left" : "chevron.right", at, pt(t.navChevron),
                            brush(active_ ? (can ? c.navChevron : c.navChevronOff) : (can ? c.navChevronInactive : c.navChevronOffInactive)),
                            DWRITE_FONT_WEIGHT_MEDIUM);
    }
    // Разделитель [M] s3: 1 px, в 8 от верха и низа капсулы
    d2d->FillRectangle(D2D1::RectF(nav.cx() - pt(0.5f), nav.y + pt(t.navSeparatorInset), nav.cx() + pt(0.5f),
                                   nav.bottom() - pt(t.navSeparatorInset)),
                       brush(c.navSeparator));
    drawToolbarContent(d2d, nav); // заголовок страницы и прочее — у наследника
    // Элементы справа и поле поиска (если оно здесь, а не в боковой панели)
    if (!toolGroups_.empty()) drawTools(d2d);
    if (!spec_.searchInSidebar) drawToolbarSearch(d2d);
}

// ───────────────────────────── элементы панели инструментов ─────────────────────────────

void AppWindow::setToolbar(std::vector<ToolGroup> groups) {
    toolGroups_ = std::move(groups);
    hoverTool_ = pressTool_ = ToolRef{};
    invalidate();
}

void AppWindow::setToolSelected(const std::string& id, int index) {
    for (auto& g : toolGroups_)
        for (auto& it : g.items)
            if (it.id == id && it.selected != index) {
                it.selected = index;
                invalidate(); // «таблетка» доедет пружиной (animTo в drawTools)
            }
}

float AppWindow::toolItemWidth(const ToolItem& it) const {
    const FrameTheme& f = toolbarTheme();
    switch (it.kind) {
    case ToolItem::Kind::Segmented: return pt(f.toolPitch) * (float)std::max<size_t>(1, it.symbols.size());
    case ToolItem::Kind::Popup: return pt(f.toolPopupWidth);
    default: return pt(f.toolPitch);
    }
}

RectF AppWindow::searchRect() const {
    const auto& t = T();
    if (spec_.searchInSidebar)
        return RectF{pt(t.sidebarInset + t.searchInset), pt(t.sidebarInset + t.searchTop), pt(t.sidebarWidth - t.searchInset * 2), pt(t.searchHeight)};
    // Справа на панели инструментов, по высоте — как «‹ ›»; ширина — от круглой кнопки до поля (searchOpen_)
    const FrameTheme& f = toolbarTheme();
    const float k = (float)searchOpen_.value();
    const float w = pt(f.searchCollapsed) + (pt(f.searchExpanded) - pt(f.searchCollapsed)) * k;
    const float h = pt(f.toolGroupHeight), cy = navRect().cy();
    return RectF{width_ - pt(f.toolbarRight) - w, cy - h / 2, w, h};
}

std::vector<AppWindow::LaidTool> AppWindow::layoutTools() const {
    const FrameTheme& f = toolbarTheme();
    std::vector<LaidTool> out(toolGroups_.size());
    // Справа налево: поле поиска (если оно здесь), потом группы через toolGroupGap; по высоте — по середине «‹ ›»
    float right = width_ - pt(f.toolbarRight);
    if (!spec_.searchInSidebar) right = searchRect().x - pt(f.toolGroupGap);
    const float h = pt(f.toolGroupHeight), cy = navRect().cy(), pad = pt(f.toolGroupPad);
    for (int gi = (int)toolGroups_.size() - 1; gi >= 0; --gi) {
        const ToolGroup& g = toolGroups_[gi];
        float w = pad * 2;
        for (const ToolItem& it : g.items) w += toolItemWidth(it);
        LaidTool& lt = out[gi];
        lt.group = RectF{right - w, cy - h / 2, w, h};
        float x = lt.group.x + pad;
        for (const ToolItem& it : g.items) {
            const float iw = toolItemWidth(it);
            lt.items.push_back(RectF{x, lt.group.y, iw, h});
            x += iw;
        }
        right = lt.group.x - pt(f.toolGroupGap);
    }
    return out;
}

AppWindow::ToolRef AppWindow::toolAt(float x, float y) const {
    if (toolGroups_.empty()) return {};
    const auto laid = layoutTools();
    const float pitch = pt(toolbarTheme().toolPitch);
    for (size_t gi = 0; gi < laid.size(); ++gi) {
        if (!laid[gi].group.contains(x, y)) continue;
        for (size_t ii = 0; ii < laid[gi].items.size(); ++ii) {
            const RectF& r = laid[gi].items[ii];
            if (x < r.x || x >= r.right()) continue;
            const ToolItem& it = toolGroups_[gi].items[ii];
            const int seg = it.kind == ToolItem::Kind::Segmented
                                ? std::clamp((int)((x - r.x) / pitch), 0, std::max(0, (int)it.symbols.size() - 1))
                                : 0;
            return ToolRef{(int)gi, (int)ii, seg};
        }
        return {};
    }
    return {};
}

bool AppWindow::testToolRect(const std::string& id, int segment, RectF& out) const {
    const auto laid = layoutTools();
    for (size_t gi = 0; gi < toolGroups_.size(); ++gi)
        for (size_t ii = 0; ii < toolGroups_[gi].items.size(); ++ii) {
            if (toolGroups_[gi].items[ii].id != id) continue;
            RectF r = laid[gi].items[ii];
            if (toolGroups_[gi].items[ii].kind == ToolItem::Kind::Segmented) {
                const float pitch = pt(toolbarTheme().toolPitch);
                r = RectF{r.x + pitch * (float)segment, r.y, pitch, r.h};
            }
            out = RectF{r.x / scale_, r.y / scale_, r.w / scale_, r.h / scale_};
            return true;
        }
    return false;
}

void AppWindow::drawTools(ID2D1DeviceContext* d2d) {
    const FrameTheme& f = toolbarTheme();
    const FrameColors& fc = toolbarColors();
    const PrefsColors& c = C();
    const ToolMotion& mo = toolMotion();
    const auto laid = layoutTools();
    const float pitch = pt(f.toolPitch), hw = pt(f.toolHighlightWidth), hh = pt(f.toolHighlightHeight);
    for (size_t gi = 0; gi < toolGroups_.size(); ++gi) {
        drawGlassCapsule(d2d, laid[gi].group);
        for (size_t ii = 0; ii < toolGroups_[gi].items.size(); ++ii) {
            const ToolItem& it = toolGroups_[gi].items[ii];
            const RectF& r = laid[gi].items[ii];
            const std::string key = "tool:" + it.id;
            const Color icon = active_ ? (it.enabled ? c.navChevron : c.navChevronOff) : (it.enabled ? c.navChevronInactive : c.navChevronOffInactive);
            const int segs = it.kind == ToolItem::Kind::Segmented ? std::max(1, (int)it.symbols.size()) : 1;
            // Выбранный сегмент — «таблетка», которая едет к новому пружиной (как плашка сегментов настроек)
            if (it.kind == ToolItem::Kind::Segmented) {
                const float pos = animTo(key + "#pos", (double)std::clamp(it.selected, 0, segs - 1), mo.toolSegment);
                const RectF pill{r.x + pitch * pos + (pitch - hw) / 2, r.cy() - hh / 2, hw, hh};
                fillRound(d2d, pill, hh / 2, active_ ? fc.toolSelected : fc.toolSelectedInactive);
            }
            for (int sgi = 0; sgi < segs; ++sgi) {
                const ToolRef me{(int)gi, (int)ii, sgi};
                const std::string sk = key + ":" + std::to_string(sgi);
                // Подсветка под курсором и нажатие — пружинами; у выключенного — нет
                const bool hot = it.enabled && hoverTool_ == me && (!pressTool_.valid() || pressTool_ == me);
                const bool down = it.enabled && pressTool_ == me && hoverTool_ == me;
                const float hk = animTo(sk + "#h", hot ? 1 : 0, mo.toolHover), pk = animTo(sk + "#p", down ? 1 : 0, mo.toolPress);
                const RectF cell = it.kind == ToolItem::Kind::Segmented ? RectF{r.x + pitch * (float)sgi, r.y, pitch, r.h} : r;
                const float w = it.kind == ToolItem::Kind::Popup ? cell.w - (pitch - hw) : hw;
                const RectF hl{cell.cx() - w / 2, cell.cy() - hh / 2, w, hh};
                if (hk > 0.002f) fillRound(d2d, hl, hh / 2, withA(c.navHover, hk));
                if (pk > 0.002f) fillRound(d2d, hl, hh / 2, withA(c.navPress, pk));
                const std::string& sym = it.symbols.empty() ? std::string() : it.symbols[std::min<size_t>(sgi, it.symbols.size() - 1)];
                if (it.kind == ToolItem::Kind::Popup) {
                    if (!sym.empty())
                        design().drawSymbol(d2d, sym, D2D1::Point2F(cell.x + pt(f.toolPopupIconX), cell.cy()), pt(f.toolIcon), brush(icon),
                                            DWRITE_FONT_WEIGHT_MEDIUM);
                    design().drawSymbol(d2d, "chevron.down", D2D1::Point2F(cell.x + pt(f.toolPopupChevronX), cell.cy()), pt(f.toolPopupChevron),
                                        brush(icon), DWRITE_FONT_WEIGHT_SEMI_BOLD);
                } else if (!sym.empty()) {
                    design().drawSymbol(d2d, sym, D2D1::Point2F(cell.cx(), cell.cy()), pt(f.toolIcon), brush(icon), DWRITE_FONT_WEIGHT_MEDIUM);
                }
            }
        }
    }
}

void AppWindow::drawToolbarSearch(ID2D1DeviceContext* d2d) {
    // Поле поиска справа на панели инструментов [A Finder Tahoe]: свёрнутое — круглая кнопка-стекло с лупой; нажатие (⌘F,
    // печать) раскрывает его в поле 220 с лупой слева, подсказкой и курсором; пустое и без фокуса — сворачивается
    const auto& t = T();
    const FrameTheme& f = toolbarTheme();
    const PrefsColors& c = C();
    const RectF sr = searchRect();
    const float k = std::clamp((float)searchOpen_.value(), 0.0f, 1.0f);
    drawGlassCapsule(d2d, sr);
    if (searchFocused_ && active_ && k > 0.5f) {
        const float e = pt(t.searchFocusRing) * 0.5f;
        const RectF fr{sr.x - e, sr.y - e, sr.w + e * 2, sr.h + e * 2};
        d2d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(fr), fr.h / 2, fr.h / 2), brush(c.focusRing), pt(t.searchFocusRing));
    }
    // Лупа: у кнопки — по середине и цветом значков панели, у поля — слева и цветом подсказки
    const float ix = sr.cx() + (sr.x + pt(t.searchIconX) - sr.cx()) * k;
    const Color iconOn = active_ ? c.navChevron : c.navChevronInactive;
    const Color ic{iconOn.r + (c.searchText.r - iconOn.r) * k, iconOn.g + (c.searchText.g - iconOn.g) * k, iconOn.b + (c.searchText.b - iconOn.b) * k,
                   iconOn.a + (c.searchText.a - iconOn.a) * k};
    design().drawSymbol(d2d, "magnifyingglass", D2D1::Point2F(ix, sr.cy() + pt(t.searchIconDy) * k), pt(f.toolIcon) + (pt(t.searchIcon) - pt(f.toolIcon)) * k,
                        brush(ic), DWRITE_FONT_WEIGHT_MEDIUM);
    if (k < 0.02f) return;
    d2d->PushAxisAlignedClip(toD2D(sr), D2D1_ANTIALIAS_MODE_ALIASED);
    const Font body = font(t.itemTextSize);
    const float tx = sr.x + pt(t.searchTextX), tr = sr.right() - pt(24);
    if (searchEdit_.empty()) design().drawText(d2d, body, L"Поиск", D2D1::RectF(tx, sr.y, std::max(tx, tr), sr.bottom()), brush(c.searchText, k));
    {
        const Palette& pal = env_.cfg->palette();
        TextEdit::Style st;
        st.text = toD2D(withA(c.label, k));
        st.selection = toD2D(active_ ? pal.textSelection : pal.textSelectionInactive);
        Color caret = c.focusRing;
        caret.a = std::min(1.0f, caret.a * 2);
        st.caret = toD2D(caret);
        st.caretWidth = std::max(1.0f, pt(1.5f));
        st.caretTop = sr.cy() - pt(15) / 2;
        st.caretBottom = sr.cy() + pt(15) / 2;
        st.emptyCaretDx = st.caretWidth * 0.5f;
        st.endPad = pt(2);
        st.focused = searchFocused_;
        st.caretOn = active_ && blink_.on() && k > 0.9f;
        searchEdit_.draw(d2d, brush(c.label, k), body, RectF{tx, sr.y, std::max(1.0f, tr - tx), sr.h}, st);
    }
    if (!query_.empty())
        design().drawSymbol(d2d, "xmark.circle.fill", D2D1::Point2F(sr.right() - pt(13), sr.cy()), pt(13), brush(c.searchText, k));
    d2d->PopAxisAlignedClip();
}

bool AppWindow::overlayScrollbars() const {
    // «Автоматически» у Mac — по устройству: с мышью полосы видны всегда, с одним трекпадом — при прокручивании.
    // На ПК мышь есть почти всегда — как «Всегда»; без мыши (планшет) — как «При прокручивании»
    const std::string m = env_.cfg->user("theme.prefs.scrollbars").str("auto");
    return m == "scrolling" || (m == "auto" && !GetSystemMetrics(SM_MOUSEPRESENT));
}

RectF AppWindow::sideScrollTrack() const {
    const auto& t = T();
    const RectF sb{pt(t.sidebarInset), pt(t.sidebarInset), pt(t.sidebarWidth), height_ - pt(t.sidebarInset) * 2};
    return RectF{sb.right() - pt(t.scrollbarInset + t.scrollbarWidth), sb.y + pt(t.sidebarScrollbarTop), pt(t.scrollbarWidth),
                 sb.h - pt(t.sidebarScrollbarTop + t.sidebarScrollbarBottom)};
}

RectF AppWindow::contentScrollTrack() const {
    const auto& t = T();
    const float top = heroLine_ >= 0 ? heroLine_ + pt(t.heroScrollbarGap) : pt(t.toolbarHeight + 8);
    return RectF{width_ - pt(t.scrollbarInset + t.scrollbarWidth), top, pt(t.scrollbarWidth), height_ - top - pt(t.scrollbarInset + 4)};
}

bool AppWindow::updateScrollbarHover() {
    const auto& t = T();
    auto over = [&](RectF r, bool can) {
        return can && mouseX_ >= r.x - pt(2) && mouseX_ < r.right() + pt(t.scrollbarInset) && mouseY_ >= r.y && mouseY_ < r.bottom();
    };
    const bool s = over(sideScrollTrack(), sideScroll_.max() > 0) && sheets_.empty();
    const bool c = over(contentScrollTrack(), scroll_.max() > 0) && sheets_.empty();
    const bool changed = s != sideBar_.hover || c != contentBar_.hover;
    sideBar_.hover = s;
    contentBar_.hover = c;
    return changed;
}

namespace {

// Шаг пружины в такте окна: true — значение сменилось, и в том шаге, где пружина встала на место (Spring::step тогда даёт
// false). [M] Без этого последний кадр анимации не рисовался: на экране оставался кадр за шаг до покоя — до eps от цели
// (подсветка кнопки панели инструментов, ползунок полосы прокрутки — 1 из 255 в отдельных пикселях; самопроверка слоёв
// при масштабе 1.25 и 1.5 — ревью 03.12.2026)
bool stepShown(Spring& s, double dt) {
    const double v = s.value();
    return s.step(dt) || s.value() != v;
}

} // namespace

bool AppWindow::stepScrollbar(ScrollbarState& st, float value, bool can, bool dragging, double dt) {
    if (!overlayScrollbars()) {
        // Всегда видна и во всю ширину — без анимаций
        if (st.shown.target() != 1 || !st.shown.resting()) st.shown.snap(1);
        if (st.wide.target() != 1 || !st.wide.resting()) st.wide.snap(1);
        st.lastValue = value;
        return false;
    }
    const auto& mo = frameMotion();
    if (st.lastValue >= 0 && std::abs(value - st.lastValue) > 0.5f) st.lastActive = clock_;
    st.lastValue = value;
    if (st.hover || dragging) st.lastActive = clock_;
    const double left = mo.scrollbarHideDelay - (clock_ - st.lastActive);
    const bool want = can && left > 0;
    const bool wide = st.hover || dragging;
    if (st.shown.target() != (want ? 1 : 0)) st.shown.setTarget(want ? 1 : 0, want ? mo.scrollbarShow : mo.scrollbarHide);
    if (st.wide.target() != (wide ? 1 : 0)) st.wide.setTarget(wide ? 1 : 0, mo.scrollbarShow);
    bool anim = stepShown(st.shown, dt);
    anim |= stepShown(st.wide, dt);
    // Пора гаснуть — будильник, а не кадры вхолостую
    if (want && hwnd_) SetTimer(hwnd_, kScrollbarTimer, (UINT)std::ceil(left * 1000.0) + 15, nullptr);
    return anim;
}

void AppWindow::drawScrollbar(ID2D1DeviceContext* d2d, RectF track, float scroll, float maxScroll, float view, const ScrollbarState& st) {
    if (maxScroll <= 0.5f || track.h <= 0) return;
    const auto& t = T();
    const PrefsColors& c = C();
    const float shown = (float)clamp01(st.shown.value()), wide = (float)clamp01(st.wide.value());
    if (shown < 0.005f) return;
    // Ширина: тонкий ползунок ↔ во всю дорожку; дорожка видна, пока полоса широкая [M]
    const float kw = std::min(track.w, pt(t.scrollbarThin) + (track.w - pt(t.scrollbarThin)) * wide);
    const float x = track.cx() - kw / 2;
    if (wide > 0.005f) fillRound(d2d, RectF{x, track.y, kw, track.h}, kw / 2, withA(c.scrollTrack, wide * shown));
    const float total = maxScroll + view;
    const float kh = std::max(pt(t.scrollbarMinKnob), track.h * view / total);
    const float ky = track.y + (track.h - kh) * std::clamp(scroll / maxScroll, 0.0f, 1.0f);
    fillRound(d2d, RectF{x, ky, kw, kh}, kw / 2, withA(c.scrollKnob, shown));
}

bool AppWindow::pressScrollTrack(bool side, float x, float y) {
    const auto& t = T();
    const RectF track = side ? sideScrollTrack() : contentScrollTrack();
    SmoothScroll& s = side ? sideScroll_ : scroll_;
    if (s.max() <= 0 || x < track.x - pt(2) || x >= track.right() + pt(t.scrollbarInset) || y < track.y || y >= track.bottom()) return false;
    const float view = side ? height_ - pt(t.sidebarInset) * 2 : height_;
    const float total = s.max() + view;
    const float kh = std::max(pt(t.scrollbarMinKnob), track.h * view / total);
    const float ky = track.y + (track.h - kh) * std::clamp(s.value() / s.max(), 0.0f, 1.0f);
    if (y < ky || y >= ky + kh) {
        // Мимо ползунка: «Пролистывание страниц» — на страницу (видимая высота без двух строк) к месту нажатия,
        // «Переход к месту нажатия» — центр ползунка под курсор. Alt меняет одно на другое (у Mac — Option)
        bool jump = env_.cfg->user("theme.prefs.scrollClick").str("page") == "jump";
        if (GetKeyState(VK_MENU) < 0) jump = !jump;
        if (!jump) {
            const float page = std::max(pt(40), view - pt(env_.cfg->theme().scrollLine) * 2);
            s.scrollBy(y < ky ? -page : page, env_.cfg->motion().scroll);
            return true; // страница — без перетаскивания
        }
        const float k = std::clamp((y - track.y - kh / 2) / std::max(1.0f, track.h - kh), 0.0f, 1.0f);
        s.jumpTo(k * s.max());
    }
    drag_ = side ? Drag::ScrollSide : Drag::ScrollContent;
    GetCursorPos(&dragStart_);
    dragGrab_ = s.target();
    return true;
}

void AppWindow::requestSnapshot(std::wstring path, std::function<void()> done) {
    snapshotPath_ = std::move(path);
    snapshotDone_ = std::move(done);
    invalidate();
}

// ───────────────────────────── листы ─────────────────────────────

void AppWindow::showSheet(Sheet s) {
    auto st = std::make_unique<SheetState>();
    st->sheet = std::move(s);
    st->appear.setEpsilon(0.002);
    // [M] s2: лист и вуаль появляются сразу (response 0), иначе — пружиной
    if (frameMotion().sheetOpen.response <= 0.001) st->appear.snap(1);
    else st->appear.setTarget(1, frameMotion().sheetOpen);
    layoutSheet(*st);
    onSheetShown(st->sheet); // поле ввода листа — сразу в фокусе (у наследника)
    sheets_.push_back(std::move(st));
    searchFocused_ = false;
    updateBlink();
    invalidate();
}

void AppWindow::closeSheet() {
    for (auto it = sheets_.rbegin(); it != sheets_.rend(); ++it)
        if (!(*it)->closing) {
            (*it)->closing = true;
            (*it)->appear.setTarget(0, frameMotion().sheetClose);
            break;
        }
    onSheetClosing(); // поле ввода было в закрытом листе — наследник его отпускает
    if (drag_ == Drag::Text) drag_ = Drag::None;
    updateBlink();
    invalidate();
}

void AppWindow::layoutSheet(SheetState& s) {
    const auto& t = T();
    const float w = pt(s.sheet.width > 0 ? s.sheet.width : (s.sheet.alert ? t.alertWidth : t.sheetWidth));
    const float pad = pt(t.sheetPad);
    float y = pad;
    if (s.sheet.alert) y += pt(t.alertIcon) + pt(12);
    // Заголовок и описание: у листа — крупные; «малые» [M] s8 — 13 и 11 pt по тексту строк групп
    const bool compact = s.sheet.smallHeader && !s.sheet.alert;
    const float hx = compact ? pad + pt(t.rowInset) : pad;
    if (!s.sheet.title.empty()) {
        auto lay = wrapped(font(s.sheet.alert ? t.alertTitleSize : compact ? t.sheetTitleSize : t.sheetTitleLargeSize, DWRITE_FONT_WEIGHT_BOLD),
                           s.sheet.title, w - hx * 2, 0);
        DWRITE_TEXT_METRICS m{};
        if (lay) lay->GetMetrics(&m);
        y += std::ceil(m.height) + pt(compact ? 1.f : 6.f);
    }
    if (!s.sheet.message.empty()) {
        auto lay = wrapped(font(s.sheet.alert ? t.alertTextSize : compact ? t.descSize : t.descSize + 1), s.sheet.message, w - hx * 2,
                           compact ? pt(t.descLine) : 0);
        DWRITE_TEXT_METRICS m{};
        if (lay) lay->GetMetrics(&m);
        y += std::ceil(m.height) + pt(compact ? 10.f : 12.f);
    }
    layoutSheetBody(s, w, pad, y); // строки листа — у наследника
    y += pad;
    // Кнопки: справа (лист) или во всю ширину столбиком (предупреждение)
    s.buttons.clear();
    if (s.sheet.alert) {
        // Предупреждение Tahoe [A]: две кнопки — рядом, поровну (отмена слева, основная справа); одна или три и больше —
        // столбиком во всю ширину
        if (s.sheet.buttons.size() == 2) {
            const float gap = pt(8), bw = (w - pad * 2 - gap) / 2;
            const RectF left{pad, y, bw, pt(t.alertButtonHeight)}, right{pad + bw + gap, y, bw, pt(t.alertButtonHeight)};
            const bool primaryFirst = s.sheet.buttons[0].primary && !s.sheet.buttons[1].primary;
            s.buttons.push_back(primaryFirst ? right : left);
            s.buttons.push_back(primaryFirst ? left : right);
            y += pt(t.alertButtonHeight) + pt(8);
        } else {
            for (size_t i = 0; i < s.sheet.buttons.size(); ++i) {
                s.buttons.push_back(RectF{pad, y, w - pad * 2, pt(t.alertButtonHeight)});
                y += pt(t.alertButtonHeight) + pt(8);
            }
        }
        y += pad - pt(8);
    } else if (!s.sheet.buttons.empty()) {
        // [M] s8: линия, под ней 20, кнопки 24 одной ширины (по самой длинной надписи) через 10 в 19 от правого края, снизу 18
        y = std::round(y) + std::max(1.0f, std::round(pt(1)));
        const float by = y + pt(t.sheetButtonTop);
        float x = w - pt(t.sheetButtonRight);
        float bw = pt(t.sheetButtonMin);
        for (const auto& b : s.sheet.buttons) bw = std::max(bw, pushButtonWidth(b.title));
        for (int i = (int)s.sheet.buttons.size() - 1; i >= 0; --i) {
            s.buttons.insert(s.buttons.begin(), RectF{x - bw, by, bw, pt(t.sheetButtonHeight)});
            x -= bw + pt(t.sheetButtonGap);
        }
        y = by + pt(t.sheetButtonHeight) + pt(t.sheetButtonBottom);
    }
    const float h = std::min(y, height_ - pt(40));
    // [M] s2: лист — по центру окна и по ширине, и по высоте
    s.rect = RectF{std::round((width_ - w) / 2), std::round(std::max(pt(20), (height_ - h) * 0.5f)), w, h};
}

float AppWindow::sheetShown() const {
    float a = 0;
    for (const auto& s : sheets_) a = std::max(a, (float)clamp01(s->appear.value()));
    return a;
}

void AppWindow::drawSheets(ID2D1DeviceContext* d2d) {
    const auto& t = T();
    const PrefsColors& c = C();
    for (size_t si = 0; si < sheets_.size(); ++si) {
        SheetState& s = *sheets_[si];
        const float a = (float)clamp01(s.appear.value());
        if (a <= 0.002f) continue;
        // Окно под листом — под серой вуалью (в тёмном — тёмной) [M] s2
        if (si == 0) {
            // [M] s8: боковая панель под вуаль не попадает — её пункты сами бледнеют (sidebarSheetFade)
            auto clip = makeContinuousRect(env_.dev->d2dFactory.Get(), D2D1::RectF(0, 0, width_, height_), pt(t.windowRadius),
                                           env_.cfg->theme().cornerExponent);
            auto side = makeContinuousRect(env_.dev->d2dFactory.Get(),
                                           D2D1::RectF(pt(t.sidebarInset), pt(t.sidebarInset), pt(t.sidebarInset + t.sidebarWidth), height_ - pt(t.sidebarInset)),
                                           pt(t.sidebarRadius), env_.cfg->theme().cornerExponent);
            ComPtr<ID2D1PathGeometry> veil;
            ComPtr<ID2D1GeometrySink> sink;
            if (clip && s.custom) {
                d2d->FillGeometry(clip.Get(),brush(c.sheetVeil,a));
            } else if (clip && side && SUCCEEDED(env_.dev->d2dFactory->CreatePathGeometry(&veil)) && SUCCEEDED(veil->Open(&sink))) {
                clip->CombineWithGeometry(side.Get(), D2D1_COMBINE_MODE_EXCLUDE, nullptr, sink.Get());
                sink->Close();
                d2d->FillGeometry(veil.Get(), brush(c.sheetVeil, a));
            } else if (clip) {
                d2d->FillGeometry(clip.Get(), brush(c.sheetVeil, a));
            }
        }
        // [M] s2: лист без масштаба — появляется сразу, уходит растворением
        D2D1_MATRIX_3X2_F m = D2D1::Matrix3x2F::Identity();
        d2d->SetTransform(m);
        // Тень [M] s2: размытая, сдвинута вниз — снизу темнее, сверху почти нет
        {
            ComPtr<ID2D1Layer> sl;
            d2d->CreateLayer(&sl);
            d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), a),
                           sl.Get());
            drawSoftShadow(d2d, s.rect, pt(t.sheetRadius), pt(t.sheetShadowRadius), t.sheetShadowOpacity, pt(t.sheetShadowOffsetY));
            d2d->PopLayer();
        }
        fillRound(d2d, s.rect, pt(t.sheetRadius), withA(c.sheetBackground, a));
        // Кромка тёмного листа [M] s8: 1 px чёрная снаружи, 1 px светлая внутри
        {
            const float px = std::max(1.0f, std::round(pt(1)));
            const auto edge = [&](float inset, Color col) {
                if (col.a <= 0.001f) return;
                if (auto g = makeContinuousRect(env_.dev->d2dFactory.Get(),
                                                D2D1::RectF(s.rect.x + inset, s.rect.y + inset, s.rect.right() - inset, s.rect.bottom() - inset),
                                                pt(t.sheetRadius) - inset, env_.cfg->theme().cornerExponent))
                    d2d->DrawGeometry(g.Get(), brush(col, a), px);
            };
            edge(-px * 0.5f, c.sheetRimOuter);
            edge(px * 0.5f, c.sheetRimInner);
        }
        D2D1_MATRIX_3X2_F inner = D2D1::Matrix3x2F::Translation(s.rect.x, s.rect.y) * m;
        d2d->SetTransform(inner);
        const float w = s.rect.w, pad = pt(t.sheetPad);
        float y = pad;
        if (s.sheet.alert) {
            const float is = pt(t.alertIcon);
            if (!s.sheet.icon.empty()) drawIcon(d2d, s.sheet.icon, RectF{(w - is) / 2, y, is, is}, a);
            y += is + pt(12);
        }
        const bool compact = s.sheet.smallHeader && !s.sheet.alert;
        const float hx = compact ? pad + pt(t.rowInset) : pad;
        if (!s.sheet.title.empty()) {
            auto lay = wrapped(font(s.sheet.alert ? t.alertTitleSize : compact ? t.sheetTitleSize : t.sheetTitleLargeSize, DWRITE_FONT_WEIGHT_BOLD),
                               s.sheet.title, w - hx * 2, 0);
            if (lay) {
                if (s.sheet.alert) lay->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                DWRITE_TEXT_METRICS mt{};
                lay->GetMetrics(&mt);
                d2d->DrawTextLayout(D2D1::Point2F(hx, y), lay.Get(), brush(c.label, a));
                y += std::ceil(mt.height) + pt(compact ? 1.f : 6.f);
            }
        }
        if (!s.sheet.message.empty()) {
            auto lay = wrapped(font(s.sheet.alert ? t.alertTextSize : compact ? t.descSize : t.descSize + 1), s.sheet.message, w - hx * 2,
                               compact ? pt(t.descLine) : 0);
            if (lay) {
                if (s.sheet.alert) lay->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
                d2d->DrawTextLayout(D2D1::Point2F(hx, y), lay.Get(), brush(c.secondaryLabel, a));
            }
        }
        drawSheetBody(d2d, s, a); // строки листа — у наследника
        if (!s.sheet.alert && !s.sheet.buttons.empty() && !s.buttons.empty()) {
            // Линия над кнопками [M] s2 — во всю ширину листа
            const float ly = s.buttons.front().y - pt(t.sheetButtonTop);
            d2d->FillRectangle(D2D1::RectF(0, ly - std::max(1.0f, std::round(pt(1))), w, ly), brush(c.sheetSeparator, a));
        }
        for (size_t i = 0; i < s.buttons.size() && i < s.sheet.buttons.size(); ++i) {
            const auto& b = s.sheet.buttons[i];
            const bool top = si + 1 == sheets_.size();
            drawPushButton(d2d, s.buttons[i], b.title, top && pressSheetButton_ == (int)i, sheetButtonEnabled(s,i),
                           b.primary,top && hoverSheetButton_ == (int)i,b.destructive,a);
        }
        d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    }
}

// ───────────────────────────── такт ─────────────────────────────

bool AppWindow::tick(double dt) {
    clock_ += dt;
    // Прокрутка содержимого и его полоса прокрутки — отдельно: у окна со слоями это кадр сдвига полотна, основа — как есть
    bool scrollAnim = scroll_.step(dt);
    // Шаг, где пружина встала на место, step возвращает false (значение — ровно цель): его тоже рисовать (как stepShown),
    // иначе список боковой панели остаётся до eps прокрутки от цели и сдвигается при следующей перерисовке
    const float sideWas = sideScroll_.value();
    bool anim = sideScroll_.step(dt) || sideScroll_.value() != sideWas;
    if (appearing_ == Appear::Waiting) {
        anim = true;
        if (GetTickCount64() - appearSince_ >= kAppearWaitMs) startAppear(Appear::Opening);
    } else if (appearing_ == Appear::Opening || appearing_ == Appear::Closing) {
        const auto& m = env_.cfg->motion().windowTransition;
        const bool closing = appearing_ == Appear::Closing;
        anim = true;
        // Тень — кадром позже окна: иначе на миг видно её одну, тёмным прямоугольником
        if (shadow_ && !closing && !IsWindowVisible(shadow_)) ShowWindow(shadow_, SW_SHOWNOACTIVATE);
        appearAge_ += dt;
        appear_.step(dt);
        const float k = (float)appear_.value(), s = (float)m.scale;
        if (appearAge_ >= (closing ? m.closeDuration : m.openDuration)) {
            appearing_ = Appear::None;
            if (closing) {
                closeNow();
                return false;
            }
            setAppearance(1, 1);
        } else if (closing) {
            setAppearance(1 - (1 - s) * k, 1 - k);
        } else {
            setAppearance(s + (1 - s) * k, reopening_ ? std::clamp(k, 0.0f, 1.0f) : 1.0f);
        }
    }
    // Свой такт наследника (заголовок панели инструментов — по прокрутке, индикаторы ожидания)
    anim |= tickContent(dt);
    // Прокрутку сменили без пружины (jumpTo: клавиши, ползунок, замер) — кадр
    if (scroll_.value() != scrollSeen_) scrollAnim = true;
    // Эффект края — по прокрутке. У страницы с неподвижной шапкой содержимое уходит под её линию, а не под панель
    // инструментов — края нет
    const bool scrolled = scroll_.value() > pt(1) && heroLine_ < 0;
    if (edgeShown_.target() != (scrolled ? 1 : 0)) edgeShown_.setTarget(scrolled ? 1 : 0, frameMotion().edge);
    const bool sideScrolled = sideScroll_.value() > pt(1);
    if (sideEdge_.target() != (sideScrolled ? 1 : 0)) sideEdge_.setTarget(sideScrolled ? 1 : 0, frameMotion().edge);
    anim |= stepShown(edgeShown_, dt);
    anim |= stepShown(sideEdge_, dt);
    if (!spec_.searchInSidebar) {
        // Поле поиска справа: раскрыто, пока в фокусе или в нём что-то набрано
        const double open = searchFocused_ || !query_.empty() ? 1 : 0;
        if (searchOpen_.target() != open) {
            searchOpen_.setEpsilon(0.002);
            searchOpen_.setTarget(open, toolMotion().searchOpen);
        }
        anim |= stepShown(searchOpen_, dt);
    }
    anim |= stepScrollbar(sideBar_, sideScroll_.value(), sideScroll_.max() > 0, drag_ == Drag::ScrollSide, dt);
    scrollAnim |= stepScrollbar(contentBar_, scroll_.value(), scroll_.max() > 0, drag_ == Drag::ScrollContent, dt);
    for (auto& [k, s] : anims_) anim |= stepShown(s, dt);
    bool ticking = false;
    for (auto it = sheets_.begin(); it != sheets_.end();) {
        anim |= stepShown((*it)->appear, dt);
        if ((*it)->sheet.tick && (*it)->sheet.tick(dt)) anim = true;
        if ((*it)->closing && (*it)->appear.resting()) {
            it = sheets_.erase(it);
        } else {
            ticking |= (*it)->sheet.tick && !(*it)->closing;
            ++it;
        }
    }
    // Лист с отсчётом («Сохранить эти параметры дисплея?»): кадров в неподвижном окне нет, а отсчёт обязан дойти —
    // пока такой лист открыт, будильник окна заказывает кадр несколько раз в секунду (без кадров в простое между ними)
    if (ticking != sheetTimer_ && hwnd_) {
        sheetTimer_ = ticking;
        if (ticking) SetTimer(hwnd_, kSheetTimer, kSheetTickMs, nullptr);
        else KillTimer(hwnd_, kSheetTimer);
    }
    updateBlink(); // фокус и активность окна могли смениться в этом кадре
    if (active_ != shadowActive_) shadowDirty_ = true;
    if (anim) dirty_ = true;
    if (scrollAnim) {
        if (spec_.layeredContent && layers_.on) scrollDirty_ = true;
        else dirty_ = true;
    }
    return anim || scrollAnim || dirty_ || scrollDirty_;
}

// ───────────────────────────── попадания ─────────────────────────────

int AppWindow::trafficAt(float x, float y) const {
    const auto& t = T();
    for (int i = 0; i < 3; ++i) {
        const float cx = pt(t.sidebarInset + t.trafficX) + i * pt(t.trafficPitch), cy = pt(t.sidebarInset + t.trafficY);
        if (std::hypot(x - cx, y - cy) <= pt(t.trafficSize) * 0.5f + pt(3)) return i;
    }
    return -1;
}

bool AppWindow::inDragArea(float x, float y) const {
    const auto& t = T();
    // Окно тянется за панель инструментов (кроме кнопок) и за пустые места боковой панели над поиском
    if (y < pt(t.toolbarHeight) && x > pt(t.sidebarInset * 2 + t.sidebarWidth)) return true;
    if (x < pt(t.sidebarInset * 2 + t.sidebarWidth) && y < pt(t.sidebarInset + t.searchTop - 4)) return true;
    if (x < pt(t.sidebarInset) || y < pt(t.sidebarInset)) return true;
    return false;
}

int AppWindow::resizeEdgeAt(float x, float y) const {
    const float b = pt(T().resizeBorder);
    if (!spec_.resizeWidth) {
        // Ширина постоянная: только верх и низ, без скруглённых углов
        if (y >= height_ - b && x > pt(T().windowRadius) && x < width_ - pt(T().windowRadius)) return kEdgeBottom;
        if (y < b * 0.6f && x > pt(T().windowRadius) && x < width_ - pt(T().windowRadius)) return kEdgeTop;
        return 0;
    }
    if (hwnd_ && IsZoomed(hwnd_)) return 0; // развёрнутое Windows окно (П10) — размер не тянется, как у развёрнутых окон Windows
    // Угол — квадрат resizeCorner от угла окна: тянет обе оси (у Mac — и за скруглением); края — полоса resizeBorder
    // (верх — уже: там панель инструментов, за которую окно двигают)
    const float cr = pt(toolbarTheme().resizeCorner);
    const bool l = x < cr, r = x >= width_ - cr, t = y < cr, bt = y >= height_ - cr;
    if ((l || r) && (t || bt)) return (l ? kEdgeLeft : kEdgeRight) | (t ? kEdgeTop : kEdgeBottom);
    int e = 0;
    if (x < b) e |= kEdgeLeft;
    else if (x >= width_ - b) e |= kEdgeRight;
    if (y < b * 0.6f) e |= kEdgeTop;
    else if (y >= height_ - b) e |= kEdgeBottom;
    return e;
}

void AppWindow::toggleZoom() {
    // [M] «Заполнить экран» Mac: окно — во всё свободное место монитора (рабочая область без zoomInset), повторно — обратно.
    // У окна постоянной ширины — только по высоте (как у «Системных настроек» Mac: их ширину не меняет ничто)
    RECT r = rect_;
    const LONG in = (LONG)pt(T().zoomInset);
    if (!spec_.resizeWidth) {
        if (!zoomed_) {
            unzoomed_ = rect_;
            r.top = monitor_.work.top + in;
            r.bottom = monitor_.work.bottom - in;
        } else {
            r = unzoomed_;
        }
        zoomed_ = !zoomed_;
        setRect(r);
        return;
    }
    // Ширина за край: по обеим осям. «Заполнено» — по месту, а не по флажку: окно сдвинули или потянули после —
    // нажатие снова заполняет экран (как у Mac), а не возвращает старое
    const RECT full{monitor_.work.left + in, monitor_.work.top + in, monitor_.work.right - in, monitor_.work.bottom - in};
    const bool isFull = std::abs(rect_.left - full.left) <= 1 && std::abs(rect_.top - full.top) <= 1 && std::abs(rect_.right - full.right) <= 1 &&
                        std::abs(rect_.bottom - full.bottom) <= 1;
    if (isFull && zoomed_) {
        r = unzoomed_;
        zoomed_ = false;
    } else {
        unzoomed_ = rect_;
        r = full;
        zoomed_ = true;
    }
    setRect(r);
    saveState();
}

void AppWindow::titleDoubleClick() {
    // Окно постоянной ширины (настройки) — как прежде: «Заполнить экран» по высоте. Остальные — по настройке
    // «Действие при двойном нажатии на строку заголовка окна» (Системные настройки → Рабочий стол и Dock), как у окон
    // программ (app/WindowActions.cpp). «Увеличить окно» у нас то же, что «Заполнить экран»: развёрнутого состояния Windows
    // у окна Tahoe нет (docs/architecture.md → «Отличия от macOS»)
    if (!spec_.resizeWidth) {
        toggleZoom();
        return;
    }
    const std::string& a = env_.cfg->theme().titleDoubleClick;
    if (a == "minimize") minimize();
    else if (a != "none") toggleZoom();
}

} // namespace tahoe
