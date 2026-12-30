#include "settings/PrefsWindow.h"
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

namespace tahoe::prefs {

namespace {

constexpr wchar_t kClass[] = L"TahoeShell.Settings";
constexpr ULONGLONG kAppearWaitMs = 160; // окно ждёт картинку для стекла не дольше, мс
constexpr wchar_t kShadowClass[] = L"TahoeShell.SettingsShadow";
constexpr wchar_t kAppId[] = L"TahoeShell.Settings";

// На узком/вертикальном экране должны помещаться обе колонки и кнопки заголовка.
float settingsScale(const Config& cfg, const MonitorInfo& m) {
    const auto& t = cfg.theme().prefs;
    const float normal = cfg.scaleFor(m.scale);
    if (IsRectEmpty(&m.work)) return normal;
    return std::min({normal, (m.work.right - m.work.left) / std::max(1.0f, t.windowWidth),
                     (m.work.bottom - m.work.top) / std::max(1.0f, t.windowMinHeight + 24.0f)});
}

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

LRESULT CALLBACK PrefsWindow::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto self = reinterpret_cast<PrefsWindow*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (!self || self->hwnd_ != hwnd) return DefWindowProcW(hwnd, msg, wp, lp);
    return self->onMessage(msg, wp, lp);
}

LRESULT CALLBACK PrefsWindow::shadowProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

bool PrefsWindow::create(const Env& env, const MonitorInfo& monitor) {
    env_ = env;
    monitor_ = monitor;
    scale_ = settingsScale(*env_.cfg, monitor);
    HINSTANCE inst = GetModuleHandleW(nullptr);
    static bool registered = false;
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = wndProc;
        wc.hInstance = inst;
        wc.lpszClassName = kClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.style = CS_DBLCLKS;
        RegisterClassExW(&wc);
        wc.lpfnWndProc = shadowProc;
        wc.lpszClassName = kShadowClass;
        wc.style = 0;
        RegisterClassExW(&wc);
        registered = true;
    }
    const auto& T = env_.cfg->theme().prefs;
    const int w = std::min((int)std::ceil(T.windowWidth * scale_), (int)(monitor.work.right - monitor.work.left));
    const int workH = monitor.work.bottom - monitor.work.top;
    const int h = std::min((int)std::ceil(T.windowHeight * scale_), workH - (int)std::round(24 * scale_));
    // [M] Mac открывает окно по центру по горизонтали, чуть выше середины
    const int x = (monitor.work.left + monitor.work.right) / 2 - w / 2;
    const int y = monitor.work.top + std::max(0, (workH - h) * 2 / 5);
    rect_ = RECT{x, y, x + w, y + h};
    hwnd_ = CreateWindowExW(WS_EX_APPWINDOW | WS_EX_NOREDIRECTIONBITMAP, kClass, lang::tr(L"Системные настройки").c_str(),
                            WS_POPUP | WS_MINIMIZEBOX | WS_SYSMENU, x, y, w, h, nullptr, nullptr, inst, this);
    if (!hwnd_) return false;
    // Своё приложение в Dock и Alt+Tab (не TahoeShell): AppUserModelID окна и команда перезапуска
    {
        ComPtr<IPropertyStore> store;
        if (SUCCEEDED(SHGetPropertyStoreForWindow(hwnd_, IID_PPV_ARGS(&store)))) {
            PROPVARIANT pv;
            if (SUCCEEDED(InitPropVariantFromString(kAppId, &pv))) {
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
                              kShadowClass, L"", WS_POPUP, x - m, y - m, w + 2 * m, h + 2 * m, hwnd_, nullptr, inst, nullptr);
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
    refreshSidebar();
    updateBackdrop();
    return true;
}

void PrefsWindow::destroy() {
    if (destroyed_) return;
    destroyed_ = true;
    if (backdrop_ && regions_.count(backdrop_)) backdrop_->setRegionRect(regions_[backdrop_], RECT{});
    surface_.destroy();
    shadowSurface_.destroy();
    if (shadow_) DestroyWindow(shadow_);
    if (hwnd_) DestroyWindow(hwnd_);
    shadow_ = hwnd_ = nullptr;
}

void PrefsWindow::appearanceChanged(bool wasDark) {
    if (!hwnd_ || !env_.cfg || env_.cfg->isDark()==wasDark) return;
    const auto& mo=env_.cfg->motion();
    if (mo.effects.theme && windowMotionAllowed(mo.windowTransition.respectWindows) &&
        surface_.beginThemeFade(mo.effects.themeDuration)) invalidate();
}

void PrefsWindow::showWindow() {
    if (!hwnd_) return;
    // Окно уже на экране (открыли другую страницу) — только вывести вперёд
    const auto& m = env_.cfg->motion().windowTransition;
    if (appearing_ == Appear::Closing) {
        // Возврат из фактически показанного кадра, в том числе из частичного подъёма или растворения.
        reopenFrom_ = pose_;
        appearing_ = Appear::Opening;
        appearAge_ = 0;
        reopening_ = true;
        appear_.snap(0);
        appear_.setTarget(1, m.spring);
        if (env_.requestFrame) env_.requestFrame();
    }
    const auto kind=motion::opening(m.openStyle);
    const bool appear=animateShowClose && m.enabled && kind!=motion::Open::None &&
        windowMotionAllowed(m.respectWindows) && !IsWindowVisible(hwnd_);
    if (!appear && !IsWindowVisible(hwnd_)) {
        surface_.setContentVisible(true);
        setAppearance(1, 1);
    }
    if (appear) {
        // [M] Первые кадры окна — ещё без окон под ним: стекло видит одни обои и светлее, чем через 8 мс (запись по кадрам). Окно уже на
        // экране, но пустое, пока стекло не получит картинку (Surface::setContentVisible)
        appearing_ = Appear::Waiting;
        appearRenders_ = 0;
        appearSince_ = GetTickCount64();
        surface_.setContentVisible(false);
        openMotion_=motion::OpenPath::make(kind,m.openDuration,m.scale,float(surface_.width()),float(surface_.height()),scale_,env_.cfg->motion().effects);
        const auto pose=openMotion_.at(0,0);
        setAppearance(pose.scale,pose.opacity,pose.offsetY,pose.scaleY);
    }
    ShowWindow(hwnd_, SW_SHOW);
    if (shadow_ && !appear) ShowWindow(shadow_, SW_SHOWNOACTIVATE);
    activate();
    invalidate();
}

void PrefsWindow::setAppearance(float scale, float opacity, float offsetY, float scaleY) {
    pose_ = {scale, opacity, offsetY, scaleY};
    surface_.setAppearance(scale, opacity, offsetY, scaleY);
    shadowSurface_.setAppearance(scale, opacity, offsetY, scaleY);
}

void PrefsWindow::startAppear(Appear what) {
    const auto& m = env_.cfg->motion().windowTransition;
    appearing_ = what;
    appearAge_ = 0;
    reopening_ = false;
    appear_.setEpsilon(0.0005);
    appear_.snap(0);
    appear_.setTarget(1, m.spring);
    if (what == Appear::Closing)
        closeMotion_ = CloseMotion::make(closeStyle(m.closeStyle), m.closeDuration, m.scale, (float)surface_.width(),
                                         (float)surface_.height(), scale_, pose_, m.closeTuning);
    if (what == Appear::Opening) {
        appear_.step(m.openSkip);
        surface_.setContentVisible(true);
    }
    if (env_.requestFrame) env_.requestFrame();
}

void PrefsWindow::closeNow() {
    appearing_ = Appear::None;
    ShowWindow(hwnd_, SW_HIDE);
    if (shadow_) ShowWindow(shadow_, SW_HIDE);
    if (onClosed) onClosed();
}

void PrefsWindow::activate() {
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

void PrefsWindow::profAdd(int slot, LARGE_INTEGER since) const {
    if (!prof_) return;
    LARGE_INTEGER now, f;
    QueryPerformanceCounter(&now);
    QueryPerformanceFrequency(&f);
    prof_[slot] += double(now.QuadPart - since.QuadPart) * 1000.0 / double(f.QuadPart);
}

void PrefsWindow::setRect(RECT r, bool moveShadow) {
    if (settingRect_ || IsRectEmpty(&r)) return;
    const bool resized = (r.right - r.left) != (rect_.right - rect_.left) || (r.bottom - r.top) != (rect_.bottom - rect_.top);
    rect_ = r;
    const int w = r.right - r.left, h = r.bottom - r.top;
    const int m = (int)shadowMargin_;
    LARGE_INTEGER t;
    QueryPerformanceCounter(&t);
    settingRect_ = true;
    HDWP dwp = BeginDeferWindowPos(2);
    dwp = DeferWindowPos(dwp, hwnd_, nullptr, r.left, r.top, w, h, SWP_NOZORDER | SWP_NOACTIVATE);
    if (shadow_ && moveShadow) dwp = DeferWindowPos(dwp, shadow_, nullptr, r.left - m, r.top - m, w + 2 * m, h + 2 * m,
                                                   SWP_NOZORDER | SWP_NOACTIVATE);
    EndDeferWindowPos(dwp);
    settingRect_ = false;
    profAdd(0, t);
    if (resized) {
        width_ = (float)w;
        height_ = (float)h;
        QueryPerformanceCounter(&t);
        surface_.resize(w, h);
        profAdd(1, t);
        QueryPerformanceCounter(&t);
        if (shadow_) shadowSurface_.resize(w + 2 * m, h + 2 * m);
        profAdd(2, t);
        shadowDirty_ = true;
        QueryPerformanceCounter(&t);
        layoutSidebar();
        layoutPage();
        for (auto& s : sheets_) layoutSheet(*s);
        profAdd(3, t);
    }
    QueryPerformanceCounter(&t);
    updateBackdrop();
    profAdd(4, t);
    invalidate();
}

void PrefsWindow::displaysChanged() {
    if (drag_ == Drag::None) pendingRectSet_ = false;
    monitor_.handle = nullptr; // монитор окна — заново (его место на рабочем столе могло смениться)
    updateBackdrop();
    invalidate();
}

void PrefsWindow::updateBackdrop() {
    if (!env_.backdropFor) return;
    const bool force = !monitor_.handle;
    auto suggested = dpiRect_;
    dpiRect_.reset();
    POINT cursor{};
    const bool moving = drag_ == Drag::Window && GetCursorPos(&cursor);
    HMONITOR hm = moving ? MonitorFromPoint(cursor, MONITOR_DEFAULTTONEAREST)
                         : MonitorFromRect(suggested ? &*suggested : &rect_, MONITOR_DEFAULTTONEAREST);
    if (hm != monitor_.handle || suggested) {
        for (const MonitorInfo& m : enumerateMonitors())
            if (m.handle == hm) {
                monitor_ = m;
                const float s = settingsScale(*env_.cfg, m);
                if (std::abs(s - scale_) > 0.001f || force || suggested) {
                    const float old = std::max(0.01f, scale_);
                    scale_ = s;
                    const auto& T = env_.cfg->theme().prefs;
                    shadowMargin_ = std::ceil((std::max(T.shadowRadius, T.shadowInactiveRadius) * 2 + std::abs(T.shadowOffsetY) + 4) * scale_);
                    const int workH = m.work.bottom - m.work.top;
                    RECT r = suggested.value_or(rect_);
                    if (moving) {
                        // Точка захвата заголовка остаётся под курсором при смене масштаба.
                        r.left = cursor.x - std::lround((cursor.x - rect_.left) * scale_ / old);
                        r.top = cursor.y - std::lround((cursor.y - rect_.top) * scale_ / old);
                    }
                    r.right = r.left + std::min((LONG)std::ceil(T.windowWidth * scale_), m.work.right - m.work.left);
                    r.bottom = r.top + std::min(std::lround(height_ * scale_ / old), workH - std::lround(24 * scale_));
                    if (moving) {
                        dragRect_ = r;
                        dragStart_ = cursor;
                    } else r = fitToWorkArea(r, m.work);
                    contentLayer_.Reset();
                    sideLayer_.Reset();
                    if (!EqualRect(&r, &rect_)) {
                        setRect(r);
                        return;
                    }
                }
                break;
            }
    }
    Backdrop* b = env_.backdropFor(hm);
    if (backdrop_ && backdrop_ != b && regions_.count(backdrop_)) backdrop_->setRegionRect(regions_[backdrop_], RECT{});
    backdrop_ = b;
    if (!backdrop_) return;
    if (!regions_.count(backdrop_)) {
        regions_[backdrop_] = backdrop_->addRegion([this] {
            fillDirty_ = true;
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

void PrefsWindow::invalidate() {
    dirty_ = true;
    if (env_.requestFrame) env_.requestFrame();
}

Spring& PrefsWindow::anim(const std::string& key, double initial) {
    auto it = anims_.find(key);
    if (it == anims_.end()) {
        it = anims_.emplace(key, Spring(initial)).first;
        it->second.setEpsilon(0.002);
    }
    return it->second;
}

RectF PrefsWindow::titleLinkRect(size_t g) const {
    if (g >= groups_.size() || g >= pageData_.groups.size()) return {};
    const Group& grp = pageData_.groups[g];
    if (grp.title.empty() || grp.titleLink.empty()) return {};
    const auto& t = T();
    const RectF tr = groups_[g].titleRect;
    const float w = design().measure(const_cast<PrefsWindow*>(this)->font(t.descSize), grp.titleLink);
    return RectF{tr.right() - (grp.flush ? 0 : pt(t.rowInset)) - w, tr.y, w, pt(t.sectionLine)};
}

int PrefsWindow::titleLinkAt(float x, float y) const {
    const float cy = y + scroll_.value();
    for (size_t g = (size_t)pinnedCount(); g < groups_.size() && g < pageData_.groups.size(); ++g) {
        if (!pageData_.groups[g].titleLinkAction || underHero((int)g, y)) continue;
        RectF r = titleLinkRect(g);
        if (r.w <= 0) continue;
        // Попасть легче, чем видно: поле 4 pt по бокам и 2 pt сверху и снизу
        r = RectF{r.x - pt(4), r.y - pt(2), r.w + pt(8), r.h + pt(4)};
        if (r.contains(x, cy)) return (int)g;
    }
    return -1;
}

bool PrefsWindow::testTitleLink(const std::string& groupId, float& xPt, float& yPt, std::wstring& text) {
    for (size_t g = 0; g < groups_.size() && g < pageData_.groups.size(); ++g) {
        if (pageData_.groups[g].id != groupId) continue;
        const RectF r = titleLinkRect(g);
        if (r.w <= 0) return false;
        xPt = r.cx() / scale_;
        yPt = (r.cy() - scroll_.value()) / scale_;
        text = pageData_.groups[g].titleLink;
        return true;
    }
    return false;
}

float PrefsWindow::animTo(const std::string& key, double target, const SpringParams& p) {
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

// ───────────────────────────── содержимое ─────────────────────────────

void PrefsWindow::refreshSidebar() {
    side_ = sideItems ? sideItems() : std::vector<SideItem>{};
    layoutSidebar();
    invalidate();
}

void PrefsWindow::navigate(const std::string& pageId, bool remember, const std::string& rowId) {
    if (!buildPage) return;
    if (remember && !pageId_.empty() && pageId != pageId_) {
        back_.push_back({pageId_, scroll_.target()});
        forward_.clear();
    }
    const bool same = pageId == pageId_;
    pageId_ = pageId;
    const HeldRows held = heldRows();
    retirePage();
    pageData_ = buildPage(pageId);
    if (!same) {
        // [M] Переход — без анимации: новое содержимое сразу, прокрутка — к началу
        scroll_.jumpTo(0);
        contentBar_.lastActive = clock_; // «При прокручивании»: полоса мелькает, как у Mac при показе содержимого
        pressRow_ = hoverRow_ = -1;
        focusRow_.clear();
        // [M] s3: у подстраниц («Описание», «Обновление ПО») заголовок в панели инструментов виден сразу
        titleShown_.snap(pageData_.toolbarTitleAlways || pageId_.find('/') != std::string::npos ? 1 : 0);
    }
    layoutPage();
    rehookRows(held);
    revealSideItem();
    if (!rowId.empty()) scrollToRow(rowId);
    if (onPageShown) onPageShown(pageId);
    invalidate();
}

void PrefsWindow::goBack() {
    if (back_.empty()) return;
    forward_.push_back({pageId_, scroll_.target()});
    auto [id, y] = back_.back();
    back_.pop_back();
    navigate(id, false);
    scroll_.jumpTo(y); // [M] «‹» возвращает на прежнее место прокрутки
    invalidate();
}

void PrefsWindow::goForward() {
    if (forward_.empty()) return;
    back_.push_back({pageId_, scroll_.target()});
    auto [id, y] = forward_.back();
    forward_.pop_back();
    navigate(id, false);
    scroll_.jumpTo(y);
    invalidate();
}

PrefsWindow::RowKey PrefsWindow::rowKey(int laid) const {
    RowKey k;
    if (laid < 0 || laid >= (int)rows_.size()) return k;
    const LaidRow& lr = rows_[(size_t)laid];
    if (lr.group < 0 || lr.group >= (int)pageData_.groups.size() || lr.row < 0 || lr.row >= (int)pageData_.groups[lr.group].rows.size()) return k;
    const Row& r = pageData_.groups[lr.group].rows[lr.row];
    k.kind = r.kind;
    k.id = r.id;
    k.title = r.title;
    k.valid = true;
    return k;
}

int PrefsWindow::findRow(const RowKey& k, int hint) const {
    if (!k.valid) return -1;
    auto same = [&](int i) {
        const LaidRow& lr = rows_[(size_t)i];
        const Row& r = pageData_.groups[lr.group].rows[lr.row];
        return r.kind == k.kind && r.id == k.id && (!k.id.empty() || r.title == k.title);
    };
    if (hint >= 0 && hint < (int)rows_.size() && same(hint)) return hint;
    if (k.id.empty()) return -1; // строку без id на новом месте не узнать — лучше отменить, чем нажать чужую
    for (int i = 0; i < (int)rows_.size(); ++i)
        if (same(i)) return i;
    return -1;
}

void PrefsWindow::rehookRows(const HeldRows& held) {
    if (pressRow_ >= 0) {
        pressRow_ = findRow(held.press, pressRow_);
        if (pressRow_ < 0) pressPart_ = -1;
    }
    if (hoverRow_ >= 0) {
        hoverRow_ = findRow(held.hover, hoverRow_);
        if (hoverRow_ < 0) hoverPart_ = -1;
    }
    if (dragRow_ >= 0) {
        dragRow_ = findRow(held.drag, dragRow_);
        // Ползунок или своя строка пропали посреди перетаскивания — оно отменяется (без записи и без «отпускания»)
        if (dragRow_ < 0 && (drag_ == Drag::Slider || drag_ == Drag::Slider2 || drag_ == Drag::Custom)) {
            drag_ = Drag::None;
            sliderDrag_.release();
            sliderDragId_.clear();
        }
    }
}

void PrefsWindow::refresh() {
    if (pageId_.empty() || !buildPage) return;
    const float y = scroll_.target();
    const HeldRows held = heldRows();
    retirePage();
    pageData_ = buildPage(pageId_);
    layoutPage();
    rehookRows(held);
    scroll_.jumpTo(std::min(y, scroll_.max()));
    for (auto& s : sheets_) layoutSheet(*s);
    invalidate();
}

void PrefsWindow::refreshSoon() {
    if (drag_ == Drag::Slider || drag_ == Drag::Slider2) invalidate();
    else refresh();
}

void PrefsWindow::revealSideItem() {
    // Раздел открыли поиском, ссылкой или из другой программы — боковая панель докручивается до него (как у Mac)
    const std::string cur = sideOf ? sideOf(pageId_) : pageId_;
    const auto& t = T();
    const float view = height_ - pt(t.sidebarInset) * 2;
    for (const SideRow& sr : sideRows_) {
        const SideItem& it = side_[sr.item];
        if (it.id != cur || it.style == SideItem::Style::Suggestion) continue;
        const float top = sideScroll_.target() + pt(t.listTop), bottom = sideScroll_.target() + view - pt(t.itemInset);
        if (sr.rect.y < top) sideScroll_.jumpTo(std::max(0.0f, sr.rect.y - pt(t.listTop)));
        else if (sr.rect.bottom() > bottom) sideScroll_.jumpTo(std::min(sideScroll_.max(), sr.rect.bottom() - view + pt(t.itemInset)));
        return;
    }
}

void PrefsWindow::scrollToRow(const std::string& rowId) {
    for (const LaidRow& lr : rows_) {
        const Row& r = pageData_.groups[lr.group].rows[lr.row];
        if (r.id != rowId) continue;
        if (lr.group >= pinnedCount()) {
            const float want = lr.rect.y - (heroLine_ >= 0 ? heroLine_ + pt(20) : pt(T().contentTop) + pt(40));
            scroll_.jumpTo(std::max(0.0f, want));
        }
        highlightRow_ = rowId;
        highlightT_ = 0;
        anim("highlight", 0).snap(1);
        anim("highlight", 0).setTarget(0, SpringParams{1.6, 1.0});
        return;
    }
}

void PrefsWindow::setQuery(std::wstring q) {
    query_ = std::move(q);
    if (searchEdit_.text() != query_) searchEdit_.set(query_);
    blink_.restart();
    applyQuery();
}

void PrefsWindow::searchEdited(TextEdit::Result res) {
    if (res == TextEdit::Result::Ignored) return;
    blink_.restart(); // пока печатают и водят курсор, он не мигает
    if (searchEdit_.text() != query_) setQuery(searchEdit_.text());
    else invalidate();
}

const Row* PrefsWindow::focusedField() const {
    if (focusRow_.empty()) return nullptr;
    auto find = [this](const std::vector<Group>& groups) -> const Row* {
        for (const Group& g : groups)
            for (const Row& r : g.rows)
                if (r.kind == Kind::Field && r.id == focusRow_) return &r;
        return nullptr;
    };
    // Открыт лист — ввод только в его поля (закрывающийся уже не в счёт)
    for (auto it = sheets_.rbegin(); it != sheets_.rend(); ++it)
        if (!(*it)->closing) return find((*it)->sheet.groups);
    return find(pageData_.groups);
}

void PrefsWindow::focusField(const Row& r, const Font& font, RectF textBox, float x, bool inSheet) {
    if (focusRow_ != r.id) {
        focusRow_ = r.id;
        fieldEdit_.reset(r.text ? r.text() : L"");
        fieldEdit_.setSecure(r.secure);
        fieldEdit_.place(font, textBox); // нарисовано без фокуса — курсор встанет по месту щелчка
    }
    searchFocused_ = false;
    drag_ = Drag::Text;
    textDragSearch_ = false;
    textDragSheet_ = inSheet;
    fieldEdited(fieldEdit_.mouseDown(x, GetKeyState(VK_SHIFT) < 0));
    updateBlink();
}

void PrefsWindow::fieldEdited(TextEdit::Result res) {
    if (res == TextEdit::Result::Ignored) return;
    blink_.restart();
    if (res == TextEdit::Result::Changed) {
        if (const Row* r = focusedField()) {
            auto set = r->setText; // запись может перестроить страницу — держим копию
            if (set) set(fieldEdit_.text());
        }
    }
    invalidate();
}

void PrefsWindow::updateBlink() {
    if ((searchFocused_ || focusedField()) && active_ && hwnd_) {
        if (!blink_.running()) blink_.start(hwnd_, kCaretTimer, env_.cfg->motion().caretBlink);
    } else {
        blink_.stop();
    }
}

void PrefsWindow::applyQuery() {
    // Поиск как в «Системных настройках»: боковая панель оставляет разделы, где что-то нашлось, справа — найденное
    searching_ = !query_.empty();
    hits_ = searching_ && search ? search(query_) : std::vector<SearchHit>{};
    side_ = sideItems ? sideItems() : std::vector<SideItem>{};
    if (searching_) {
        std::vector<SideItem> keep;
        std::set<std::string> found;
        for (const SearchHit& h : hits_) found.insert(sideOf ? sideOf(h.page) : h.page);
        for (const SideItem& it : side_)
            if (it.style != SideItem::Style::Suggestion && (found.count(it.id) || lowerW(it.title).find(lowerW(query_)) != std::wstring::npos))
                keep.push_back(it);
        side_ = std::move(keep);
        // Первый найденный раздел открывается сразу (как на Mac)
        if (!side_.empty()) {
            const std::string want = side_.front().id;
            const std::string cur = sideOf ? sideOf(pageId_) : pageId_;
            bool curFound = false;
            for (const SideItem& it : side_) curFound |= it.id == cur;
            if (!curFound) navigate(want, true);
        }
    }
    sideScroll_.jumpTo(0);
    layoutSidebar();
    invalidate();
}

// ───────────────────────────── раскладка ─────────────────────────────

void PrefsWindow::layoutSidebar() {
    const auto& t = T();
    sideRows_.clear();
    float y = pt(t.listTop);
    int lastGroup = -1;
    for (size_t i = 0; i < side_.size(); ++i) {
        const SideItem& it = side_[i];
        float h = pt(t.itemHeight);
        if (it.style == SideItem::Style::Account) h = pt(t.accountHeight);
        if (i > 0 && (it.group != lastGroup || it.style != SideItem::Style::Item || side_[i - 1].style != SideItem::Style::Item))
            y += pt(t.itemGroupGap);
        // Длинное название — в две строки («Конфиденциальность / и безопасность»): строка выше на одну строку текста
        if (it.style == SideItem::Style::Item) {
            const float textW = pt(t.sidebarWidth) - pt(t.itemTextX) - pt(t.itemInset) - pt(t.scrollbarWidth + t.scrollbarInset + 6);
            Font f = font(t.itemTextSize);
            if (design().measure(f, it.title) > textW) h += pt(t.itemLine);
        }
        sideRows_.push_back({(int)i, RectF{0, y, pt(t.sidebarWidth), h}});
        y += h;
        lastGroup = it.group;
    }
    sideContentH_ = y + pt(t.itemInset);
    const float view = height_ - pt(t.sidebarInset) * 2;
    sideScroll_.setMax(sideContentH_ - view);
}

void PrefsWindow::layoutPage() {
    groups_.clear();
    rows_.clear();
    const auto& t = T();
    RowPainter rp(*this);
    const float left = pt(t.contentLeft), right = width_ - pt(t.contentRight);
    // Раскладка — в целых пикселях: края групп и линии между строками чёткие (как на Mac), и при 125/150 % тоже
    const float hair = std::max(1.0f, std::round(pt(1)));
    // Неподвижная шапка [M] «Обои» s4: в 16 от краёв колонки и от панели инструментов, под ней — линия, под линией —
    // остальное (прокручивается)
    const int pinned = pinnedCount();
    heroLine_ = -1;
    float heroBottom = 0;
    float y = std::round(pt(pinned > 0 ? t.contentTop + t.heroInset : t.contentTop));
    for (size_t g = 0; g < pageData_.groups.size(); ++g) {
        const Group& grp = pageData_.groups[g];
        const bool pin = (int)g < pinned, afterHero = pinned > 0 && (int)g == pinned;
        float gl = left, gr = right;
        if (grp.bleed) {
            gl = pt(t.sidebarInset + t.sidebarWidth);
            gr = width_;
        }
        if (pin) {
            gl = pt(t.sidebarInset + t.sidebarWidth + t.heroInset);
            gr = width_ - pt(t.heroInset);
        }
        if (afterHero) {
            heroLine_ = std::round(heroBottom + pt(t.heroPadBottom));
            y = std::round(heroLine_ + hair + pt(t.heroScrollTop));
        }
        LaidGroup lg;
        if (!grp.title.empty() || !grp.desc.empty()) {
            if (!afterHero) y += g == 0 ? pt(4) : pt(t.sectionGap - t.groupGap);
            float th = grp.title.empty() ? 0 : pt(t.sectionLine);
            if (!grp.desc.empty()) {
                auto lay = wrapped(font(t.descSize), grp.desc, gr - gl - pt(t.rowInset) * 2, pt(t.descLine));
                DWRITE_TEXT_METRICS m{};
                if (lay) lay->GetMetrics(&m);
                th += pt(t.descGap) + std::ceil(m.height);
            }
            lg.titleRect = RectF{gl, y, gr - gl, th};
            y += th + pt(t.sectionToGroup);
        } else if (g > 0 && !afterHero) {
            y += pt(t.groupGap) + (pageData_.groups[g - 1].bleed ? pt(t.bleedGap) : 0);
        }
        y = std::round(y);
        // Своя картинка слева (превью обоев) — группа справа от неё
        if (grp.leadingWidth > 0) {
            lg.leading = RectF{gl, y, std::round(pt(grp.leadingWidth)), std::round(pt(grp.leadingHeight))};
            gl += std::round(pt(grp.leadingWidth + t.heroGap));
        }
        const float gw = gr - gl;
        const float top = y;
        for (size_t r = 0; r < grp.rows.size(); ++r) {
            const Row& row = grp.rows[r];
            float h = std::round(rp.height(row, gw));
            // Высота строк группы со значками — у переходов и у строк сведений («Описание» [M] s8: «Windows», «Дисплеи» — 52)
            if (grp.rowHeight > 0 && (row.kind == Kind::Nav || row.kind == Kind::Info) && row.subtitle.empty() && row.desc.empty())
                h = std::round(pt(grp.rowHeight));
            LaidRow lr;
            lr.group = (int)g;
            lr.row = (int)r;
            lr.rect = RectF{gl, y, gw, h};
            lr.first = r == 0;
            lr.last = r + 1 == grp.rows.size();
            lr.control = rp.control(row, lr.rect);
            rows_.push_back(lr);
            y += h + (lr.last || grp.plain ? 0 : hair); // линия между строками — свой пиксель
        }
        lg.rect = RectF{gl, top, gw, y - top};
        if (pin) heroBottom = std::max({heroBottom, lg.rect.bottom(), lg.leading.h > 0 ? lg.leading.bottom() : 0.0f});
        groups_.push_back(lg);
    }
    if (pinned > 0 && heroLine_ < 0) heroLine_ = std::round(heroBottom + pt(t.heroPadBottom)); // вся страница — шапка
    // Кнопки внизу: справа, «?» — последней
    if (!pageData_.buttons.empty() || pageData_.help) y += pt(t.footerTop) + pt(t.buttonHeight);
    contentH_ = y + pt(t.contentBottom);
    scroll_.setMax(contentH_ - height_);
}

// ───────────────────────────── рисование ─────────────────────────────

ID2D1SolidColorBrush* PrefsWindow::brush(Color c, float alpha) {
    c.a *= alpha;
    brush_->SetColor(toD2D(c));
    return brush_.Get();
}

Font PrefsWindow::font(float sizePt, DWRITE_FONT_WEIGHT w, TextAlign a) { return design().font(sizePt, scale_, w, a); }

ComPtr<IDWriteTextLayout> PrefsWindow::wrapped(const Font& f, const std::wstring& text, float width, float lineHeightPx) {
    auto lay = design().layout(f, text, std::max(1.0f, width), 10000);
    if (!lay) return lay;
    lay->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    lay->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    if (lineHeightPx > 0) lay->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, lineHeightPx, lineHeightPx * 0.8f);
    return lay;
}

void PrefsWindow::drawSoftShadow(ID2D1DeviceContext* d2d, RectF r, float radius, float sigma, float peak, float dy) {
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

void PrefsWindow::fillRound(ID2D1DeviceContext* d2d, RectF r, float radius, Color c) {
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

void PrefsWindow::drawTahoeGlyph(ID2D1DeviceContext* d2d, const std::string& name, ID2D1Brush* b, float cx, float cy, float s) {
    const float sw = std::max(1.0f, s * 0.06f);
    if (name == "tahoe.flower") {
        // «Обои» [M] s3: восемь кружков-лепестков контуром вокруг середины
        const float pr = s * 0.105f, dist = s * 0.2f;
        for (int i = 0; i < 8; ++i) {
            const float a = (float)(kPi * 2 * i / 8);
            d2d->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx + std::cos(a) * dist, cy + std::sin(a) * dist), pr, pr), b, sw);
        }
        d2d->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), pr * 0.9f, pr * 0.9f), b, sw);
    } else if (name == "tahoe.accessibility") {
        // «Универсальный доступ» [M] s3: человечек с раскинутыми руками в круге
        const float rr = s * 0.32f;
        d2d->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rr, rr), b, std::max(1.0f, s * 0.07f));
        design().drawSymbol(d2d, "figure.arms.open", D2D1::Point2F(cx, cy + s * 0.01f), s * 0.38f, b, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    } else if (name == "tahoe.lockscreen") {
        // «Экран блокировки» [M] s6: замок над четырьмя точками пароля
        design().drawSymbol(d2d, "lock.fill", D2D1::Point2F(cx, cy - s * 0.09f), s * 0.34f, b, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        const float dr = std::max(0.8f, s * 0.035f), step = s * 0.11f, y = cy + s * 0.22f;
        for (int i = 0; i < 4; ++i) d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + (i - 1.5f) * step, y), dr, dr), b);
    } else if (name == "tahoe.mslogo") {
        // Учётная запись Microsoft — четыре цветных квадрата (как значок Google у Mac в «Учетных записях интернета» [M] s8)
        const Color cols[4] = {{0.95f, 0.31f, 0.13f, 1}, {0.50f, 0.73f, 0.0f, 1}, {0.0f, 0.64f, 0.94f, 1}, {1.0f, 0.73f, 0.0f, 1}};
        const float g = s * 0.035f, q = (s * 0.5f - g) / 2, x0 = cx - s * 0.25f, y0 = cy - s * 0.25f;
        for (int i = 0; i < 4; ++i)
            d2d->FillRectangle(D2D1::RectF(x0 + (i % 2) * (q + g), y0 + (i / 2) * (q + g), x0 + (i % 2) * (q + g) + q, y0 + (i / 2) * (q + g) + q),
                               brush(cols[i]));
    } else if (name == "tahoe.windows") {
        // Значок Windows — четыре окна (как значок macOS в «Описании» [M] s3)
        const float g = s * 0.06f, q = (s * 0.84f - g) / 2, x0 = cx - s * 0.42f, y0 = cy - s * 0.42f;
        for (int i = 0; i < 4; ++i)
            d2d->FillRectangle(D2D1::RectF(x0 + (i % 2) * (q + g), y0 + (i / 2) * (q + g), x0 + (i % 2) * (q + g) + q, y0 + (i / 2) * (q + g) + q), b);
    } else if (name == "tahoe.ethernet") {
        // Ethernet [M] s2: «‹···›»
        design().drawSymbol(d2d, "chevron.left", D2D1::Point2F(cx - s * 0.24f, cy), s * 0.36f, b, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        design().drawSymbol(d2d, "chevron.right", D2D1::Point2F(cx + s * 0.24f, cy), s * 0.36f, b, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        const float dr = std::max(0.8f, s * 0.04f);
        for (int i = -1; i <= 1; ++i) d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx + i * s * 0.1f, cy), dr, dr), b);
    }
}

