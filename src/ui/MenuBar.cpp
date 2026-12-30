#include "platform/CaptureVisibility.h"
#include "ui/MenuBar.h"
#include "core/ImmersiveInsets.h"
#include "platform/SystemStats.h"
#include "core/Lang.h"
#include "core/DateText.h"
#include <cmath>
#include "core/Log.h"
#include "core/Stats.h"
#include "render/Draw2D.h"
#include "render/Snapshot.h"
#include "ui/MenuActions.h"
#include "ui/MenuController.h"

namespace tahoe {

namespace {
constexpr wchar_t kBarClass[] = L"TahoeShell.MenuBar";
constexpr UINT_PTR kTimerClock = 1;
constexpr UINT_PTR kTimerLuma = 2;   // отложенный замер яркости фона (замеры не чаще раза в kLumaIntervalMs)
constexpr UINT kLumaIntervalMs = 250;
}

// ───────────────────────────── окно ─────────────────────────────

void MenuBar::createWindow() {
    static bool registered = false;
    HINSTANCE inst = GetModuleHandleW(nullptr);
    if (!registered) {
        WNDCLASSEXW wc{sizeof(wc)};
        wc.lpfnWndProc = wndProc;
        wc.hInstance = inst;
        wc.lpszClassName = kBarClass;
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        RegisterClassExW(&wc);
        registered = true;
    }
    hwnd_ = CreateWindowExW(WS_EX_NOREDIRECTIONBITMAP | WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE, kBarClass,
                            L"TahoeShell Menu Bar", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, inst, this);
    capture::protect(hwnd_);
    BOOL noTransitions = TRUE;
    DwmSetWindowAttribute(hwnd_, DWMWA_TRANSITIONS_FORCEDISABLED, &noTransitions, sizeof(noTransitions));
}

LRESULT CALLBACK MenuBar::wndProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto self = reinterpret_cast<MenuBar*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self && self->hwnd_ == hwnd) return self->onMessage(msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT MenuBar::onMessage(UINT msg, WPARAM wp, LPARAM lp) {
    switch (msg) {
    case WM_DPICHANGED:
        if (env_.appWindow && LOWORD(wp) != monitor_.dpi) PostMessageW(env_.appWindow, WM_APP_MONITOR_DPI, 0, 0);
        return 0;
    case WM_NCHITTEST:
        // Над строкой — «Остров»: мышь ему, а не строке (окна одного потока — Windows спросит следующее под строкой)
        if (env_.passThrough && env_.passThrough(POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)})) return HTTRANSPARENT;
        break;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_LBUTTONDOWN:
    case WM_RBUTTONDOWN: {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ClientToScreen(hwnd_, &p);
        int idx = titleAt(p);
        if (idx >= 0) {
            env_.menus->openFromBar(this, idx);
            return 0;
        }
        float x = (float)GET_X_LPARAM(lp);
        for (auto& s : status_) {
            if (x < s.x || x >= s.x + s.w) continue;
            if (s.kind == Status::Tray) trayDown(s, msg == WM_RBUTTONDOWN, p);
            else onStatusClick(s, msg == WM_RBUTTONDOWN);
            break;
        }
        return 0;
    }
    case WM_LBUTTONUP:
    case WM_RBUTTONUP:
        // Отпускание — тому же значку трея (мышь захвачена при нажатии)
        if (trayPressUid_) trayUp(msg == WM_RBUTTONUP);
        return 0;
    case WM_MOUSEMOVE:
        // Курсор над строкой — выехавшая строка (автоскрытие) остаётся на месте
        if (!trackingLeave_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hwnd_, 0};
            trackingLeave_ = TrackMouseEvent(&tme) != FALSE;
        }
        if (!hovering_) {
            hovering_ = true;
            markDirty();
        }
        return 0;
    case WM_MOUSELEAVE:
        trackingLeave_ = false;
        hovering_ = false;
        markDirty();
        return 0;
    case WM_TIMER:
        if (wp == kTimerClock) {
            updateClock();
            scheduleClock();
        } else if (wp == kTimerLuma) {
            KillTimer(hwnd_, kTimerLuma);
            lumaMeasuredAt_ = GetTickCount64();
            measureBackground();
        }
        return 0;
    }
    return DefWindowProcW(hwnd_, msg, wp, lp);
}

bool MenuBar::create(const Env& env, const MonitorInfo& monitor, Backdrop* backdrop) {
    env_ = env;
    monitor_ = monitor;
    colorLayer_.setMonitor(*env.dev, *env.cfg, monitor.device);
    backdrop_ = backdrop;
    textTone_.setEpsilon(0.002);
    createWindow();
    env_.dev->d2d->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush_);
    env_.dev->d2d->CreateEffect(CLSID_D2D1Shadow, &shadow_);
    if (backdrop_) region_ = backdrop_->addRegion([this] {
        // Прозрачной строке фон нужен только для выбора цвета текста — перерисовка, только если он сменился.
        // Под живыми обоями фон меняется каждый кадр, а чтение с GPU останавливает конвейер — не чаще 4 раз в секунду.
        // Но последнее изменение терять нельзя: пока замер «остывает», ставим отложенный — иначе цвет застревал
        // от картинки-заглушки, когда захват рабочего стола приходил сразу за первым замером
        const ULONGLONG since = GetTickCount64() - lumaMeasuredAt_;
        if (since > kLumaIntervalMs) {
            lumaMeasuredAt_ = GetTickCount64();
            measureBackground();
        } else {
            SetTimer(hwnd_, kTimerLuma, (UINT)(kLumaIntervalMs - since) + 1, nullptr);
        }
        if (env_.cfg->theme().menuBar.glassBackground) markDirty();
    });
    if (backdrop_) stripRegion_ = backdrop_->addRegion([this] {
        // Верх окна под строкой сменился: пока строка его продолжает — перерисовать и решить цвет текста заново
        if (immersive_.target() < 0.5 && immersive_.value() < 0.001) return;
        markDirty();
        const ULONGLONG since = GetTickCount64() - lumaMeasuredAt_;
        if (since > kLumaIntervalMs) {
            lumaMeasuredAt_ = GetTickCount64();
            measureBackground();
        } else {
            SetTimer(hwnd_, kTimerLuma, (UINT)(kLumaIntervalMs - since) + 1, nullptr);
        }
    });
    appBar_.onFullscreen([this](bool fs) { setFullscreenHidden(fs); });
    applyConfig();
    updateClock();
    scheduleClock();
    if (autohideWanted()) hide_.snap(1.0); // «всегда скрывать» — стартуем спрятанной
    applyHide();
    return true;
}

void MenuBar::destroy() {
    appBar_.onFullscreen({}); // удаляемая строка не должна снова показать себя во время ABM_REMOVE
    appBar_.remove();
    if (backdrop_) {
        backdrop_->removeRegion(region_);
        backdrop_->removeRegion(stripRegion_);
    }
    region_ = stripRegion_ = -1;
    backdrop_ = nullptr;
    surface_.destroy();
    content_.Reset();
    if (hwnd_) DestroyWindow(hwnd_);
    hwnd_ = nullptr;
}