void PrefsWindow::drawIcon(ID2D1DeviceContext* d2d, const Icon& icon, RectF r, float alpha) {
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
        if (icon.symbol.rfind("tahoe.", 0) == 0) drawTahoeGlyph(d2d, icon.symbol, brush(icon.glyph, alpha), r.cx(), r.cy(), r.h);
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
            drawTahoeGlyph(d2d, icon.symbol, brush(icon.glyph, alpha), r.cx(), r.cy(), r.h);
        else
            design().drawSymbol(d2d, icon.symbol, D2D1::Point2F(r.cx(), r.cy()), r.h * icon.glyphScale, brush(icon.glyph, alpha),
                                DWRITE_FONT_WEIGHT_MEDIUM);
        return;
    }
    }
}

ID2D1Bitmap* PrefsWindow::pngBitmap(const std::wstring& path) {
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

ID2D1Bitmap* PrefsWindow::imageFor(const std::wstring& path) {
    auto it = images_.find(path);
    return it == images_.end() ? nullptr : it->second.Get();
}

void PrefsWindow::requestImage(const std::wstring& path) {
    if (path.empty() || imagesPending_.count(path) || images_.count(path)) return;
    imagesPending_.insert(path);
    HWND target = hwnd_;
    // Значок/картинка — в фоновом потоке (IShellItemImageFactory бывает медленным), в окно — сообщением
    std::thread([path, target] {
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
        if (px.empty()) TLOG("settings: image failed 0x%08X %s", (unsigned)hr, narrow(path).c_str());
        auto* msg = new std::tuple<std::wstring, std::vector<uint8_t>, int, int>(path, std::move(px), w, h);
        if (!PostMessageW(target, WM_APP_ICON_READY, 0, (LPARAM)msg)) delete msg;
    }).detach();
}

void PrefsWindow::imageArrived(const std::wstring& path, std::vector<uint8_t> bgra, int w, int h) {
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

void PrefsWindow::ensureLayers() {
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

void PrefsWindow::ensureColorManagement() {
    // Профиль монитора, на котором окно (theme.colorProfiles) — render/ColorProfile.h
    if (cmKnown_ && monitor_.device == cmDevice_) return;
    cmKnown_ = true;
    cmDevice_ = monitor_.device;
    // Стекло — в шейдере, если профиль — матрица с гаммой (без лишнего прохода по кадру); иначе — эффектом по всему кадру
    // до содержимого. Содержимое D2D — через свой слой (colorLayer_)
    displayTxOn_ = makeDisplayTransform(*env_.cfg, monitor_.device, displayTx_);
    ComPtr<ID2D1Effect> fx = displayTxOn_ ? nullptr : makeColorManagement(*env_.dev, *env_.cfg, monitor_.device);
    if (displayTxOn_ || fx)
        TLOG("settings: color management for %s (%s)", narrow(monitor_.device).c_str(), displayTxOn_ ? "glass shader" : "frame effect");
    surface_.setColorManagement(std::move(fx));
    colorLayer_.setMonitor(*env_.dev, *env_.cfg, monitor_.device);
}


bool PrefsWindow::prepareSidebarBackdrop(const Color& color, float sigmaPx) {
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

void PrefsWindow::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg) {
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
    GlassStyle win = env_.cfg->prefsColumnGlass(active_);
    float avg[3] = {0, 0, 0};
    bool haveAvg = false;
    if (backdrop_ && regions_.count(backdrop_)) {
        // Окно внутри области фона — со сдвигом на поле под тень; часть за краем монитора не считается
        RECT on = rect_;
        IntersectRect(&on, &on, &monitor_.rect);
        OffsetRect(&on, -rect_.left + (LONG)shadowMargin_, -rect_.top + (LONG)shadowMargin_);
        haveAvg = !IsRectEmpty(&on) && backdrop_->regionAverage(regions_[backdrop_], on, avg, 64, true);
    }
    // «Оттенять фон окон цветом обоев» [M] 7 снимков тёмного окна: фон окна внутри однородный и зависит от среднего
    // цвета обоев под всем окном (в линейном свете) — в CIELAB светлота 10.9 + 0.087·L, цвет — 24 % хромы обоев
    // (glass.prefsWindow): обои окрашивают фон втрое сильнее, чем осветляют. Ошибка 1 из 255 по всем семи; прежняя
    // смесь 10 % среднего цвета была вдвое бледнее Mac над фиолетовыми и жёлтыми обоями. Окно не в фокусе — так же
    const Lab avgLab = haveAvg ? toLab(Color{avg[0], avg[1], avg[2], 1}) : Lab{50, 0, 0}; // обоев не видно — как над серыми
    const GlassStyle& wm = env_.cfg->prefsWindowGlass();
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
    GlassStyle col = env_.cfg->prefsColumnGlass(active_);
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
    GlassStyle side = env_.cfg->prefsSidebarGlass(active_);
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
void PrefsWindow::reserveForResize(bool on) {
    const int m = (int)shadowMargin_;
    const UINT w = (UINT)(rect_.right - rect_.left), h = (UINT)std::max<LONG>(0, monitor_.work.bottom - monitor_.work.top);
    surface_.reserve(on ? w : 0, on ? h : 0);
    if (shadow_) shadowSurface_.reserve(on ? w + 2 * m : 0, on ? h + 2 * m : 0);
    shadowDirty_ = true; // буферы новые — тень и окно рисуются заново
    invalidate();
}

void PrefsWindow::render() {
    LARGE_INTEGER t;
    if (dpiRect_ && !pendingRectSet_) updateBackdrop();
    if (pendingRectSet_) {
        pendingRectSet_ = false;
        setRect(pendingRect_);
    }
    QueryPerformanceCounter(&t);
    if (shadowDirty_) renderShadow();
    profAdd(5, t);
    if (!dirty_) return;
    if (!hwnd_ || !surface_.hwnd() || IsIconic(hwnd_)) {
        dirty_ = false;
        return;
    }
    if (!surface_.ready()) return;
    dirty_ = false;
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
    profAdd(6, t);

    // Слои эффекта края: содержимое и список боковой панели
    QueryPerformanceCounter(&t);
    d2d->SetTarget(contentLayer_.Get());
    d2d->BeginDraw();
    d2d->Clear(D2D1::ColorF(0, 0, 0, 0));
    drawContent(d2d);
    d2d->EndDraw();
    d2d->SetTarget(sideLayer_.Get());
    d2d->BeginDraw();
    d2d->Clear(D2D1::ColorF(0, 0, 0, 0));
    drawSidebarList(d2d);
    d2d->EndDraw();
    profAdd(7, t);

    // Всё нарисованное D2D — в свой слой и через пересчёт цвета поверх стекла (оно уже в цветах монитора), как у macOS
    QueryPerformanceCounter(&t);
    colorLayer_.begin(d2d, surface_.d2dTarget());
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    drawChrome(d2d);
    drawSheets(d2d);
    colorLayer_.end(d2d, surface_.d2dTarget());
    profAdd(8, t);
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
    // Окно появляется готовым: нарисован второй кадр и стекло видит, что под окном, или ждать дольше незачем (tick)
    if (appearing_ == Appear::Waiting && ++appearRenders_ >= 2 && bg.srv) startAppear(Appear::Opening);
    profAdd(9, t);
}

std::string PrefsWindow::bench() {
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    auto now = [&] {
        LARGE_INTEGER t;
        QueryPerformanceCounter(&t);
        return double(t.QuadPart) * 1000.0 / double(f.QuadPart);
    };
    // Нарисовать кадр, дождавшись места в очереди показа (render() сам берёт сигнал очереди — второй раз его не взять):
    // ожидание — это и работа видеокарты над прошлым кадром, и синхронизация с экраном
    auto draw = [&] {
        dirty_ = true;
        for (int i = 0; i < 1000 && dirty_; ++i) {
            render();
            if (dirty_) Sleep(1);
        }
    };
    static const char* kParts[12] = {"window pos", "surface resize", "shadow resize", "layout", "backdrop",
                                     "shadow (all)", "glass+color", "content layers", "chrome+color", "present", "  shadow d2d", "  shadow present"};
    auto report = [&](const char* title, const std::vector<double>& work, const std::vector<double>& frame, const double* parts) {
        char buf[256];
        std::string out = std::string("== ") + title + "\n";
        auto stats = [&](const char* name, std::vector<double> v) {
            std::sort(v.begin(), v.end());
            double sum = 0;
            for (double x : v) sum += x;
            snprintf(buf, sizeof(buf), "  %-14s avg %6.2f ms   p95 %6.2f   max %6.2f\n", name, sum / v.size(), v[v.size() * 95 / 100], v.back());
            out += buf;
        };
        stats("change", work);
        stats("frame", frame);
        for (int i = 0; i < 12; ++i)
            if (parts[i] > 0.0005) {
                snprintf(buf, sizeof(buf), "    %-14s %6.2f ms/step\n", kParts[i], parts[i] / work.size());
                out += buf;
            }
        return out;
    };
    std::string out;
    DEVMODEW dm{};
    dm.dmSize = sizeof(dm);
    if (EnumDisplaySettingsW(monitor_.device.c_str(), ENUM_CURRENT_SETTINGS, &dm))
        out += "display " + std::to_string(dm.dmDisplayFrequency) + " Hz, window " + std::to_string((int)width_) + " x " +
               std::to_string((int)height_) + ", page " + pageId_ + "\n";
    double parts[12] = {};
    prof_ = parts;
    // 1. Прокрутка страницы до конца и обратно, 120 кадров
    {
        std::vector<double> work, frame;
        scroll_.setMax(contentH_ - height_);
        const float maxS = std::max(0.0f, scroll_.max());
        for (int i = 0; i < 120; ++i) {
            const double t0 = now();
            scroll_.jumpTo(maxS * (0.5f - 0.5f * std::cos(i / 120.0f * 2 * 3.14159265f)));
            const double t1 = now();
            draw();
            work.push_back(t1 - t0);
            frame.push_back(now() - t0);
        }
        out += report("scroll", work, frame, parts);
    }
    std::fill(parts, parts + 12, 0.0);
    // 2. Высота окна: +6 px за шаг, 60 шагов вниз и обратно
    {
        std::vector<double> work, frame;
        const RECT base = rect_;
        reserveForResize(true);
        draw();
        for (int i = 0; i < 120; ++i) {
            const double t0 = now();
            RECT r = base;
            r.bottom += (i < 60 ? i : 120 - i) * 6;
            setRect(r);
            const double t1 = now();
            draw();
            work.push_back(t1 - t0);
            frame.push_back(now() - t0);
        }
        out += report("resize", work, frame, parts);
        setRect(base);
        reserveForResize(false);
    }
    prof_ = nullptr;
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

void PrefsWindow::saveSnapshot(ID3D11Texture2D* windowTex) {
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

void PrefsWindow::setHeight(int h) {
    RECT r = rect_;
    r.bottom = r.top + std::max(h, (int)std::ceil(T().windowMinHeight * scale_));
    setRect(r);
}

void PrefsWindow::moveTo(int x, int y) {
    RECT r = rect_;
    OffsetRect(&r, x - r.left, y - r.top);
    setRect(r);
}

void PrefsWindow::renderShadow() {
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
    profAdd(10, t);
    QueryPerformanceCounter(&t);
    shadowSurface_.present();
    profAdd(11, t);
}

void PrefsWindow::drawShadow(ID2D1DeviceContext* d2d, ID2D1Image* target, D2D1_SIZE_U sz) {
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
    // Маска — по окну с полем, а не по всей поверхности: у перетаскивания края поверхность с запасом, размытие — по маске
    ComPtr<ID2D1Bitmap1> mask;
    D2D1_BITMAP_PROPERTIES1 props =
        D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    const D2D1_SIZE_U maskSize = D2D1::SizeU(std::min(sz.width, (UINT)std::ceil(width_ + 2 * m)), std::min(sz.height, (UINT)std::ceil(height_ + 2 * m)));
    if (shape && SUCCEEDED(d2d->CreateBitmap(maskSize, nullptr, 0, &props, &mask))) {
        d2d->SetTarget(mask.Get());
        d2d->Clear(D2D1::ColorF(0, 0, 0, 0));
        d2d->FillGeometry(shape.Get(), brush(Color{0, 0, 0, 1}));
        d2d->SetTarget(target);
        ComPtr<ID2D1Effect> sh;
        if (SUCCEEDED(d2d->CreateEffect(CLSID_D2D1Shadow, &sh))) {
            sh->SetInput(0, mask.Get());
            sh->SetValue(D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, radius / 2.5f);
            sh->SetValue(D2D1_SHADOW_PROP_COLOR, D2D1::Vector4F(0, 0, 0, opacity));
            d2d->DrawImage(sh.Get(), D2D1::Point2F(0, dy));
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
void PrefsWindow::drawEdgeFade(ID2D1DeviceContext* d2d, ID2D1Bitmap1* layer, RectF dst, float center, float scale, float tail, float sigma,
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

void PrefsWindow::drawChrome(ID2D1DeviceContext* d2d) {
    const auto& t = T();
    const PrefsColors& c = C();
    // Содержимое (слой) с эффектом края под панелью инструментов; слой — от края боковой панели
    const float colW = pt(t.sidebarInset + t.sidebarWidth);
    const RectF contentDst{colW, 0, width_ - colW, height_};
    {
        auto clip = makeContinuousRect(env_.dev->d2dFactory.Get(), D2D1::RectF(0, 0, width_, height_), pt(t.windowRadius),
                                       env_.cfg->theme().cornerExponent);
        ComPtr<ID2D1Layer> layer;
        d2d->CreateLayer(&layer);
        d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get()), layer.Get());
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
    drawToolbar(d2d);
    drawSidebar(d2d);
    // Кромка окна: светлая линия 1 px внутри (в тёмном — заметная, в светлом — едва). [M] несжатые снимки: по верху она
    // ярче (тёмное: 104 по верху, 86–89 по бокам и низу на фоне 45) — к концу верхних углов сходит к боковой
    if (auto rim = makeContinuousRect(env_.dev->d2dFactory.Get(),
                                      D2D1::RectF(pt(0.5f), pt(0.5f), width_ - pt(0.5f), height_ - pt(0.5f)), pt(t.windowRadius) - pt(0.5f),
                                      env_.cfg->theme().cornerExponent)) {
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
            d2d->DrawGeometry(rim.Get(), gb.Get(), std::max(1.0f, pt(t.windowRim)));
        else
            d2d->DrawGeometry(rim.Get(), brush(side), std::max(1.0f, pt(t.windowRim)));
    }
}

void PrefsWindow::drawSidebar(ID2D1DeviceContext* d2d) {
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
        if (clip && field && SUCCEEDED(env_.dev->d2dFactory->CreatePathGeometry(&listClip))) {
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
        drawEdgeFade(d2d, sideLayer_.Get(), sb, pt(t.searchTop + t.searchHeight / 2), pt(1), c.sideEdgeTail.a, pt(t.sideEdgeBlur),
                     (float)sideEdge_.value());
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

void PrefsWindow::drawSidebarList(ID2D1DeviceContext* d2d) {
    // Рисуется в слой размером с боковую панель: координаты — от её левого верхнего угла
    const auto& t = T();
    const PrefsColors& c = C();
    const float off = -std::round(sideScroll_.value());
    const bool scrollbar = sideContentH_ > height_ - pt(t.sidebarInset) * 2 + 1;
    const float right = pt(t.sidebarWidth) - (scrollbar ? pt(t.scrollbarInset + t.scrollbarWidth + 13) : pt(t.itemInset));
    const std::string curSide = sideOf ? sideOf(pageId_) : pageId_;
    const bool emphasized = active_ && sideFocus_ && !searchFocused_ && sheets_.empty();
    const float sheetFade = 1.0f - c.sidebarSheetFade.a * sheetShown();
    // [M] c-00.24.38/24.59: окно не в фокусе — все подписи (имя, подпись, выбранный пункт) одного бледного цвета,
    // значки и аватар вполовину прозрачнее, кружок с числом серый
    const bool dim = !active_;
    const float iconA = dim ? t.inactiveIconAlpha : 1.0f;
    for (const SideRow& sr : sideRows_) {
        const SideItem& it = side_[sr.item];
        RectF r{pt(t.itemInset), sr.rect.y + off, right - pt(t.itemInset), sr.rect.h};
        if (r.bottom() < 0 || r.y > height_) continue;
        const bool sel = it.id == curSide && it.style != SideItem::Style::Suggestion;
        if (sel) fillRound(d2d, r, pt(t.itemRadius), emphasized ? c.sidebarSelection : c.sidebarInactiveSelection);
        else if (pressSide_ == sr.item) fillRound(d2d, r, pt(t.itemRadius), withA(c.sidebarInactiveSelection, 0.7f));
        const float ia = sel ? 1.0f : sheetFade; // выбранный раздел под листом не бледнеет [M] s8
        const Color text = withA(dim ? c.sidebarTextInactive : sel && emphasized ? c.sidebarSelectionText : c.sidebarText, ia);
        const Color sub = withA(dim ? c.sidebarTextInactive : sel && emphasized ? withA(c.sidebarSelectionText, 0.75f) : c.sidebarSecondary, ia);
        if (it.style == SideItem::Style::Account) {
            const float a = pt(t.accountAvatar);
            drawIcon(d2d, it.icon, RectF{pt(t.itemIconX) - pt(1), r.cy() - a / 2, a, a}, ia * iconA);
            const Font name = font(t.accountNameSize, DWRITE_FONT_WEIGHT_SEMI_BOLD), subFont = font(t.accountSubSize);
            const float x = pt(t.accountTextX);
            design().drawText(d2d, name, it.title, D2D1::RectF(x, r.cy() - pt(17), r.right() - pt(6), r.cy() + pt(1)), brush(text));
            design().drawText(d2d, subFont, it.subtitle, D2D1::RectF(x, r.cy() + pt(1 + t.accountSubDy), r.right() - pt(6), r.cy() + pt(16 + t.accountSubDy)),
                              brush(sub));
            continue;
        }
        if (it.style == SideItem::Style::Suggestion) {
            // Предложение: текст в две строки без значка, справа — красный кружок с числом
            const Font f = font(t.itemTextSize);
            const float x = pt(t.itemInset) + pt(6);
            auto lay = wrapped(f, it.title, r.right() - x - pt(30), pt(t.itemLine));
            DWRITE_TEXT_METRICS m{};
            if (lay) lay->GetMetrics(&m);
            if (lay) d2d->DrawTextLayout(D2D1::Point2F(x, r.cy() - m.height / 2), lay.Get(), brush(text));
            if (!it.badge.empty()) {
                const float bs = pt(t.badgeSize);
                const RectF b{r.right() - pt(6) - bs, r.cy() - bs / 2, bs, bs};
                d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(b.cx(), b.cy()), bs / 2, bs / 2), brush(dim ? c.badgeInactive : c.badge));
                design().drawText(d2d, font(t.badgeTextSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Center), it.badge, toD2D(b),
                                  brush(dim ? c.sidebarTextInactive : c.badgeText));
            }
            continue;
        }
        const float ic = pt(t.itemIcon);
        drawIcon(d2d, it.icon, RectF{pt(t.itemIconX), r.cy() - ic / 2, ic, ic}, ia * iconA);
        const Font f = font(t.itemTextSize);
        const float x = pt(t.itemTextX), w = r.right() - x - pt(4);
        if (design().measure(f, it.title) > w + pt(2)) {
            auto lay = wrapped(f, it.title, w, pt(t.itemLine));
            DWRITE_TEXT_METRICS m{};
            if (lay) lay->GetMetrics(&m);
            if (lay) d2d->DrawTextLayout(D2D1::Point2F(x, r.cy() - m.height / 2), lay.Get(), brush(text));
        } else {
            design().drawText(d2d, f, it.title, D2D1::RectF(x, r.y, r.right() - pt(4), r.bottom()), brush(text));
        }
    }
    if (side_.empty() && searching_) {
        const Font f = font(t.itemTextSize, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
        design().drawText(d2d, f, L"Нет результатов", D2D1::RectF(0, pt(t.listTop), pt(t.sidebarWidth), pt(t.listTop + t.itemHeight)),
                          brush(c.sidebarSecondary));
    }
}

RectF PrefsWindow::navRect() const {
    const auto& t = env_.cfg->theme().prefs;
    // [M] в 8 от правого края плавающей боковой панели и 8 от верха окна
    return RectF{pt(t.sidebarInset + t.sidebarWidth + t.navX), pt(t.navY), pt(t.navWidth), pt(t.navHeight)};
}

void PrefsWindow::drawToolbar(ID2D1DeviceContext* d2d) {
    const auto& t = T();
    const PrefsColors& c = C();
    const RectF nav = navRect();
    // Капсула «‹ ›» — кнопка-стекло панели инструментов. Тень [M] несжатые снимки: широкая и едва заметная, от
    // прямоугольника меньше капсулы на spread, сдвинутого вниз; спадает как A·(1 − d/R)². Рисуется вложенными кольцами
    // ровно по одному уровню яркости фона (тоньше — округлится в ноль): граница кольца — где тень набирает пол-уровня.
    // Окно не в фокусе [M] c-00.24.38/24.59: капсула плоская — без тени и кромки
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
    const RectF b{nav.x, nav.y, nav.w / 2, nav.h}, f{nav.cx(), nav.y, nav.w / 2, nav.h};
    for (int dir : {-1, 1}) {
        const RectF& r = dir < 0 ? b : f;
        const bool can = dir < 0 ? !back_.empty() : !forward_.empty();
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
    // Заголовок панели (появляется, когда шапка уехала под панель инструментов)
    const float a = (float)clamp01(titleShown_.value());
    if (a > 0.01f && !pageData_.title.empty()) {
        const float x = nav.right() + pt(t.titleX);
        const Font title = font(t.titleSize, DWRITE_FONT_WEIGHT_BOLD);
        // Свой цвет заголовка [M] (светлее подписей содержимого); в окне не в фокусе бледнеет, как боковая панель —
        // и подзаголовок с ним (не снят — тем же цветом [≈])
        const Color titleC = active_ ? c.toolbarTitle : c.toolbarTitleInactive;
        const Color subC = active_ ? c.secondaryLabel : c.toolbarTitleInactive;
        if (pageData_.subtitle.empty()) {
            design().drawText(d2d, title, pageData_.title, D2D1::RectF(x, nav.y, width_ - pt(t.contentRight), nav.bottom()), brush(titleC, a));
        } else {
            // Заголовок в две строки [M] «Аккумулятор / 🔋 Полностью заряжен»
            design().drawText(d2d, title, pageData_.title, D2D1::RectF(x, nav.y - pt(1), width_ - pt(t.contentRight), nav.cy() + pt(2)),
                              brush(titleC, a));
            float sx = x;
            if (!pageData_.subtitleIcon.empty()) {
                design().drawSymbol(d2d, pageData_.subtitleIcon, D2D1::Point2F(sx + pt(8), nav.cy() + pt(9)), pt(10), brush(subC, a));
                sx += pt(19);
            }
            design().drawText(d2d, font(t.subtitleSize), pageData_.subtitle, D2D1::RectF(sx, nav.cy() + pt(2), width_ - pt(t.contentRight), nav.cy() + pt(16)),
                              brush(subC, a));
        }
    }
}

bool PrefsWindow::overlayScrollbars() const {
    // «Автоматически» у Mac — по устройству: с мышью полосы видны всегда, с одним трекпадом — при прокручивании.
    // На ПК мышь есть почти всегда — как «Всегда»; без мыши (планшет) — как «При прокручивании»
    const std::string m = env_.cfg->user("theme.prefs.scrollbars").str("auto");
    return m == "scrolling" || (m == "auto" && !GetSystemMetrics(SM_MOUSEPRESENT));
}

RectF PrefsWindow::sideScrollTrack() const {
    const auto& t = T();
    const RectF sb{pt(t.sidebarInset), pt(t.sidebarInset), pt(t.sidebarWidth), height_ - pt(t.sidebarInset) * 2};
    return RectF{sb.right() - pt(t.scrollbarInset + t.scrollbarWidth), sb.y + pt(t.sidebarScrollbarTop), pt(t.scrollbarWidth),
                 sb.h - pt(t.sidebarScrollbarTop + t.sidebarScrollbarBottom)};
}

RectF PrefsWindow::contentScrollTrack() const {
    const auto& t = T();
    const float top = heroLine_ >= 0 ? heroLine_ + pt(t.heroScrollbarGap) : pt(t.toolbarHeight + 8);
    return RectF{width_ - pt(t.scrollbarInset + t.scrollbarWidth), top, pt(t.scrollbarWidth), height_ - top - pt(t.scrollbarInset + 4)};
}

bool PrefsWindow::updateScrollbarHover() {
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

bool PrefsWindow::stepScrollbar(ScrollbarState& st, float value, bool can, bool dragging, double dt) {
    if (!overlayScrollbars()) {
        // Всегда видна и во всю ширину — без анимаций
        if (st.shown.target() != 1 || !st.shown.resting()) st.shown.snap(1);
        if (st.wide.target() != 1 || !st.wide.resting()) st.wide.snap(1);
        st.lastValue = value;
        return false;
    }
    const auto& mo = env_.cfg->motion().prefs;
    if (st.lastValue >= 0 && std::abs(value - st.lastValue) > 0.5f) st.lastActive = clock_;
    st.lastValue = value;
    if (st.hover || dragging) st.lastActive = clock_;
    const double left = mo.scrollbarHideDelay - (clock_ - st.lastActive);
    const bool want = can && left > 0;
    const bool wide = st.hover || dragging;
    if (st.shown.target() != (want ? 1 : 0)) st.shown.setTarget(want ? 1 : 0, want ? mo.scrollbarShow : mo.scrollbarHide);
    if (st.wide.target() != (wide ? 1 : 0)) st.wide.setTarget(wide ? 1 : 0, mo.scrollbarShow);
    bool anim = st.shown.step(dt);
    anim |= st.wide.step(dt);
    // Пора гаснуть — будильник, а не кадры вхолостую
    if (want && hwnd_) SetTimer(hwnd_, kScrollbarTimer, (UINT)std::ceil(left * 1000.0) + 15, nullptr);
    return anim;
}

void PrefsWindow::drawScrollbar(ID2D1DeviceContext* d2d, RectF track, float scroll, float maxScroll, float view, const ScrollbarState& st) {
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

bool PrefsWindow::pressScrollTrack(bool side, float x, float y) {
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

void PrefsWindow::drawContent(ID2D1DeviceContext* d2d) {
    // Рисуется в слой содержимого: x — от края боковой панели, y — от верха окна
    const auto& t = T();
    const PrefsColors& c = C();
    const float colW = pt(t.sidebarInset + t.sidebarWidth);
    const float off = -std::round(scroll_.value());
    const int pinned = pinnedCount();
    RowPainter rp(*this);
    // Группы [from, to): заголовки разделов, подложки, свои картинки, строки — то, что видно в [viewTop, viewBottom)
    auto drawGroups = [&](int from, int to, float viewTop, float viewBottom) {
        for (int g = from; g < to; ++g) {
            const Group& grp = pageData_.groups[g];
            const LaidGroup& lg = groups_[g];
            if (lg.titleRect.h > 0 && lg.titleRect.bottom() > viewTop && lg.titleRect.y < viewBottom) {
                float y = lg.titleRect.y;
                if (!grp.title.empty()) {
                    float tx = lg.titleRect.x + (grp.flush ? 0 : pt(t.rowInset));
                    // Символ перед заголовком — папка [M] s4
                    if (!grp.titleSymbol.empty()) {
                        design().drawSymbol(d2d, grp.titleSymbol, D2D1::Point2F(tx + pt(t.titleSymbolX), y + pt(t.sectionLine) / 2),
                                            pt(t.titleSymbolSize), brush(c.label));
                        tx += pt(t.titleSymbolGap);
                    }
                    design().drawText(d2d, font(t.sectionTitleSize, DWRITE_FONT_WEIGHT_SEMI_BOLD), grp.title,
                                      D2D1::RectF(tx, y, lg.titleRect.right(), y + pt(t.sectionLine)), brush(c.label));
                    if (const RectF lr = titleLinkRect(g); lr.w > 0)
                        design().drawText(d2d, font(t.descSize, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Trailing), grp.titleLink,
                                          D2D1::RectF(lg.titleRect.cx(), lr.y, lr.right(), lr.bottom()),
                                          brush(pressTitleLink_ == g ? c.label : c.secondaryLabel));
                    y += pt(t.sectionLine) + pt(t.descGap);
                }
                if (!grp.desc.empty())
                    if (auto lay = wrapped(font(t.descSize), grp.desc, lg.titleRect.w - pt(t.rowInset) * 2, pt(t.descLine)))
                        d2d->DrawTextLayout(D2D1::Point2F(lg.titleRect.x + pt(t.rowInset), y), lay.Get(), brush(c.secondaryLabel));
            }
            if (!grp.plain && lg.rect.h > 0 && lg.rect.bottom() > viewTop && lg.rect.y < viewBottom)
                fillRound(d2d, lg.rect, pt(t.groupRadius), c.groupBackground);
            if (grp.leadingDraw && lg.leading.h > 0 && lg.leading.bottom() > viewTop && lg.leading.y < viewBottom) {
                DrawCtx ctx{d2d, this, lg.leading, scale_};
                grp.leadingDraw(ctx);
            }
        }
        for (size_t i = 0; i < rows_.size(); ++i) {
            const LaidRow& lr = rows_[i];
            if (lr.group < from || lr.group >= to) continue;
            if (lr.rect.bottom() < viewTop - pt(2) || lr.rect.y > viewBottom) continue;
            const Group& grp = pageData_.groups[lr.group];
            const Row& r = grp.rows[lr.row];
            // [M] s6: таблица прямо под сегментами; [M] s8: таблица с «+ −» — тоже во всю ширину (её граница — своя)
            const bool fullList = r.kind == Kind::List && r.wide && (!r.title.empty() || r.add || r.remove);
            // [M] s4: строка сразу под списком («Показать все разрешения») — без линии
            const bool afterList = lr.row > 0 && grp.rows[lr.row - 1].kind == Kind::List && !(grp.rows[lr.row - 1].wide && !grp.rows[lr.row - 1].title.empty());
            if (!lr.first && !grp.plain && r.kind != Kind::Header && !fullList && !afterList) {
                const float sx = lr.rect.x + pt(t.separatorInset) + pt((float)r.indent * 30);
                d2d->FillRectangle(D2D1::RectF(sx, lr.rect.y - std::max(1.0f, std::round(pt(1))), lr.rect.right() - pt(t.separatorInset), lr.rect.y),
                                   brush(c.groupSeparator));
            }
            // Найденная поиском строка — мягкая подсветка цветом акцента, гаснет
            if (r.id == highlightRow_ && !r.id.empty()) {
                const float k = (float)clamp01(anim("highlight", 0).value());
                if (k > 0.01f) fillRound(d2d, lr.rect, pt(t.groupRadius) * 0.6f, withA(c.focusRing, k * 0.5f));
            }
            if (r.kind == Kind::Nav && r.enabled && (int)i == pressRow_ && hoverRow_ == pressRow_ && (r.action || !r.target.empty()) &&
                !grp.plain) {
                const LaidGroup& lg = groups_[lr.group];
                if (auto geo = makeContinuousRect(env_.dev->d2dFactory.Get(), toD2D(lg.rect), pt(t.groupRadius), env_.cfg->theme().cornerExponent)) {
                    ComPtr<ID2D1Layer> pl;
                    d2d->CreateLayer(&pl);
                    d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), geo.Get()), pl.Get());
                    d2d->FillRectangle(toD2D(lr.rect), brush(c.rowPressed));
                    d2d->PopLayer();
                }
            }
            ComPtr<ID2D1Layer> clipLayer;
            if (fullList && !grp.plain) {
                // Фон таблицы во всю ширину — внутри скругления группы
                const LaidGroup& lg = groups_[lr.group];
                if (auto geo = makeContinuousRect(env_.dev->d2dFactory.Get(), toD2D(lg.rect), pt(t.groupRadius), env_.cfg->theme().cornerExponent)) {
                    d2d->CreateLayer(&clipLayer);
                    d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), geo.Get()), clipLayer.Get());
                }
            }
            rp.draw(d2d, r, lr.rect, (int)i == hoverRow_ ? hoverPart_ : -1, (int)i == pressRow_ ? pressPart_ : -1, (int)i == hoverRow_);
            if (clipLayer) d2d->PopLayer();
        }
    };
    // Неподвижная шапка — без прокрутки; остальное — только под её линией
    if (pinned > 0) {
        d2d->SetTransform(D2D1::Matrix3x2F::Translation(-colW, 0));
        drawGroups(0, pinned, 0, height_);
        d2d->PushAxisAlignedClip(D2D1::RectF(colW, heroLine_ + std::max(1.0f, std::round(pt(1))), width_, height_), D2D1_ANTIALIAS_MODE_ALIASED);
    }
    d2d->SetTransform(D2D1::Matrix3x2F::Translation(-colW, off));
    drawGroups(pinned, (int)groups_.size(), scroll_.value(), scroll_.value() + height_);
    // Кнопки внизу справа и «?»
    if (!pageData_.buttons.empty() || pageData_.help) {
        float y = (groups_.empty() ? pt(t.contentTop) : groups_.back().rect.bottom()) + pt(t.footerTop);
        float x = width_ - pt(t.contentRight);
        if (pageData_.help) {
            const RectF h{x - pt(t.helpSize), y, pt(t.helpSize), pt(t.helpSize)};
            rp.drawHelp(d2d, h, pressFooter_ == 1000);
            x = h.x - pt(t.helpGap);
        }
        for (int i = (int)pageData_.buttons.size() - 1; i >= 0; --i) {
            const FooterButton& fb = pageData_.buttons[i];
            const float bw = rp.footerButtonWidth(fb);
            const RectF b{x - bw, y, bw, pt(t.buttonHeight)};
            if (fb.menu.empty()) {
                rp.drawButton(d2d, b, fb.title, pressFooter_ == i, true, false, hoverFooter_ == i);
            } else {
                // Кнопка-меню [M] s2: содержимое — от левого отступа, стрелка — у правого края; «···» — символ ellipsis
                rp.drawButton(d2d, b, {}, pressFooter_ == i, true, false, hoverFooter_ == i);
                const float lx = b.x + pt(t.buttonPadH);
                if (fb.title == L"···") {
                    const D2D1_SIZE_F es = design().symbolSize("ellipsis", pt(t.menuButtonEllipsis), DWRITE_FONT_WEIGHT_SEMI_BOLD);
                    design().drawSymbol(d2d, "ellipsis", D2D1::Point2F(lx + es.width / 2, b.cy()), pt(t.menuButtonEllipsis), brush(c.buttonText),
                                        DWRITE_FONT_WEIGHT_SEMI_BOLD);
                } else {
                    design().drawText(d2d, font(t.buttonTextSize), fb.title, D2D1::RectF(lx, b.y, b.right(), b.bottom()), brush(c.buttonText));
                }
                design().drawSymbol(d2d, "chevron.down", D2D1::Point2F(b.right() - pt(t.menuButtonChevronRight), b.cy()), pt(8),
                                    brush(c.buttonText), DWRITE_FONT_WEIGHT_BOLD);
            }
            x = b.x - pt(t.footerGap);
        }
    }
    if (pinned > 0) d2d->PopAxisAlignedClip();
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    // Полоса прокрутки содержимого — справа, во всю высоту под панелью инструментов (у страницы с шапкой — под линией).
    // Слой содержимого начинается у края боковой панели
    RectF track = contentScrollTrack();
    track.x -= colW;
    drawScrollbar(d2d, track, scroll_.value(), scroll_.max(), height_, contentBar_);
}

void PrefsWindow::requestSnapshot(std::wstring path, std::function<void()> done) {
    snapshotPath_ = std::move(path);
    snapshotDone_ = std::move(done);
    invalidate();
}

// ───────────────────────────── листы ─────────────────────────────

void PrefsWindow::showSheet(Sheet s) {
    auto st = std::make_unique<SheetState>();
    st->sheet = std::move(s);
    st->appear.setEpsilon(0.002);
    // [M] s2: лист и вуаль появляются сразу (response 0), иначе — пружиной
    if (env_.cfg->motion().prefs.sheetOpen.response <= 0.001) st->appear.snap(1);
    else st->appear.setTarget(1, env_.cfg->motion().prefs.sheetOpen);
    layoutSheet(*st);
    // [M] Лист с полем ввода (пароль сети, сообщение) — курсор сразу в первом поле: можно печатать без щелчка
    focusRow_.clear();
    for (const Group& g : st->sheet.groups)
        for (const Row& r : g.rows)
            if (r.kind == Kind::Field && r.enabled && focusRow_.empty()) {
                focusRow_ = r.id;
                fieldEdit_.reset(r.text ? r.text() : L"");
                fieldEdit_.setSecure(r.secure);
            }
    sheets_.push_back(std::move(st));
    searchFocused_ = false;
    updateBlink();
    invalidate();
}

void PrefsWindow::closeSheet() {
    for (auto it = sheets_.rbegin(); it != sheets_.rend(); ++it)
        if (!(*it)->closing) {
            (*it)->closing = true;
            (*it)->appear.setTarget(0, env_.cfg->motion().prefs.sheetClose);
            break;
        }
    if (!focusedField()) focusRow_.clear(); // поле было в закрытом листе
    if (drag_ == Drag::Text) drag_ = Drag::None;
    updateBlink();
    invalidate();
}

void PrefsWindow::layoutSheet(SheetState& s) {
    const auto& t = T();
    RowPainter rp(*this);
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
    s.groups.clear();
    s.rows.clear();
    for (size_t g = 0; g < s.sheet.groups.size(); ++g) {
        const Group& grp = s.sheet.groups[g];
        if (g > 0) y += pt(t.groupGap);
        LaidGroup lg;
        if (!grp.title.empty()) {
            lg.titleRect = RectF{pad, y, w - pad * 2, pt(t.sectionLine)};
            y += pt(t.sectionLine) + pt(t.sectionToGroup);
        }
        const float top = y;
        for (size_t r = 0; r < grp.rows.size(); ++r) {
            LaidRow lr;
            lr.group = (int)g;
            lr.row = (int)r;
            const float h = rp.height(grp.rows[r], w - pad * 2);
            lr.rect = RectF{pad, y, w - pad * 2, h};
            lr.first = r == 0;
            lr.last = r + 1 == grp.rows.size();
            lr.control = rp.control(grp.rows[r], lr.rect);
            s.rows.push_back(lr);
            y += h + (lr.last ? 0 : pt(1));
        }
        lg.rect = RectF{pad, top, w - pad * 2, y - top};
        s.groups.push_back(lg);
    }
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
        for (const auto& b : s.sheet.buttons) bw = std::max(bw, rp.buttonWidth(b.title));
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

float PrefsWindow::sheetShown() const {
    float a = 0;
    for (const auto& s : sheets_) a = std::max(a, (float)clamp01(s->appear.value()));
    return a;
}

void PrefsWindow::drawSheets(ID2D1DeviceContext* d2d) {
    const auto& t = T();
    const PrefsColors& c = C();
    RowPainter rp(*this);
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
            if (clip && side && SUCCEEDED(env_.dev->d2dFactory->CreatePathGeometry(&veil)) && SUCCEEDED(veil->Open(&sink))) {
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
        for (size_t g = 0; g < s.groups.size(); ++g) {
            const Group& grp = s.sheet.groups[g];
            if (!grp.title.empty())
                design().drawText(d2d, font(t.sectionTitleSize, DWRITE_FONT_WEIGHT_SEMI_BOLD), grp.title, toD2D(s.groups[g].titleRect), brush(c.label, a));
            if (!grp.plain) fillRound(d2d, s.groups[g].rect, pt(t.groupRadius), withA(c.groupBackground, a));
        }
        for (const LaidRow& lr : s.rows) {
            const Row& r = s.sheet.groups[lr.group].rows[lr.row];
            if (!lr.first && !s.sheet.groups[lr.group].plain)
                d2d->FillRectangle(D2D1::RectF(lr.rect.x + pt(t.separatorInset), lr.rect.y - pt(1), lr.rect.right() - pt(t.separatorInset), lr.rect.y),
                                   brush(c.groupSeparator, a));
            rp.draw(d2d, r, lr.rect, -1, -1, false);
        }
        if (!s.sheet.alert && !s.sheet.buttons.empty() && !s.buttons.empty()) {
            // Линия над кнопками [M] s2 — во всю ширину листа
            const float ly = s.buttons.front().y - pt(t.sheetButtonTop);
            d2d->FillRectangle(D2D1::RectF(0, ly - std::max(1.0f, std::round(pt(1))), w, ly), brush(c.sheetSeparator, a));
        }
        for (size_t i = 0; i < s.buttons.size() && i < s.sheet.buttons.size(); ++i) {
            const auto& b = s.sheet.buttons[i];
            const bool top = si + 1 == sheets_.size();
            rp.drawButton(d2d, s.buttons[i], b.title, top && pressSheetButton_ == (int)i, true, b.primary, top && hoverSheetButton_ == (int)i);
        }
        d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    }
}

// ───────────────────────────── такт ─────────────────────────────

bool PrefsWindow::tick(double dt) {
    clock_ += dt;
    retiredPages_.clear(); // кадр идёт из главного цикла — ни одна кнопка сейчас не выполняется
    bool anim = scroll_.step(dt);
    anim |= surface_.tickThemeFade(dt);
    if (!sample_.empty()) {
        sampleAge_+=std::clamp(dt,0.,0.05);
        if (sampleAge_>1.1) sample_.clear();
        anim=true;
    }
    anim |= sideScroll_.step(dt);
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
        const float k=float(appear_.value());
        if (appearAge_ >= (closing ? closeMotion_.duration : reopening_?m.openDuration:openMotion_.duration)) {
            appearing_ = Appear::None;
            if (closing) {
                closeNow();
                return false;
            }
            setAppearance(1, 1);
        } else if (closing) {
            const auto pose = closeMotion_.at(appearAge_, k);
            setAppearance(pose.scale, pose.opacity, pose.offsetY, pose.scaleY);
        } else if (reopening_) {
            const auto pose = reopenPose(reopenFrom_, k);
            setAppearance(pose.scale, pose.opacity, pose.offsetY, pose.scaleY);
        } else {
            const auto pose=openMotion_.at(appearAge_,k);
            setAppearance(pose.scale,pose.opacity,pose.offsetY,pose.scaleY);
        }
    }
    // Заголовок панели инструментов и эффект края — по прокрутке
    const auto& t = T();
    // У страницы с неподвижной шапкой содержимое уходит под её линию, а не под панель инструментов — края нет
    const bool scrolled = scroll_.value() > pt(1) && heroLine_ < 0;
    float headerBottom = pt(t.contentTop);
    if (!pageData_.groups.empty() && !pageData_.groups.front().rows.empty() &&
        pageData_.groups.front().rows.front().kind == Kind::Header && !rows_.empty())
        headerBottom = rows_.front().rect.y + pt(t.headerIconTop + t.headerIcon + t.headerTitleGap + t.headerTitleLine);
    const bool titleWanted = pageData_.toolbarTitleAlways || pageId_.find('/') != std::string::npos ||
                             scroll_.value() + pt(t.toolbarHeight) > headerBottom - pt(4) ||
                             pageData_.groups.empty() || pageData_.groups.front().rows.empty() ||
                             pageData_.groups.front().rows.front().kind != Kind::Header;
    if (titleShown_.target() != (titleWanted ? 1 : 0)) titleShown_.setTarget(titleWanted ? 1 : 0, env_.cfg->motion().prefs.edge);
    if (edgeShown_.target() != (scrolled ? 1 : 0)) edgeShown_.setTarget(scrolled ? 1 : 0, env_.cfg->motion().prefs.edge);
    const bool sideScrolled = sideScroll_.value() > pt(1);
    if (sideEdge_.target() != (sideScrolled ? 1 : 0)) sideEdge_.setTarget(sideScrolled ? 1 : 0, env_.cfg->motion().prefs.edge);
    if (!popupRowId_.empty() && (!env_.menus || env_.menus->depth() == 0)) {
        popupRowId_.clear();
        invalidate();
    }
    anim |= titleShown_.step(dt);
    anim |= edgeShown_.step(dt);
    anim |= sideEdge_.step(dt);
    anim |= stepScrollbar(sideBar_, sideScroll_.value(), sideScroll_.max() > 0, drag_ == Drag::ScrollSide, dt);
    anim |= stepScrollbar(contentBar_, scroll_.value(), scroll_.max() > 0, drag_ == Drag::ScrollContent, dt);
    for (auto& [k, s] : anims_) anim |= s.step(dt);
    bool ticking = false;
    for (auto it = sheets_.begin(); it != sheets_.end();) {
        anim |= (*it)->appear.step(dt);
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
    // Индикаторы ожидания крутятся, пока видны
    bool spinner = false;
    for (const Group& g : pageData_.groups)
        for (const Row& r : g.rows) spinner |= r.spinner;
    if (spinner) {
        anim = true;
        invalidate();
    }
    if (active_ != shadowActive_) shadowDirty_ = true;
    if (anim) dirty_ = true;
    return anim || dirty_;
}

// ───────────────────────────── попадания ─────────────────────────────

int PrefsWindow::trafficAt(float x, float y) const {
    const auto& t = T();
    for (int i = 0; i < 3; ++i) {
        const float cx = pt(t.sidebarInset + t.trafficX) + i * pt(t.trafficPitch), cy = pt(t.sidebarInset + t.trafficY);
        if (std::hypot(x - cx, y - cy) <= pt(t.trafficSize) * 0.5f + pt(3)) return i;
    }
    return -1;
}

int PrefsWindow::sideItemAt(float x, float y) const {
    const auto& t = T();
    const float sx = x - pt(t.sidebarInset), sy = y - pt(t.sidebarInset) + sideScroll_.value();
    if (y < pt(t.sidebarInset + t.listTop - 2) || sx < 0 || sx > pt(t.sidebarWidth)) return -1;
    for (const SideRow& r : sideRows_)
        if (sy >= r.rect.y && sy < r.rect.bottom()) return r.item;
    return -1;
}

bool PrefsWindow::inDragArea(float x, float y) const {
    const auto& t = T();
    // Окно тянется за панель инструментов (кроме кнопок) и за пустые места боковой панели над поиском
    if (y < pt(t.toolbarHeight) && x > pt(t.sidebarInset * 2 + t.sidebarWidth)) return true;
    if (x < pt(t.sidebarInset * 2 + t.sidebarWidth) && y < pt(t.sidebarInset + t.searchTop - 4)) return true;
    if (x < pt(t.sidebarInset) || y < pt(t.sidebarInset)) return true;
    return false;
}

int PrefsWindow::resizeEdgeAt(float x, float y) const {
    const float b = pt(T().resizeBorder);
    if (y >= height_ - b && x > pt(T().windowRadius) && x < width_ - pt(T().windowRadius)) return 1;
    if (y < b * 0.6f && x > pt(T().windowRadius) && x < width_ - pt(T().windowRadius)) return -1;
    return 0;
}

bool PrefsWindow::testFind(const std::string& rowId, RectF& out) {
    for (const LaidRow& lr : rows_) {
        const Row& r = pageData_.groups[lr.group].rows[lr.row];
        if (r.id == rowId) {
            out = RectF{lr.rect.x / scale_, (lr.rect.y - rowScroll(lr.group)) / scale_, lr.rect.w / scale_, lr.rect.h / scale_};
            return true;
        }
    }
    return false;
}

bool PrefsWindow::testSliderTrack(const std::string& rowId, float& x0, float& x1, float& cy) {
    for (const LaidRow& lr : rows_) {
        const Row& r = pageData_.groups[lr.group].rows[lr.row];
        if (r.id != rowId) continue;
        RowPainter rp(*this);
        const SliderTrack tr = rp.knobTrack(r, lr.rect, false);
        x0 = tr.knobX(0) / scale_, x1 = tr.knobX(1) / scale_;
        cy = (lr.control.cy() - rowScroll(lr.group)) / scale_;
        return true;
    }
    return false;
}

bool PrefsWindow::testFindControl(const std::string& rowId, RectF& out) {
    for (const LaidRow& lr : rows_) {
        const Row& r = pageData_.groups[lr.group].rows[lr.row];
        if (r.id == rowId) {
            out = RectF{lr.control.x / scale_, (lr.control.y - rowScroll(lr.group)) / scale_, lr.control.w / scale_, lr.control.h / scale_};
            return true;
        }
    }
    return false;
}

} // namespace tahoe::prefs