void MenuBar::positionWindow() {
    int monW = monitor_.rect.right - monitor_.rect.left;
    int h = (int)height_;
    SetWindowPos(hwnd_, HWND_TOPMOST, monitor_.rect.left, monitor_.rect.top, monW, h, SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    if (env_.raised) env_.raised(); // строка снова наверху — «Остров» поднимается над ней
    if (!surface_.hwnd()) surface_.create(*env_.dev, hwnd_, monW, h);
    else surface_.resize(monW, h);
    content_.Reset();
    env_.dev->d2d->CreateBitmap(D2D1::SizeU(monW, h), nullptr, 0,
                                D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
                                                        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                                &content_);
    if (backdrop_ && region_ >= 0) {
        backdrop_->setRegionRect(region_, RECT{0, 0, monW, h});
        // Полоса под строкой — только в «Погружении»: иначе окна у верха экрана захватывались бы зря
        if (stripRegion_ >= 0)
            backdrop_->setRegionRect(stripRegion_, env_.cfg->theme().immersive ? RECT{0, h, monW, h + stripHeight()} : RECT{});
        backdrop_->update();
    }
    // «Всегда скрывать» — место под строку не занимается: окна доходят до верха, выехавшая строка ложится поверх
    appBar_.reserve(ABE_TOP, monitor_.rect, env_.cfg->theme().menuBar.autohide == "always" ? 0 : h);
}

void MenuBar::applyConfig() {
    insetsMeasuredAt_ = 0;
    const auto& t = env_.cfg->theme();
    scale_ = env_.cfg->scaleFor(monitor_.scale);
    height_ = std::round(pt(t.menuBar.height));
    regular_ = design().font(t.menuBar.fontSize, scale_);
    bold_ = design().font(t.menuBar.fontSize, scale_, DWRITE_FONT_WEIGHT_BOLD);
    luma_.reset();
    positionWindow();
    measureBackground();
    updateClock(); // формат даты и язык часов могли смениться
    layoutDirty_ = true;
    markDirty();
}

void MenuBar::setFullscreenHidden(bool hidden) {
    if (hidden == fullscreenHidden_) return;
    fullscreenHidden_ = hidden;
    markDirty(); // что делать — решает tick() по режиму автоскрытия
}

void MenuBar::setCenterGap(float px) {
    if (px == centerGap_) return;
    centerGap_ = px;
    layoutDirty_ = true;
    markDirty();
}

void MenuBar::setDesktopActive(bool on) {
    if (on == desktopActive_) return;
    desktopActive_ = on;
    markDirty();
}

LONG MenuBar::stripHeight() const {
    const auto& mb = env_.cfg->theme().menuBar;
    return (LONG)std::ceil(monitor_.scale * (mb.immersiveSample + mb.immersiveRows)) + 1;
}

void MenuBar::freezeStrip() {
    stripFrozenSrv_.Reset();
    ID3D11Texture2D* src = backdrop_ && stripRegion_ >= 0 ? backdrop_->regionTexture(stripRegion_) : nullptr;
    if (!src) return;
    D3D11_TEXTURE2D_DESC d{}, fd{};
    src->GetDesc(&d);
    if (stripFrozen_) stripFrozen_->GetDesc(&fd);
    if (!stripFrozen_ || fd.Width != d.Width || fd.Height != d.Height || fd.Format != d.Format) {
        fd = {};
        fd.Width = d.Width;
        fd.Height = d.Height;
        fd.MipLevels = fd.ArraySize = 1;
        fd.Format = d.Format;
        fd.SampleDesc.Count = 1;
        fd.Usage = D3D11_USAGE_DEFAULT;
        fd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
        stripFrozen_.Reset();
        if (FAILED(env_.dev->d3d->CreateTexture2D(&fd, nullptr, &stripFrozen_))) return;
    }
    env_.dev->ctx->CopySubresourceRegion(stripFrozen_.Get(), 0, 0, 0, 0, src, 0, nullptr);
    env_.dev->d3d->CreateShaderResourceView(stripFrozen_.Get(), nullptr, &stripFrozenSrv_);
}

bool MenuBar::testStripColor(float rgb[3]) const {
    if (!backdrop_ || stripRegion_ < 0) return false;
    const SIZE s = backdrop_->regionSize(stripRegion_);
    return backdrop_->regionAverage(stripRegion_, RECT{0, 0, s.cx, s.cy}, rgb, 16);
}

RECT MenuBar::testStripRect() const {
    const LONG y = screenBottom();
    return RECT{monitor_.rect.left, y, monitor_.rect.right, y + stripHeight()};
}

void MenuBar::setImmersive(HWND source) {
    if (!env_.cfg->theme().immersive || stripRegion_ < 0) source = nullptr;
    const bool on = source != nullptr;
    const bool changed = source != stripWindow_;
    if (!changed && (!source || GetTickCount64() - insetsMeasuredAt_ < 250)) return;
    if (source) {
        insetsMeasuredAt_ = GetTickCount64();
        RECT bounds{}, buttons{};
        if (!GetWindowRect(source, &bounds) ||
            FAILED(DwmGetWindowAttribute(source, DWMWA_CAPTION_BUTTON_BOUNDS, &buttons, sizeof(buttons)))) buttons = {};
        const bool rtl = (GetWindowLongPtrW(source, GWL_EXSTYLE) & WS_EX_LAYOUTRTL) != 0;
        const auto pads = titleInsets(monitor_.rect, monitor_.scale, rtl, bounds, buttons, env_.cfg->theme().menuBar.caption);
        if (!changed && stripPadLeft_ == pads.left && stripPadRight_ == pads.right) return;
        stripPadLeft_ = pads.left;
        stripPadRight_ = pads.right;
        if (!changed) {
            markDirty();
            return;
        }
    }
    stripWindow_ = source;
    immersiveOn_ = on;
    TLOG("menubar: %s", on ? "continues the maximized window below" : "back over the wallpaper");
    // Уходит — гаснет с последним кадром окна: составной фон под строкой сейчас покажет уже то, что под окном, и строка
    // гасла бы полосами обоев. App зовёт это раньше, чем пересобирает фон
    if (!on && immersive_.value() > 0.001) freezeStrip();
    immersive_.setTarget(on ? 1.0 : 0.0, env_.cfg->motion().menu.barImmersive);
    lumaMeasuredAt_ = GetTickCount64();
    measureBackground(); // цвет текста — сразу по новому фону: меняется вместе с ним
    markDirty();
}

void MenuBar::edgeHover(bool on) {
    if (on == edgeHover_) return;
    edgeHover_ = on;
    edgeTime_ = 0;
    markDirty();
}

bool MenuBar::autohideWanted() const {
    const std::string& m = env_.cfg->theme().menuBar.autohide;
    if (m == "always") return true;
    if (m == "desktop") return desktopActive_;
    if (m == "fullscreen") return fullscreenHidden_;
    return false;
}

void MenuBar::applyHide() {
    const float off = std::round(-(float)hide_.value() * height_);
    if (off != appliedOffset_) {
        appliedOffset_ = off;
        surface_.setOffset(0, off);
    }
    // Уехавшая строка не должна ловить клики у верхнего края — окно прячется целиком
    const bool visible = hide_.value() < 0.995 || hide_.target() < 0.5;
    if (hwnd_ && visible != (IsWindowVisible(hwnd_) != FALSE)) {
        ShowWindow(hwnd_, visible ? SW_SHOWNOACTIVATE : SW_HIDE);
        if (visible) dirty_ = true;
    }
}

void MenuBar::markDirty() {
    dirty_ = true;
    if (env_.requestFrame) env_.requestFrame();
}

// ───────────────────────────── содержимое ─────────────────────────────

void MenuBar::setTitles(std::vector<MenuTitle> titles) {
    titles_ = std::move(titles);
    // Логотип — символ apple.logo из SF Pro; без шрифтов Apple — нейтральный значок
    for (auto& t : titles_)
        if (t.logo && !design().hasSymbols()) t.title = L"❖";
    if (openIndex_ >= (int)titles_.size()) openIndex_ = -1;
    layoutDirty_ = true;
    markDirty();
}

std::vector<MenuItem> MenuBar::buildMenu(int index) {
    if (index < 0 || index >= (int)titles_.size() || !titles_[index].build) return {};
    return titles_[index].build();
}

void MenuBar::setOpenIndex(int index) {
    if (index == openIndex_) return;
    openIndex_ = index;
    markDirty();
}

void MenuBar::updateClock() {
    SYSTEMTIME st;
    GetLocalTime(&st);
    wchar_t time[32] = {};
    const auto& mb = env_.cfg->theme().menuBar;
    const std::wstring date = mb.dateFormat.empty() ? std::wstring{} : formatDate(st, menuBarDateFormat(mb.dateFormat), mb.dateLocale);
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, time, (int)std::size(time));
    std::wstring text = date.empty() ? std::wstring(time) : date + L"  " + time;
    if (!text.empty()) text[0] = towupper(text[0]);
    if (text != clockText_) {
        clockText_ = text;
        layoutDirty_ = true;
        markDirty();
    }
}

void MenuBar::scheduleClock() {
    // Будим себя ровно к смене минуты, а не опросом
    SYSTEMTIME st;
    GetLocalTime(&st);
    UINT ms = (60 - st.wSecond) * 1000 - st.wMilliseconds + 20;
    SetTimer(hwnd_, kTimerClock, ms, nullptr);
}

void MenuBar::setPrivacy(bool mic, bool camera) {
    if (micActive_ == mic && cameraActive_ == camera) return;
    micActive_ = mic;
    cameraActive_ = camera;
    markDirty();
}

void MenuBar::setKeyboardLayout(const std::wstring& label) {
    if (keyboardLayout_ == label) return;
    keyboardLayout_ = label;
    layoutDirty_ = true;
    markDirty();
}

bool MenuBar::hasStatus(Status kind) const {
    return std::any_of(status_.begin(), status_.end(), [kind](const StatusSlot& s) { return s.kind == kind; });
}

RECT MenuBar::statusScreenRect(Status kind) const {
    for (auto& s : status_)
        if (s.kind == kind)
            return RECT{monitor_.rect.left + (LONG)s.x, monitor_.rect.top, monitor_.rect.left + (LONG)(s.x + s.w),
                        monitor_.rect.top + (LONG)height_};
    return RECT{monitor_.rect.right - 60, monitor_.rect.top, monitor_.rect.right, monitor_.rect.top + (LONG)height_};
}

RECT MenuBar::controlScreenRect(ControlId id) const {
    for (auto& s : status_)
        if (s.kind == Status::Control && s.control == id)
            return RECT{monitor_.rect.left + (LONG)s.x, monitor_.rect.top, monitor_.rect.left + (LONG)(s.x + s.w),
                        monitor_.rect.top + (LONG)height_};
    return statusScreenRect(Status::ControlCenter);
}

void MenuBar::controlsChanged() {
    layoutDirty_ = true;
    markDirty();
}

void MenuBar::setStatusActive(Status kind, bool active) {
    bool& flag = kind == Status::TrayMore ? trayMoreActive_ : ccActive_;
    if ((kind == Status::ControlCenter || kind == Status::TrayMore) && flag != active) {
        flag = active;
        markDirty();
    }
}

namespace {
// «Система» в строке меню [≈] (как компактный вид iStat Menus на Mac): по столбику на процессор и видеокарту — сверху
// мелкая подпись «ЦП», под ней «5 % 41°». widest — самые широкие числа: по ним ширина столбика, чтобы соседние значки
// не прыгали при каждом замере
struct StatsBlock {
    std::wstring label, value, widest;
};
std::vector<StatsBlock> statsBlocks(const SystemStatsSample& s) {
    std::vector<StatsBlock> out;
    auto block = [&](const wchar_t* label, float load, float temp) {
        StatsBlock b{lang::tr(label), statsLoad(load), statsLoad(1.0f)};
        if (temp >= 0) {
            b.value += L" " + statsTemp(temp);
            b.widest += L" " + statsTemp(100);
        }
        out.push_back(std::move(b));
    };
    block(L"ЦП", s.cpuLoad, s.cpuTemp);
    if (s.gpuLoad >= 0 || s.gpuTemp >= 0) block(L"ГП", s.gpuLoad, s.gpuTemp);
    return out;
}
// Что видно (key) и от чего зависит ширина места (widthKey): перерисовка — по первому, новая раскладка — по второму
std::wstring statsKey(const SystemStatsSample& s, bool widthOnly) {
    std::wstring k;
    for (const StatsBlock& b : statsBlocks(s)) k += b.label + L"|" + (widthOnly ? b.widest : b.value) + L";";
    return k;
}
// Строка по середине cx и базовой линии baseline (px)
void textCentered(ID2D1DeviceContext* d2d, const Font& f, const std::wstring& t, float cx, float baseline, ID2D1Brush* brush) {
    const float box = 1000;
    auto lay = design().layoutRaw(f, t, box, f.lineHeight * 2);
    if (!lay) return;
    lay->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
    DWRITE_LINE_METRICS lm{};
    UINT32 lines = 0;
    lay->GetLineMetrics(&lm, 1, &lines);
    DWRITE_TEXT_METRICS tm{};
    lay->GetMetrics(&tm);
    d2d->DrawTextLayout(D2D1::Point2F(cx - box / 2, baseline - (tm.top + lm.baseline)), lay.Get(), brush);
}
} // namespace

void MenuBar::statsChanged() {
    if (!env_.controls || !env_.controls->services().stats) return;
    const SystemStatsSample smp = env_.controls->services().stats->sample();
    const std::wstring t = statsKey(smp, false);
    if (t == statsText_) return;
    statsText_ = t;
    // Ширина места та же (по самым широким числам) — только перерисовать; сменилась (датчик появился) — разложить заново
    if (statsKey(smp, true) != statsWidthKey_) layoutDirty_ = true;
    markDirty();
}

float MenuBar::statsWidth(const SystemStatsSample& s) {
    const auto& st = env_.cfg->theme().controlCenter.stats;
    Font lf = design().font(st.menuLabelSize, scale_, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    Font vf = design().font(st.menuValueSize, scale_, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    float w = 0;
    const std::vector<StatsBlock> blocks = statsBlocks(s);
    for (const StatsBlock& b : blocks) w += std::max(design().measureRaw(lf, b.label), design().measureRaw(vf, b.widest));
    if (blocks.size() > 1) w += pt(st.menuGap) * (float)(blocks.size() - 1);
    return std::ceil(w);
}

void MenuBar::setControlActive(ControlId id) {
    if (controlActive_ == id) return;
    controlActive_ = id;
    markDirty();
}

void MenuBar::setTrayActive(uint64_t uid) {
    if (trayActive_ == uid) return;
    trayActive_ = uid;
    markDirty();
}

void MenuBar::trayChanged() {
    // Убираем картинки значков, которых больше нет или которые поменялись
    if (env_.tray) {
        std::unordered_map<uint64_t, ComPtr<ID2D1Bitmap>> keep;
        std::unordered_map<uint64_t, TrayIconKind> kinds;
        for (auto& i : env_.tray->icons()) {
            for (uint64_t v = 0; v < 6; ++v) {
                auto it = trayBitmaps_.find(i.serial << 3 | v);
                if (it != trayBitmaps_.end()) keep.emplace(it->first, it->second);
            }
            // Вид значка — тоже только для нынешних картинок: значки с анимацией меняют serial каждый кадр, и прежде этот
            // список рос, пока работала оболочка
            if (auto k = trayKinds_.find(i.serial); k != trayKinds_.end()) kinds.emplace(k->first, k->second);
        }
        trayBitmaps_.swap(keep);
        trayKinds_.swap(kinds);
    }
    layoutDirty_ = true;
    markDirty();
}

ID2D1Bitmap* MenuBar::trayBitmap(const TrayIcon& icon, TrayIconStyle style) {
    const uint64_t key = icon.serial << 3 | (uint64_t)style;
    auto it = trayBitmaps_.find(key);
    if (it != trayBitmaps_.end()) return it->second.Get();
    ComPtr<ID2D1Bitmap> bmp = makeTrayIconBitmap(*env_.dev, icon.icon, style, env_.cfg->theme().menuBar.trayDetail);
    trayBitmaps_[key] = bmp;
    return bmp.Get();
}

POINT MenuBar::trayAnchor(const StatusSlot& slot) const {
    return POINT{monitor_.rect.left + (LONG)(slot.x + slot.w * 0.5f), monitor_.rect.top + (LONG)height_};
}

void MenuBar::trayDown(const StatusSlot& slot, bool right, POINT screen) {
    const TrayIcon* icon = env_.tray ? env_.tray->find(slot.trayUid) : nullptr;
    if (!icon) return;
    trayPressUid_ = icon->uid;
    // Отпускание придёт сюда, даже если кнопку отпустят уже за пределами строки
    SetCapture(hwnd_);
    trayPressUnpin_ = !right && GetKeyState(VK_CONTROL) < 0;
    if (trayPressUnpin_) return;
    if (env_.onTrayPress) {
        const RECT r{monitor_.rect.left + (LONG)slot.x, monitor_.rect.top, monitor_.rect.left + (LONG)(slot.x + slot.w),
                     monitor_.rect.top + (LONG)height_};
        env_.onTrayPress(this, *icon, right, r);
    }
    if (right) {
        env_.tray->mouse(*icon, WM_RBUTTONDOWN, trayAnchor(slot));
        return;
    }
    // Второе нажатие на тот же значок вскоре после первого — двойной клик, как у панели задач Windows
    const ULONGLONG now = GetTickCount64();
    const bool dbl = icon->uid == trayLastDownUid_ && now - trayLastDownAt_ <= GetDoubleClickTime() &&
                     std::abs(screen.x - trayLastDownPt_.x) <= GetSystemMetrics(SM_CXDOUBLECLK) / 2 &&
                     std::abs(screen.y - trayLastDownPt_.y) <= GetSystemMetrics(SM_CYDOUBLECLK) / 2;
    env_.tray->mouse(*icon, dbl ? WM_LBUTTONDBLCLK : WM_LBUTTONDOWN, trayAnchor(slot));
    trayLastDownUid_ = dbl ? 0 : icon->uid; // третье нажатие — снова одиночное
    trayLastDownAt_ = now;
    trayLastDownPt_ = screen;
}

void MenuBar::trayUp(bool right) {
    const uint64_t uid = trayPressUid_;
    const bool unpin = trayPressUnpin_;
    trayPressUid_ = 0;
    trayPressUnpin_ = false;
    if (GetCapture() == hwnd_) ReleaseCapture();
    const TrayIcon* icon = env_.tray ? env_.tray->find(uid) : nullptr;
    if (!icon) return;
    for (const auto& s : status_) {
        if (s.kind != Status::Tray || s.trayUid != uid) continue;
        if (unpin) {
            if (env_.onTrayUnpin) env_.onTrayUnpin(*icon);
        } else {
            env_.tray->mouse(*icon, right ? WM_RBUTTONUP : WM_LBUTTONUP, trayAnchor(s));
            if (env_.onTrayRelease) env_.onTrayRelease(*icon, right);
        }
        return;
    }
}

void MenuBar::onStatusClick(const StatusSlot& slot, bool right) {
    // Пока своих Spotlight и Пункта управления нет — открываем ближайшие аналоги Windows
    switch (slot.kind) {
    case Status::Tray: break;
    case Status::Keyboard:
        if (env_.onKeyboardLayout) env_.onKeyboardLayout(this);
        break;
    case Status::TrayMore:
        if (env_.onTrayMore) env_.onTrayMore(this);
        break;
    case Status::Spotlight:
        if (env_.onSpotlight) env_.onSpotlight();
        else sendKeys(parseKeys(L"Win+S"));
        break;
    case Status::ControlCenter:
        if (env_.onControlCenter) env_.onControlCenter(this);
        else sendKeys(parseKeys(L"Win+A"));
        break;
    case Status::Clock: sendKeys(parseKeys(L"Win+N")); break;
    case Status::Control: {
        const RECT r{monitor_.rect.left + (LONG)slot.x, monitor_.rect.top, monitor_.rect.left + (LONG)(slot.x + slot.w),
                     monitor_.rect.top + (LONG)height_};
        if (right) {
            if (env_.onControlMenu) env_.onControlMenu(this, slot.control, POINT{r.left, r.bottom});
        } else if (env_.onControl) {
            env_.onControl(this, slot.control, r);
        }
        break;
    }
    }
}

void MenuBar::measureBackground() {
    if (luma_.pending()) {
        lumaAgain_ = true;
        return;
    }
    // Над развёрнутым окном («Погружение») фон строки — верх окна: текст — по нему
    const int region = immersive_.target() > 0.5 ? stripRegion_ : region_;
    ID3D11Texture2D* tex = backdrop_ && region >= 0 ? backdrop_->regionTexture(region) : nullptr;
    if (!tex) return;
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    // Уровень mip, где высота области — 1 пиксель: средние цвета узких столбиков
    UINT level = 0;
    while ((d.Height >> level) > 1 && level + 1 < d.MipLevels) ++level;
    const UINT w = std::max(1u, d.Width >> level);
    if (!luma_.copy(*env_.dev, tex, level, D3D11_BOX{0, 0, 0, w, 1, 1})) return;
    ++g_stats.lumaReads;
    pollLuma();
    if (luma_.pending() && env_.requestFrame) env_.requestFrame(); // ответ — в tick следующих кадров
}

void MenuBar::pollLuma() {
    double luma = -1;
    const bool done = luma_.read(*env_.dev, [&luma](const uint8_t* px, UINT, UINT w, UINT) {
        double sum = 0;
        for (UINT x = 0; x < w; ++x) sum += (0.0722 * px[x * 4] + 0.7152 * px[x * 4 + 1] + 0.2126 * px[x * 4 + 2]) / 255.0;
        luma = sum / w;
    });
    if (!done && luma_.pending()) return;
    if (luma >= 0) applyLuma(luma);
    if (lumaAgain_) {
        lumaAgain_ = false;
        measureBackground();
    }
}

void MenuBar::applyLuma(double luma) {
    const auto& mb = env_.cfg->theme().menuBar;
    bool dark = darkText_;
    // Гистерезис держит цвет, пока фон меняется чуть-чуть (окна под строкой); при большом скачке (смена обоев,
    // первый замер) решаем заново по середине между порогами, иначе цвет «залипает» от прежних обоев
    if (lastLuma_ < 0 || std::abs(luma - lastLuma_) > mb.textToneJump) dark = luma > (mb.darkTextAbove + mb.lightTextBelow) * 0.5;
    else if (luma > mb.darkTextAbove) dark = true;
    else if (luma < mb.lightTextBelow) dark = false;
    if (lastLuma_ < 0 || dark != darkText_) TLOG("menubar: backdrop luma %.3f -> %s text", luma, dark ? "dark" : "light");
    lastLuma_ = luma;
    if (dark != darkText_ || textTone_.target() != (dark ? 1.0 : 0.0)) {
        darkText_ = dark;
        textTone_.setTarget(dark ? 1.0 : 0.0, env_.cfg->motion().menu.barTextColor);
        markDirty();
    }
}

void MenuBar::layout() {
    layoutDirty_ = false;
    const auto& mb = env_.cfg->theme().menuBar;
    const float W = (float)surface_.width(), H = height_;
    const float pad = pt(mb.itemPaddingH);
    // Вырез «Острова»: на него не заходят ни значки, ни заголовки — как у MacBook, перепрыгивают на другую сторону
    const float gapLeft = (W - centerGap_) * 0.5f, gapRight = gapLeft + centerGap_;

    // Справа налево: часы, Пункт управления, Spotlight. Ширина места = «чернила» значка + поля
    status_.clear();
    float right = W - pt(mb.rightInset);
    auto addStatus = [&](Status kind, float contentW, ComPtr<IDWriteTextLayout> layout) {
        StatusSlot s;
        s.kind = kind;
        // Постоянное поле для меток даже при ручном уменьшении расстояния между значками.
        const float padding = kind == Status::ControlCenter && mb.showPrivacy ? std::max(10.0f, mb.statusSpacing) : mb.statusSpacing;
        s.w = contentW + pt(padding) * 2;
        if (centerGap_ > 0 && right > gapLeft && right - s.w < gapRight) right = gapLeft;
        s.x = right - s.w;
        s.layout = layout;
        right = s.x;
        status_.push_back(s);
    };
    capY_ = design().capCenter(regular_, H);
    auto clock = design().layout(regular_, clockText_, 2000, H);
    addStatus(Status::Clock, design().measure(regular_, clockText_), clock);
    addStatus(Status::ControlCenter, design().symbolSize("switch.2", pt(mb.controlCenterSymbol)).width, nullptr);
    if (mb.showSpotlight) addStatus(Status::Spotlight, design().symbolSize("magnifyingglass", pt(mb.spotlightSymbol)).width, nullptr);
    // Элементы управления, добавленные из галереи («Добавить в строку меню»): левее Spotlight, первый — правее
    if (env_.controls)
        for (const std::string& key : mb.controls) {
            const ControlInfo* info = controlInfo(key);
            if (!info) continue;
            // «Показывать во время использования» (по умолчанию у тех, у кого он есть) — только пока используется
            const auto mode = mb.controlModes.find(key);
            const bool whenActive = Controls::hasActiveMode(info->id) && (mode == mb.controlModes.end() || mode->second != "always");
            if (whenActive && !env_.controls->inUse(info->id)) continue;
            if (info->id == ControlId::SystemStats && env_.controls->services().stats) {
                // Столбики текста вместо символа: место — по самым широким числам
                const SystemStatsSample smp = env_.controls->services().stats->sample();
                statsText_ = statsKey(smp, false);
                statsWidthKey_ = statsKey(smp, true);
                addStatus(Status::Control, statsWidth(smp), nullptr);
                status_.back().control = info->id;
                continue;
            }
            const std::string sym = env_.controls->symbol(info->id);
            const float w = info->id == ControlId::Bluetooth ? pt(mb.controlSymbol) * 0.7f
                                                             : design().symbolSize(sym, pt(mb.controlSymbol), DWRITE_FONT_WEIGHT_MEDIUM).width;
            addStatus(Status::Control, std::max(w, pt(mb.controlSymbol) * 0.6f), nullptr);
            status_.back().control = info->id;
        }
    if (mb.showKeyboardLayout && !keyboardLayout_.empty()) {
        // Одинаковый шаг для RU и EN: закреплённые слева значки не прыгают при наборе.
        const Font font = design().font(mb.fontSize, scale_, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Center);
        const float w = std::ceil(std::max({design().measureRaw(font, L"RU"), design().measureRaw(font, L"EN"),
                                            design().measureRaw(font, keyboardLayout_)}));
        addStatus(Status::Keyboard, w, design().layoutRaw(font, keyboardLayout_, w, H));
    }
    if (env_.tray) {
        // Значки приложений: первый добавленный — правее, новые появляются слева (как в macOS)
        const auto& icons = env_.tray->icons();
        for (size_t i = 0; i < icons.size(); ++i) {
            if (!icons[i].shown()) continue;
            if (env_.isTrayPinned && !env_.isTrayPinned(icons[i])) continue; // спрятан в окно трея
            addStatus(Status::Tray, pt(mb.trayIconSize), nullptr);
            status_.back().trayUid = icons[i].uid;
        }
        // Шеврон окна трея — левее закреплённых значков; есть всегда, чтобы можно было закрепить новые
        if (env_.onTrayMore)
            addStatus(Status::TrayMore, design().symbolSize("chevron.down", pt(env_.cfg->theme().trayPopup.chevronSymbol)).width, nullptr);
    }
    // Слева направо: логотип, имя приложения, меню. Не помещающиеся заголовки скрываются.
    slots_.assign(titles_.size(), Slot{});
    float x = pt(mb.leftInset);
    for (size_t i = 0; i < titles_.size(); ++i) {
        auto& t = titles_[i];
        const Font& f = t.bold ? bold_ : regular_;
        // Заголовки уже на нужном языке: имя программы, переведённые меню (MenuProvider, lang::trc), меню самой программы
        auto l = design().layoutRaw(f, t.title, 2000, H);
        if (!l) continue;
        float content = t.logo && design().hasSymbols() ? design().symbolSize("apple.logo", pt(mb.logoFontSize)).width
                                                       : design().measureRaw(f, t.title);
        float w = content + pad * 2;
        if (centerGap_ > 0 && x < gapRight && x + w > gapLeft) x = gapRight;
        if (x + w > right - pt(16)) break;
        slots_[i].x = x;
        slots_[i].w = w;
        slots_[i].layout = l;
        x += w;
    }
}

int MenuBar::titleAt(POINT screen) const {
    if (screen.y < monitor_.rect.top || screen.y >= monitor_.rect.top + (LONG)height_) return -1;
    float x = (float)(screen.x - monitor_.rect.left);
    for (size_t i = 0; i < slots_.size(); ++i)
        if (slots_[i].layout && x >= slots_[i].x && x < slots_[i].x + slots_[i].w) return (int)i;
    return -1;
}

RECT MenuBar::titleScreenRect(int index) const {
    if (index < 0 || index >= (int)slots_.size()) return RECT{};
    const auto& s = slots_[index];
    return RECT{monitor_.rect.left + (LONG)s.x, monitor_.rect.top, monitor_.rect.left + (LONG)(s.x + s.w),
                monitor_.rect.top + (LONG)height_};
}

// ───────────────────────────── кадр ─────────────────────────────

bool MenuBar::tick(double dt) {
    bool anim = textTone_.step(dt);
    if (luma_.pending()) {
        pollLuma();
        anim |= luma_.pending(); // ещё в пути — следующий кадр нужен
    }
    if (immersive_.step(dt)) anim = true;
    if (anim) dirty_ = true;
    // Автоскрытие [≈] macOS 26: упёрся в верхний край — через showDelay строка выезжает; пока курсор на ней, открыто её
    // меню или окно от её значка — стоит; ушёл — через hideDelay уезжает
    const auto& mo = env_.cfg->motion().menu;
    bool showNow = true;
    if (autohideWanted()) {
        const bool menuOpen = env_.menus && env_.menus->tracking() && env_.menus->bar() == this;
        if (hide_.target() > 0.5) {
            showNow = false;
            if (edgeHover_ || menuOpen) {
                edgeTime_ += dt;
                if (edgeTime_ >= mo.barShowDelay || menuOpen) showNow = true;
                else anim = true;
            }
        } else {
            POINT c{};
            RECT wr{};
            if (hovering_ && GetCursorPos(&c) && GetWindowRect(hwnd_, &wr) && !PtInRect(&wr, c)) hovering_ = false;
            if (hovering_ || edgeHover_ || menuOpen || ccActive_ || trayMoreActive_ || controlActive_ != ControlId::None) {
                leaveTime_ = 0;
            } else {
                leaveTime_ += dt;
                if (leaveTime_ >= mo.barHideDelay) showNow = false;
                else anim = true;
            }
        }
    }
    const double target = showNow ? 0.0 : 1.0;
    if (hide_.target() != target) {
        hide_.setTarget(target, mo.barSlide);
        edgeTime_ = leaveTime_ = 0;
    }
    if (hide_.step(dt)) anim = true;
    applyHide();
    return anim;
}

void MenuBar::drawStatusIcon(ID2D1DeviceContext* d2d, const StatusSlot& s, ID2D1Brush* brush) {
    const auto& mb = env_.cfg->theme().menuBar;
    const float cx = s.x + s.w * 0.5f, cy = capY_; // символы — по середине заглавных букв текста, как в macOS
    if (s.kind == Status::Spotlight) {
        design().drawSymbol(d2d, "magnifyingglass", D2D1::Point2F(cx, cy), pt(mb.spotlightSymbol), brush, DWRITE_FONT_WEIGHT_MEDIUM);
    } else if (s.kind == Status::Tray) {
        const TrayIcon* icon = env_.tray ? env_.tray->find(s.trayUid) : nullptr;
        if (!icon) return;
        // В цветном режиме одноцветные значки (белый рисунок под тёмную панель Windows) всё равно красим цветом
        // текста — как «шаблоны» строки меню macOS; с цветной меткой — бесцветное цветом текста, метка как есть;
        // цветные остаются цветными
        TrayIconKind kind = mb.trayMonochrome ? TrayIconKind::Mono : TrayIconKind::Color;
        if (!mb.trayMonochrome && mb.trayTemplateMono) {
            auto it = trayKinds_.find(icon->serial);
            if (it == trayKinds_.end()) it = trayKinds_.emplace(icon->serial, trayIconKind(*env_.dev, icon->icon)).first;
            kind = it->second;
        }
        const bool mono = kind == TrayIconKind::Mono;
        const bool darkText = textTone_.value() > 0.5;
        const float sz = pt(mb.trayIconSize);
        const D2D1_RECT_F r = D2D1::RectF(cx - sz * 0.5f, cy - sz * 0.5f, cx + sz * 0.5f, cy + sz * 0.5f);
        if (kind == TrayIconKind::Mixed) {
            ID2D1Bitmap* shape = trayBitmap(*icon, darkText ? TrayIconStyle::TemplateDark : TrayIconStyle::TemplateLight);
            ID2D1Bitmap* colour = trayBitmap(*icon, TrayIconStyle::ColorPart);
            if (shape) {
                d2d->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
                d2d->FillOpacityMask(shape, brush, r, nullptr);
                d2d->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            }
            if (colour) d2d->DrawBitmap(colour, r, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr);
            return;
        }
        const TrayIconStyle style = !mono ? TrayIconStyle::Color : darkText ? TrayIconStyle::MonoDark : TrayIconStyle::MonoLight;
        if (ID2D1Bitmap* bmp = trayBitmap(*icon, style)) {
            if (mono) {
                // Форма значка цветом текста строки меню (кисть — та же, что у текста)
                d2d->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
                d2d->FillOpacityMask(bmp, brush, r, nullptr);
                d2d->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            } else {
                d2d->DrawBitmap(bmp, r, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr);
            }
        }
    } else if (s.kind == Status::TrayMore) {
        design().drawSymbol(d2d, "chevron.down", D2D1::Point2F(cx, cy), pt(env_.cfg->theme().trayPopup.chevronSymbol), brush,
                            DWRITE_FONT_WEIGHT_SEMI_BOLD);
    } else if (s.kind == Status::ControlCenter) {
        design().drawSymbol(d2d, "switch.2", D2D1::Point2F(cx, cy), pt(mb.controlCenterSymbol), brush, DWRITE_FONT_WEIGHT_MEDIUM);
        // Баннер или раскрытая полка перекрывают точку в вырезе. Метка у Пункта управления остаётся
        // на каждой видимой панели. Используем её поле, чтобы при начале звонка значки не сдвигались.
        if (mb.showPrivacy && (cameraActive_ || micActive_)) {
            const auto& theme = env_.cfg->theme().island;
            const auto saved = brush_->GetColor();
            const bool pair = cameraActive_ && micActive_;
            const float rim = pt(std::clamp(mb.privacyRim, 0.f, 1.f));
            const float gap = pt(2);
            const float h = height_ > 0 ? height_ : pt(mb.height);
            const float radius = std::max(pt(1), std::min(pt(std::clamp(theme.dot, 5.f, 7.f)) * 0.5f,
                                                    (h - pt(2) - (pair ? gap : 0.f)) / (pair ? 4.f : 2.f) - rim));
            const float outer = radius + rim;
            const float inset = pt(std::max(10.f, mb.statusSpacing));
            const float x = s.x + s.w - std::clamp(inset * mb.privacyInset, outer + pt(0.5f), inset - outer);
            const float delta = pair ? outer + gap * 0.5f : 0;
            const float half = outer + delta;
            const float y = std::clamp(cy, std::min(half, h * 0.5f), std::max(h - half, h * 0.5f));
            auto dot = [&](float dy, Color color) {
                const auto center = D2D1::Point2F(x, y + dy);
                brush_->SetColor(D2D1::ColorF(0.0f, 0.0f, 0.0f, 0.42f));
                d2d->FillEllipse(D2D1::Ellipse(center, outer, outer), brush_.Get());
                brush_->SetColor(toD2D(color));
                d2d->FillEllipse(D2D1::Ellipse(center, radius, radius), brush_.Get());
            };
            if (cameraActive_) dot(-delta, theme.green);
            if (micActive_) dot(delta, theme.orange);
            brush_->SetColor(saved);
        }
    } else if (s.kind == Status::Control && s.control == ControlId::SystemStats && env_.controls && env_.controls->services().stats) {
        // «Система»: столбики «ЦП / 5 % 41°» — подпись мельче и тусклее (как у iStat Menus), всё цветом текста строки меню
        const auto& st = env_.cfg->theme().controlCenter.stats;
        Font lf = design().font(st.menuLabelSize, scale_, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        Font vf = design().font(st.menuValueSize, scale_, DWRITE_FONT_WEIGHT_SEMI_BOLD);
        float x = s.x + pt(mb.statusSpacing);
        for (const StatsBlock& b : statsBlocks(env_.controls->services().stats->sample())) {
            const float w = std::max(design().measureRaw(lf, b.label), design().measureRaw(vf, b.widest));
            brush->SetOpacity(st.menuLabelOpacity);
            textCentered(d2d, lf, b.label, x + w / 2, pt(st.menuLabelBaseline), brush);
            brush->SetOpacity(1);
            textCentered(d2d, vf, b.value, x + w / 2, pt(st.menuValueBaseline), brush);
            x += w + pt(st.menuGap);
        }
    } else if (s.kind == Status::Control && env_.controls) {
        // Символ элемента цветом текста строки меню (как значки состояния macOS)
        if (s.control == ControlId::Bluetooth) {
            drawBluetoothRune(d2d, env_.dev->d2dFactory.Get(), brush, cx, cy, pt(mb.controlSymbol));
            return;
        }
        const std::string sym = env_.controls->symbol(s.control);
        design().drawSymbol(d2d, sym, D2D1::Point2F(cx, cy), pt(mb.controlSymbol), brush, DWRITE_FONT_WEIGHT_MEDIUM);
    }
}

void MenuBar::render() {
    if (!dirty_ || !surface_.hwnd() || !IsWindowVisible(hwnd_) || !content_) return;
    if (!surface_.ready()) return;
    dirty_ = false;
    ++g_stats.barRenders;
    if (layoutDirty_) layout();
    const auto& theme = env_.cfg->theme();
    const auto& mb = theme.menuBar;
    const Palette& pal = env_.cfg->palette();
    auto* d2d = env_.dev->d2d.Get();
    const UINT W = surface_.width(), H = surface_.height();

    ID3D11RenderTargetView* rtv = surface_.beginFrame();
    float tone = (float)clamp01(textTone_.value());
    Color text{1 - tone, 1 - tone, 1 - tone, lerp(1.0f, 0.85f, tone)};
    if (mb.glassBackground) {
        BackdropView bg;
        if (backdrop_ && region_ >= 0) {
            SIZE s = backdrop_->regionSize(region_);
            bg = BackdropView{backdrop_->regionSrv(region_), (UINT)s.cx, (UINT)s.cy, 0, 0};
        }
        GlassStyle style = env_.cfg->menuGlass();
        style.shadowOpacity = 0;
        GlassShape shape;
        shape.rect = RectF{-2, -2, (float)W + 4, (float)H + 2};
        shape.radius = 0.01f;
        shape.cornerExponent = 2;
        shape.bezelOverride = 0.01f;
        shape.refractionOverride = 0;
        env_.glass->draw(rtv, W, H, bg, style, shape, scale_, GlassDebug::Off);
        text = pal.menuText;
        tone = env_.cfg->isDark() ? 0.0f : 1.0f;
    }
    // «Погружение»: верх развёрнутого окна, растянутый вверх на всю строку столбец в столбец — как продолжение окна.
    // Реальный цвет считаем в текстуру высотой в одну строку. Прозрачность — пружина перехода.
    // Цвета — как на экране, без пересчёта в профиль монитора (окно Windows показывает как есть)
    const float immersive = (float)clamp01(immersive_.value());
    const bool frozen = immersive_.target() < 0.5 && stripFrozenSrv_; // гаснет — с последним кадром окна
    ID3D11ShaderResourceView* stripSrv =
        frozen ? stripFrozenSrv_.Get() : backdrop_ && stripRegion_ >= 0 ? backdrop_->regionSrv(stripRegion_) : nullptr;
    if (immersive > 0.001f && stripSrv) {
        SIZE s = backdrop_->regionSize(stripRegion_);
        if (frozen) {
            D3D11_TEXTURE2D_DESC fd{};
            stripFrozen_->GetDesc(&fd);
            s = SIZE{(LONG)fd.Width, (LONG)fd.Height};
        }
        const BackdropView sbg{stripSrv, (UINT)s.cx, (UINT)s.cy, 0, 0};
        ImmersiveBand band;
        band.firstRow = monitor_.scale * mb.immersiveSample;
        band.rows = monitor_.scale * mb.immersiveRows;
        band.spread = monitor_.scale * mb.immersiveSpread;
        band.reject = mb.immersiveReject;
        band.left = stripPadLeft_;
        band.right = stripPadRight_;
        band.opacity = immersive;
        env_.glass->drawImmersive(rtv, W, H, sbg, band);
    }

    // 1) Содержимое во внеэкранный слой — от него строится тень
    d2d->SetTarget(content_.Get());
    d2d->BeginDraw();
    d2d->SetTransform(D2D1::Matrix3x2F::Identity()); // контекст D2D общий: другие поверхности могли оставить свой сдвиг
    d2d->Clear(D2D1::ColorF(0, 0, 0, 0));
    brush_->SetColor(toD2D(text));
    for (size_t i = 0; i < slots_.size(); ++i) {
        if (!slots_[i].layout) continue;
        if (titles_[i].logo && design().hasSymbols()) {
            design().drawSymbol(d2d, "apple.logo", D2D1::Point2F(slots_[i].x + slots_[i].w * 0.5f, capY_),
                                pt(mb.logoFontSize), brush_.Get());
            continue;
        }
        d2d->DrawTextLayout(D2D1::Point2F(slots_[i].x + pt(mb.itemPaddingH), 0), slots_[i].layout.Get(), brush_.Get());
    }
    for (auto& s : status_) {
        if (s.layout) d2d->DrawTextLayout(D2D1::Point2F(s.x + pt(mb.statusSpacing), 0), s.layout.Get(), brush_.Get());
        else drawStatusIcon(d2d, s, brush_.Get());
    }
    if (HRESULT hrEnd = d2d->EndDraw(); FAILED(hrEnd)) TLOG("menubar: EndDraw #1 failed 0x%08x", (unsigned)hrEnd);

    // 2) На экран: лёгкое затемнение сверху (Tahoe), подсветка открытого меню, тень, содержимое (через пересчёт цвета)
    colorLayer_.begin(d2d, surface_.d2dTarget());
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    // Затемнение сверху и тень текста — для читаемости над обоями; над окном («Погружение») строка — его цвет, ровно
    const float overWall = 1.0f - immersive;
    if (!mb.glassBackground && mb.topGradient * overWall > 0.001f) {
        D2D1_GRADIENT_STOP gs[2] = {{0, D2D1::ColorF(0, 0, 0, mb.topGradient * overWall)}, {1, D2D1::ColorF(0, 0, 0, 0)}};
        ComPtr<ID2D1GradientStopCollection> stops;
        d2d->CreateGradientStopCollection(gs, 2, &stops);
        ComPtr<ID2D1LinearGradientBrush> grad;
        d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(0, (float)H)), stops.Get(), &grad);
        if (grad) d2d->FillRectangle(D2D1::RectF(0, 0, (float)W, (float)H), grad.Get());
    }
    if (openIndex_ >= 0 && openIndex_ < (int)slots_.size() && slots_[openIndex_].layout) {
        const auto& s = slots_[openIndex_];
        float hh = std::min((float)H, pt(mb.highlightHeight));
        float top = ((float)H - hh) * 0.5f;
        Color hl = tone < 0.5f ? Color{1, 1, 1, mb.highlightOnDark} : Color{0, 0, 0, mb.highlightOnLight};
        brush_->SetColor(toD2D(hl));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(s.x, top, s.x + s.w, top + hh), pt(mb.highlightRadius), pt(mb.highlightRadius)),
                                  brush_.Get());
    }
    if (ccActive_ || trayMoreActive_ || controlActive_ != ControlId::None || trayActive_) {
        // [M] Mac пользователя: активный значок (открыт Пункт управления, окно трея) — та же лёгкая капсула, что у
        // открытого меню, но шире «чернил» на activePaddingH с каждой стороны; сам значок остаётся цветом текста
        for (auto& s : status_) {
            if (!isActive(s)) continue;
            float hh = std::min((float)H, pt(mb.highlightHeight));
            float top = ((float)H - hh) * 0.5f;
            const float cx = s.x + s.w * 0.5f, half = s.w * 0.5f - pt(mb.statusSpacing) + pt(mb.activePaddingH);
            Color hl = tone < 0.5f ? Color{1, 1, 1, mb.highlightOnDark} : Color{0, 0, 0, mb.highlightOnLight};
            brush_->SetColor(toD2D(hl));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - half, top, cx + half, top + hh), hh / 2, hh / 2), brush_.Get());
        }
    }
    float shadowA = mb.textShadow * (1 - tone) * overWall;
    if (shadow_ && shadowA > 0.01f && !mb.glassBackground) {
        shadow_->SetInput(0, content_.Get());
        shadow_->SetValue(D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, pt(1.2f));
        shadow_->SetValue(D2D1_SHADOW_PROP_COLOR, D2D1::Vector4F(0, 0, 0, shadowA));
        d2d->DrawImage(shadow_.Get(), D2D1::Point2F(0, pt(0.5f)));
    }
    d2d->DrawBitmap(content_.Get());
    if (HRESULT hrEnd = colorLayer_.end(d2d, surface_.d2dTarget()); FAILED(hrEnd)) TLOG("menubar: EndDraw #2 failed 0x%08x", (unsigned)hrEnd);
    d2d->SetTarget(nullptr);

    if (!snapshotPath_.empty()) {
        ComPtr<ID3D11Resource> res;
        rtv->GetResource(&res);
        ComPtr<ID3D11Texture2D> tex;
        res.As(&tex);
        saveCompositePng(*env_.dev, tex.Get(), backdrop_ ? backdrop_->regionTexture(region_) : nullptr, snapshotPath_);
        snapshotPath_.clear();
        if (snapshotDone_) {
            auto done = std::move(snapshotDone_);
            snapshotDone_ = nullptr;
            done();
        }
    }
    surface_.present();
}

void MenuBar::requestSnapshot(std::wstring path, std::function<void()> done) {
    snapshotPath_ = std::move(path);
    snapshotDone_ = std::move(done);
    markDirty();
}

} // namespace tahoe
