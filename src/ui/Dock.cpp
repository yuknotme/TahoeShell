#include "platform/CaptureVisibility.h"
#include "ui/Dock.h"
#include "ui/WindowPreview.h"
#include "platform/InputHooks.h"
#include "platform/AppIdentity.h"
#include "platform/SteamClient.h"
#include "finder/FinderLink.h"
#include "platform/JumpLists.h"
#include "design/Design.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "core/Stats.h"
#include "core/Paths.h"
#include "platform/AppleIcons.h"
#include "platform/Launcher.h"
#include "platform/WindowAnimations.h"
#include "platform/ShellOps.h"
#include "platform/UiSounds.h"
#include "platform/WindowCapture.h"
#include "render/Draw2D.h"
#include "render/IconTile.h"
#include "render/Snapshot.h"
#include "render/SettingsIcon.h"
#include "ui/MenuController.h"

namespace tahoe {

namespace {

constexpr wchar_t kVisualClass[] = L"TahoeShell.DockVisual";
constexpr wchar_t kHitClass[] = L"TahoeShell.DockHit";
constexpr wchar_t kRecycleBin[] = L"::{645FF040-5081-101B-9F08-00AA002F954E}";
constexpr UINT_PTR kTimerHoverCheck = 7;
constexpr UINT_PTR kTimerTrash = 8;
constexpr UINT_PTR kTimerPreview = 15; // курсор задержался на значке — панель окон программы (Dock::updatePreview)
constexpr UINT_PTR kTimerAim = 16;     // курсор шёл к панели окон и замер над соседним значком — переключить панель
constexpr UINT_PTR kTimerStandBy = 9; // картинка активного окна наготове — обновить (Dock::scheduleStandBy)
constexpr UINT_PTR kTimerArm = 10;    // анимации Windows у активного окна — снова выключить (Dock::suspendArm)
// Страховка: картинку, которую показал сторож сворачиваний, «Джинн» подхватывает в потоке окон по тому же событию; не
// подхватил за столько — убрать (не остаться застывшей на экране)
constexpr UINT_PTR kTimerWatchSettle = 11;
constexpr UINT_PTR kTimerHideAnim = 13;
constexpr UINT_PTR kTimerRefit = 14; // резерв места сменился — развёрнутые окна по новой рабочей области (refitMaximized)
constexpr UINT kRefitMs = 250;       // Проводник пересчитывает рабочую область не сразу // скрытые окна вернулись — их анимации Windows включить (Dock::showHidden)
constexpr UINT_PTR kTimerReveal = 12; // развёрнутое окно показало верный кадр и затихло — картинку убрать (Dock::checkReveal)
// [M] Верный кадр развёрнутого окна — ещё не всё: браузер (Zen с игрой на странице) сначала показал прежнюю страницу, а
// через ~8 мс область игры — два кадра чёрная (лаборатория, ext-user-zen). Картинка уходит после двух верных кадров
// подряд или одного верного и тишины после него
constexpr UINT kRevealQuietMs = 50;
constexpr UINT kWatchSettleMs = 1000;
constexpr UINT kTrashSettleMs = 250; // уведомления об удалении идут пачкой — состояние Корзины читаем, когда утихнут

// «Цвет папок» (Оформление): «Автоматически» — цветом акцента
std::string appleFolderColor(const Config& cfg) { return appleicons::folderColor(cfg.theme().folderColor, cfg.theme().accent); }


bool isPackagedExe(const std::wstring& exe) { return exe.find(L"\\windowsapps\\") != std::wstring::npos; }

// Где стояло окно, которое только что свернулось (HSHELL_GETMINRECT приходит, когда окно уже помечено
// свёрнутым): rcNormalPosition в координатах рабочей области его монитора, либо рабочая область
// монитора, если окно было развёрнуто. visible — без невидимых рамок (слева, справа, снизу; у развёрнутого
// окна рамки уходят за край экрана со всех сторон)
int invisibleBorder(HWND hwnd) {
    if (!(GetWindowLongPtrW(hwnd, GWL_STYLE) & WS_THICKFRAME)) return 0;
    const UINT dpi = GetDpiForWindow(hwnd);
    return GetSystemMetricsForDpi(SM_CXSIZEFRAME, dpi) + GetSystemMetricsForDpi(SM_CXPADDEDBORDER, dpi);
}

// Невидимые рамки окон, замеренные, пока окно было на экране (GetWindowRect против DWMWA_EXTENDED_FRAME_BOUNDS).
// [M] invisibleBorder угадывает 8 px у любого окна с WS_THICKFRAME, а у окон без системной рамки (Steam) их нет вовсе:
// обратный «Джинн» выходил на 16 px уже и на 8 ниже окна, и в его конце содержимое прыгало (видео пользователя)
std::unordered_map<HWND, int>& measuredBorders() {
    static std::unordered_map<HWND, int> borders;
    return borders;
}

void measureBorder(HWND hwnd, const RECT& wr, const RECT& vis) {
    if (!hwnd || IsIconic(hwnd) || IsZoomed(hwnd)) return;
    auto& borders = measuredBorders();
    if (borders.size() > 256) std::erase_if(borders, [](const auto& b) { return !IsWindow(b.first); });
    borders[hwnd] = std::max<LONG>(0, vis.left - wr.left);
}

// Сетки цветов (textureGrid): доля клеток почти того же цвета; насыщенность — доля соседних (справа, снизу) клеток заметно
// разного цвета: у пустого окна она почти ноль, у окна с текстом и значками — заметная
double gridMatch(const std::vector<uint8_t>& a, const std::vector<uint8_t>& b) {
    if (a.empty() || a.size() != b.size()) return 0;
    size_t same = 0;
    const size_t n = a.size() / 3;
    for (size_t i = 0; i < n; ++i) {
        int d = 0;
        for (int k = 0; k < 3; ++k) d = std::max(d, std::abs((int)a[i * 3 + k] - (int)b[i * 3 + k]));
        if (d <= 10) ++same;
    }
    return (double)same / (double)n;
}

double gridDetail(const std::vector<uint8_t>& g, int cols, int rows) {
    if (g.size() != (size_t)cols * rows * 3) return 0;
    size_t edges = 0, n = 0;
    auto differ = [&](int i, int j) {
        int d = 0;
        for (int k = 0; k < 3; ++k) d = std::max(d, std::abs((int)g[(size_t)i * 3 + k] - (int)g[(size_t)j * 3 + k]));
        return d > 6;
    };
    for (int r = 0; r < rows; ++r)
        for (int c = 0; c < cols; ++c) {
            const int i = r * cols + c;
            if (c + 1 < cols) edges += differ(i, i + 1), ++n;
            if (r + 1 < rows) edges += differ(i, i + cols), ++n;
        }
    return n ? (double)edges / (double)n : 0;
}

bool preMinimizeRects(HWND hwnd, RECT& windowRect, RECT& visible) {
    WINDOWPLACEMENT wp{sizeof(wp)};
    if (!GetWindowPlacement(hwnd, &wp)) return false;
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(MonitorFromWindow(hwnd, MONITOR_DEFAULTTONEAREST), &mi)) return false;
    const bool tool = (GetWindowLongPtrW(hwnd, GWL_EXSTYLE) & WS_EX_TOOLWINDOW) != 0;
    RECT wr = placementOnScreen(wp.rcNormalPosition, mi.rcMonitor, mi.rcWork, tool);
    RECT fb = wr;
    const auto measured = measuredBorders().find(hwnd);
    const int border = measured != measuredBorders().end() ? measured->second : invisibleBorder(hwnd);
    if (wp.flags & WPF_RESTORETOMAXIMIZED) {
        fb = mi.rcWork;
        wr = fb;
        InflateRect(&wr, border, border);
    } else {
        fb.left += border;
        fb.right -= border;
        fb.bottom -= border;
        // Окно оболочки (GlassPopup: «Разметка», «Свойства») — поле под тень со всех четырёх сторон, и сверху тоже
        // (visibleFrame). [M] Видео пользователя 02.11: обратный «Джинн» кончался на 89 px выше окна, картинка вытянута по
        // высоте — в следующем кадре окно «подгонялось» под свой размер
        if (const int m = (int)(INT_PTR)GetPropW(hwnd, kVisualMarginProp); m > 0 && GetPropW(hwnd, kVisualWindowProp)) {
            fb = wr;
            InflateRect(&fb, -m, -m);
        }
    }
    if (fb.right <= fb.left + 8 || fb.bottom <= fb.top + 8) return false;
    windowRect = wr;
    visible = fb;
    return true;
}

// Та часть прямоугольника, что на мониторах (охватывающий прямоугольник её кусков); целиком за экраном — как есть.
// [M] Часть окна за краем экрана в кадре захвата бывает пустой — белой (самопроверка: окно на 90 px ниже экрана — белая
// полоса внизу «Джинна» и миниатюры). Поэтому «Джинн» и миниатюра — из той части окна, что была видна
RECT onScreenPart(const RECT& r) {
    struct Acc {
        RECT r, out;
    } acc{r, {}};
    EnumDisplayMonitors(nullptr, &r, [](HMONITOR, HDC, LPRECT monitor, LPARAM p) -> BOOL {
        auto* a = reinterpret_cast<Acc*>(p);
        RECT part{};
        if (IntersectRect(&part, monitor, &a->r)) UnionRect(&a->out, &a->out, &part);
        return TRUE;
    }, reinterpret_cast<LPARAM>(&acc));
    return IsRectEmpty(&acc.out) ? r : acc.out;
}

constexpr int kThumbMax = 384;

} // namespace

// ───────────────────────────── окна ─────────────────────────────

void Dock::createWindows() {
    HINSTANCE inst = GetModuleHandleW(nullptr);
    static bool registered = false;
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
    const DWORD common = WS_EX_TOPMOST | WS_EX_TOOLWINDOW | WS_EX_NOACTIVATE | WS_EX_NOREDIRECTIONBITMAP;
    // Визуальное окно полностью прозрачно для мыши: клики проходят сквозь него.
    visual_ = CreateWindowExW(common | WS_EX_LAYERED | WS_EX_TRANSPARENT, kVisualClass, L"TahoeShell Dock", WS_POPUP,
                              0, 0, 1, 1, nullptr, nullptr, inst, this);
    SetLayeredWindowAttributes(visual_, 0, 255, LWA_ALPHA);
    // Окно ввода без содержимого (невидимо); форма — SetWindowRgn по фигуре Dock.
    hit_ = CreateWindowExW(common, kHitClass, L"TahoeShell Dock Input", WS_POPUP, 0, 0, 1, 1, nullptr, nullptr, inst, this);
    capture::protect(visual_);
    capture::protect(hit_);
    // Без анимаций DWM при показе/скрытии — анимируем сами
    BOOL noTransitions = TRUE;
    DwmSetWindowAttribute(visual_, DWMWA_TRANSITIONS_FORCEDISABLED, &noTransitions, sizeof(noTransitions));
    DwmSetWindowAttribute(hit_, DWMWA_TRANSITIONS_FORCEDISABLED, &noTransitions, sizeof(noTransitions));
    env_.tracker->excludeWindow(visual_);
    env_.tracker->excludeWindow(hit_);
    registerDrop();
}

float Dock::windowThicknessPt() const {
    const auto& t = env_.cfg->theme().dock;
    const auto& m = env_.cfg->motion().dock;
    // Пока тянут за разделитель, окно сразу под самый большой размер — не пересоздавать на каждый сдвиг
    const float iconSize = resizing_ ? std::max(t.iconSize, t.maxIconSize) : t.iconSize;
    const float magnified = t.magnifiedSize * iconSize / std::max(1.0f, t.iconSize);
    float iconMax = t.magnification ? magnified : iconSize;
    float bounce = (float)std::max(m.launchHeightTiles, m.attentionHeightTiles) * iconSize;
    // Подпись: у Dock внизу — над значком (её высота), слева и справа — сбоку от него (её наибольшая ширина)
    float tip = vertical() ? t.tooltipMaxWidth + t.tooltipPaddingH * 2 : t.tooltipFontSize * 1.4f + t.tooltipPaddingV * 2;
    return t.bottomMargin + t.paddingV() + iconMax + bounce + t.tooltipGap + tip + env_.cfg->glass().shadowRadius + 8;
}

RectF Dock::toWindow(float u0, float u1, float v0, float v1) const {
    const float W = (float)surface_.width(), H = (float)surface_.height();
    switch (edge_) {
    case DockEdge::Left: return RectF{v0, u0, v1 - v0, u1 - u0};
    case DockEdge::Right: return RectF{W - v1, u0, v1 - v0, u1 - u0};
    default: return RectF{u0, H - v1, u1 - u0, v1 - v0};
    }
}

D2D1_POINT_2F Dock::toWindow(float u, float v) const {
    const float W = (float)surface_.width(), H = (float)surface_.height();
    switch (edge_) {
    case DockEdge::Left: return D2D1::Point2F(v, u);
    case DockEdge::Right: return D2D1::Point2F(W - v, u);
    default: return D2D1::Point2F(u, H - v);
    }
}

void Dock::fromWindow(float x, float y, float& u, float& v) const {
    const float W = (float)surface_.width(), H = (float)surface_.height();
    switch (edge_) {
    case DockEdge::Left: u = y, v = x; break;
    case DockEdge::Right: u = y, v = W - x; break;
    default: u = x, v = H - y; break;
    }
}

void Dock::workAreaChanged() {
    if (!hit_ || !vertical()) return;
    const float from = axisFrom_, to = axisTo_;
    positionWindows();
    if (from != axisFrom_ || to != axisTo_) markDirty();
}

void Dock::positionWindows() {
    const RECT& mon = monitor_.rect;
    const int monW = mon.right - mon.left, monH = mon.bottom - mon.top;
    const int thick = (int)std::ceil(windowThicknessPt() * scale_);
    // Окно — полоса у края экрана: внизу во всю ширину, слева и справа во всю высоту
    RECT wr{mon.left, mon.bottom - std::min(monH, thick), mon.right, mon.bottom};
    if (edge_ == DockEdge::Left) wr = RECT{mon.left, mon.top, mon.left + std::min(monW, thick), mon.bottom};
    if (edge_ == DockEdge::Right) wr = RECT{mon.right - std::min(monW, thick), mon.top, mon.right, mon.bottom};
    const int w = wr.right - wr.left, h = wr.bottom - wr.top;
    windowRect_ = wr;
    for (HWND hw : {visual_, hit_})
        SetWindowPos(hw, HWND_TOPMOST, wr.left, wr.top, w, h, SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    if (!surface_.hwnd()) surface_.create(*env_.dev, visual_, w, h);
    else surface_.resize(w, h);
    if (backdrop_ && backdropRegion_ >= 0) {
        RECT rel = wr;
        OffsetRect(&rel, -mon.left, -mon.top);
        backdrop_->setRegionRect(backdropRegion_, rel);
        backdrop_->update(); // скопировать из уже захваченного кадра сразу
    }
    lastHitRects_.clear();

    const auto& t = env_.cfg->theme().dock;
    if (!resizing_) { // место на экране (AppBar) резервируем, когда отпустят
        // В самопроверке Dock сбоку места не занимает: развёрнутые окна пользователя не двигаем туда-сюда
        // «Погружение» — места тоже не занимает: развёрнутые окна доходят до края экрана, Dock им уступает (setDodge)
        const bool reserve = t.reserveSpace && !env_.cfg->theme().immersive && !env_.cfg->motion().dock.autohide && !(testMode_ && vertical());
        // Резерв встаёт, уходит или переезжает — рабочие области мониторов до этого (развёрнутые окна — refitMaximized)
        const HMONITOR on = reserve ? monitor_.handle : nullptr;
        if (reserveKnown_ && on != reservedOn_ && !testMode_) {
            refitFrom_.clear();
            for (const MonitorInfo& m : enumerateMonitors()) {
                MONITORINFO mi{sizeof(mi)};
                if (GetMonitorInfoW(m.handle, &mi)) refitFrom_.push_back({m.handle, mi.rcWork});
            }
            SetTimer(hit_, kTimerRefit, kRefitMs, nullptr);
        }
        reserveKnown_ = true;
        reservedOn_ = on;
        if (reserve) {
            int thickness = (int)std::ceil((t.bottomMargin + t.platterHeight()) * scale_);
            appBar_.reserve(edge_ == DockEdge::Left ? ABE_LEFT : edge_ == DockEdge::Right ? ABE_RIGHT : ABE_BOTTOM, monitor_.rect, thickness);
        } else {
            appBar_.remove();
            appBar_.track(monitor_.rect); // полноэкранная программа прячет Dock и без резерва (AppBar::setActiveFullscreen)
        }
    }
    // Где Dock стоит вдоль края: внизу — посередине экрана; слева и справа — посередине рабочей области по высоте (под
    // строкой меню, как у Mac). Рабочая область — после своего резерва: прежний (Dock был внизу) уже снят
    axisFrom_ = 0;
    axisTo_ = (float)(vertical() ? h : w);
    if (vertical()) {
        RECT work = monitor_.work;
        MONITORINFO mi{sizeof(mi)};
        if (monitor_.handle && GetMonitorInfoW(monitor_.handle, &mi)) work = mi.rcWork;
        axisFrom_ = (float)std::clamp<LONG>(work.top - wr.top, 0, h);
        axisTo_ = (float)std::clamp<LONG>(work.bottom - wr.top, (LONG)axisFrom_, h);
    }
}

namespace {
// Не из macOS (theme.dock.fitMonitor): Dock на мониторе другого разрешения — той же доли экрана (по короткой стороне),
// что на основном
// (пользователь: 2K и Full HD при масштабе Windows 100 % — на Full HD Dock слишком крупный). Основной — как есть
float monitorFit(const MonitorInfo& m, const Config& cfg) {
    const auto& d = cfg.theme().dock;
    if (!d.fitMonitor || m.primary) return 1.0f;
    const float lo = std::max(0.1f, d.fitMonitorMin);
    return std::clamp(m.relativeSize, lo, std::max(lo, d.fitMonitorMax));
}
} // namespace

bool Dock::create(const Env& env, const MonitorInfo& monitor) {
    env_ = env;
    monitor_ = monitor;
    scale_ = env.cfg->scaleFor(monitor.scale) * monitorFit(monitor, *env.cfg);
    colorLayer_.setMonitor(*env.dev, *env.cfg, monitor.device);
    createWindows();
    watchTrash();
    useBackdrop(env.backdrop);
    env_.dev->d2d->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 1), &brush_);
    ghost_.init(*env.dev, *env.cfg, env.requestFrame);
    genie_.init(*env.dev, *env.cfg, env.requestFrame);
    genie_.setUnder(visual_); // окно уходит под стекло Dock, как у Mac
    genie_.setWatchNotify(hit_);
    appBar_.onFullscreen([this](bool fs) { setFullscreenHidden(fs); });
    loadPinned();
    applyConfig();
    onWindowsChanged();
    // При старте иконки «въезжают» сразу на место — без анимации появления
    for (auto& it : items_) {
        it->slot.snap(it->removing ? 0 : 1);
        it->dot.snap(it->running() ? 1 : 0);
    }
    if (autohide()) hide_.snap(1.0); // со скрытием — стартуем спрятанным
    // Форма окна ввода — до показа: иначе окно ловит мышь по всей нижней полосе экрана
    layout();
    updateHitRegion();
    ShowWindow(visual_, SW_SHOWNOACTIVATE);
    ShowWindow(hit_, SW_SHOWNOACTIVATE);
    markDirty();
    return true;
}

void Dock::destroy() {
    if (env_.previewWarm) env_.previewWarm({});
    appBar_.onFullscreen({});
    if (env_.tracker) {
        env_.tracker->forgetWindow(visual_);
        env_.tracker->forgetWindow(hit_);
    }
    if (trashNotify_) SHChangeNotifyDeregister(trashNotify_);
    trashNotify_ = 0;
    appBar_.remove();
    ghost_.destroy();
    genie_.destroy();
    iconGenies_.clear();
    for (auto& item:items_) item->genieFrame.Reset();
    genieBgSrv_.Reset();
    genieBgRtv_.Reset();
    genieBg_.Reset();
    revokeDrop();
    for (auto& [bg, region] : backdropRegions_) bg->removeRegion(region);
    backdropRegions_.clear();
    backdrop_ = nullptr;
    backdropRegion_ = -1;
    surface_.destroy();
    for (HWND w : {visual_, hit_})
        if (w) DestroyWindow(w);
    visual_ = hit_ = nullptr;
}

// Область стекла Dock — одна на каждый фон. Раньше при переезде заводилась новая область на новом фоне, а старая
// оставалась со старым прямоугольником: продолжала копировать фон и будить Dock, а при каждом возвращении на монитор
// заводилась ещё одна — список областей рос
void Dock::useBackdrop(Backdrop* backdrop) {
    if (backdrop == backdrop_) return;
    if (backdrop_ && backdropRegion_ >= 0) backdrop_->setRegionRect(backdropRegion_, RECT{});
    backdrop_ = backdrop;
    backdropRegion_ = -1;
    if (!backdrop_) return;
    auto it = backdropRegions_.find(backdrop_);
    if (it == backdropRegions_.end()) it = backdropRegions_.emplace(backdrop_, backdrop_->addRegion([this] { markDirty(); })).first;
    backdropRegion_ = it->second;
}

void Dock::setMonitor(const MonitorInfo& monitor, Backdrop* backdrop) {
    // Сюда приходят после пересоздания фонов (App::checkMonitors): прежние ещё живы, но сейчас будут удалены, — их
    // области забываем все (новый фон мог бы потом получить адрес удалённого, и номер области был бы чужим)
    if (backdrop_ && backdropRegion_ >= 0) backdrop_->setRegionRect(backdropRegion_, RECT{});
    backdropRegions_.clear();
    backdrop_ = nullptr;
    backdropRegion_ = -1;
    changeMonitor(monitor, backdrop);
}

void Dock::changeMonitor(const MonitorInfo& monitor, Backdrop* backdrop) {
    // Прежние координаты пружин — в пикселях старого экрана. Не анимируем переезд сквозь рабочий стол.
    if (!EqualRect(&monitor.rect, &monitor_.rect) || monitor.dpi != monitor_.dpi ||
        monitor.relativeSize != monitor_.relativeSize || monitor.handle != monitor_.handle) {
        closePreview();
        hovering_ = false;
        hoverIndex_ = tipIndex_ = -1;
        tipOpacity_.snap(0);
        magnify_.snap(0);
        for (auto& it : items_) it->placed = false;
    }
    monitor_ = monitor;
    useBackdrop(backdrop);
    colorLayer_.setMonitor(*env_.dev, *env_.cfg, monitor.device);
    applyConfig(); // в том числе перестраивает плитки в новом цветовом профиле
    layout();
    updateHitRegion();
}

void Dock::moveTo(const MonitorInfo& monitor, Backdrop* backdrop) {
    hovering_ = false;
    magnify_.snap(0);
    tipOpacity_.snap(0);
    tipIndex_ = -1;
    changeMonitor(monitor, backdrop); // фоны те же — области на прежних фонах остаются (выключенными) до возвращения
    for (auto& it : items_) it->placed = false;
    // Выезжает от края; спрятанный (автоскрытие) — сразу, курсор уже упёрся в край
    hide_.snap(1.0);
    hide_.setTarget(0.0, env_.cfg->motion().dock.autohideSlide);
    edgeHover_ = hiding();
    edgeTime_ = 0;
    leaveTime_ = 0;
    markDirty();
}

void Dock::setDodge(bool on) {
    if (on == dodge_) return;
    dodge_ = on;
    TLOG("dock: %s", on ? "steps aside for a maximized window" : "back, no maximized window in front");
    // Окно развернули — Dock уезжает сразу, вместе с тем, как окно растёт (у MyDockFinder — за 0.1 с; у нас — той же
    // пружиной, что автоскрытие). Курсор над Dock, тащат значок, «Джинн» в пути — подождёт, как при автоскрытии
    const bool menuOpen = env_.menus && env_.menus->tracking() && !env_.menus->bar();
    if (on && !hovering_ && !edgeHover_ && !menuOpen && !dragItem_ && pressIndex_ < 0 && !genie_.active()) {
        hide_.setTarget(1.0, env_.cfg->motion().dock.autohideSlide);
        edgeTime_ = 0;
    }
    leaveTime_ = 0;
    markDirty();
}

RECT Dock::edgeZone() const {
    if (!hit_ || fullscreenHidden_ || !hiding() || platU1_ <= platU0_) return RECT{};
    // Полоса в 2 px у края экрана вдоль плашки — как полоска окна ввода (updateHitRegion), но в экранных координатах
    const RectF r = toWindow(platU0_, platU1_, 0, 2);
    RECT z{(LONG)std::floor(r.x), (LONG)std::floor(r.y), (LONG)std::ceil(r.right()), (LONG)std::ceil(r.bottom())};
    OffsetRect(&z, windowRect_.left, windowRect_.top);
    return z;
}

void Dock::edgeTouch(bool on) {
    if (on == edgeHook_) return;
    edgeHook_ = on;
    if (on) {
        // Окно ввода — снова над всеми поверх-всех окнами: курсор у края — Dock, а не рамка окна под ним
        SetWindowPos(hit_, HWND_TOPMOST, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
        if (hiding() && hide_.target() > 0.5 && !edgeHover_) {
            edgeHover_ = true;
            edgeTime_ = 0;
        }
    } else if (!hovering_ && !tracking_) {
        edgeHover_ = false; // окно ввода курсор не видит — решает хук
    }
    markDirty();
}

void Dock::refitMaximized() {
    // [M] Dock начал или перестал оставлять место (сменили «Развёрнутые окна», автоскрытие, Dock переехал): рабочая
    // область сменилась, а уже развёрнутые окна остались прежнего размера — Dock закрывал низ окна или под окном оставалась
    // пустая полоса (пользователь: «переключение работает плохо»). Развёрнутые окна — по новой рабочей области, с теми же
    // невидимыми полями за её краем; окно уже по новой (подвинула Windows) — не трогаем
    const auto from = std::move(refitFrom_);
    refitFrom_.clear();
    int moved = 0;
    for (const auto& [mon, was] : from) moved += AppBar::refitMaximized(mon, was);
    if (moved) TLOG("dock: %d maximized windows follow the new work area", moved);
}

void Dock::setFullscreenHidden(bool hidden) {
    if (hidden == fullscreenHidden_) return;
    fullscreenHidden_ = hidden;
    for (HWND w : {visual_, hit_}) ShowWindow(w, hidden ? SW_HIDE : SW_SHOWNOACTIVATE);
    if (!hidden) markDirty();
    armMinimize(GetForegroundWindow()); // Dock спрятан — полноэкранную программу сворачивает Windows, своей анимацией
}

void Dock::applyConfig() {
    scale_ = env_.cfg->scaleFor(monitor_.scale) * monitorFit(monitor_, *env_.cfg);
    const auto& t = env_.cfg->theme();
    tipFont_ = design().font(t.dock.tooltipFontSize, scale_);
    fpsFormat_ = makeTextFormat(env_.dev->dwrite.Get(), {L"Cascadia Mono", L"Consolas"}, pt(11));
    tipLayout_.Reset();
    tipText_.clear();
    const float eps = 0.02f;
    magnify_.setEpsilon(0.001);
    tipOpacity_.setEpsilon(0.002);
    for (auto& it : items_) {
        it->slot.setEpsilon(0.001);
        it->dot.setEpsilon(0.002);
        it->press.setEpsilon(0.002);
    }
    (void)eps;
    // Сменили «Оформление значков» или выгрузку значков Apple — значки заново (при создании они только что запрошены)
    // Ключ: стиль (у «Прозрачного» — ещё светлое/тёмное оформление) и цвет папок
    const std::string look = std::to_string((int)appleicons::styleFrom(env_.cfg->theme().iconAppearance, env_.cfg->isDark())) + "|" +
                             appleFolderColor(*env_.cfg) + "|" + env_.cfg->theme().accent; // акцент — цвет «Однотонного»
    if (look != iconAppearance_ || appleicons::generation() != appleIconsGen_) {
        const bool first = appleIconsGen_ < 0;
        iconAppearance_ = look;
        appleIconsGen_ = appleicons::generation();
        if (!first)
            for (auto& it : items_) requestIcon(*it);
    }
    // Сменили край экрана — значки встают на новые места сразу, без проезда через экран
    if (t.dock.position != edge_) {
        edge_ = t.dock.position;
        for (auto& it : items_) it->placed = false;
        hovering_ = false;
        magnify_.snap(0);
        tipOpacity_.snap(0);
        tipIndex_ = -1;
    }
    syncRecents();
    positionWindows();
    rebuildAllTiles();
    markDirty();
}

// ───────────────────────────── модель ─────────────────────────────

namespace {

bool endsWith(const std::wstring& s, const std::wstring& tail) {
    return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

// «Параметры» Windows — часть «Системных настроек»: наше приложение открывает в них то, чего не умеет само. [M] У Mac одно
// приложение настроек — их окна идут под тот же значок Dock, а не вторым «Настройки» рядом
bool isWindowsSettings(const std::wstring& aumid, const std::wstring& exe) {
    return !settingsAppExe().empty() &&
           (toLower(aumid).rfind(L"windows.immersivecontrolpanel_", 0) == 0 || endsWith(toLower(exe), L"\\systemsettings.exe"));
}

AppIdentity dockIdentity(const AppIdentity& app) {
    // Share the pinned Finder tile, without rewriting the process identity
    // used by the system or changing the user's persistent launch target.
    if(!_wcsicmp(app.aumid.c_str(),L"TahoeShell.Finder") && endsWith(toLower(app.exePath),L"\\tahoeshell.exe")) {
        wchar_t windows[MAX_PATH]{};
        if(GetWindowsDirectoryW(windows,MAX_PATH)) return {toLower(std::wstring(windows)+L"\\explorer.exe"),{},app.pid};
    }
    if (!isWindowsSettings(app.aumid, app.exePath)) return app;
    AppIdentity s = app;
    s.aumid = L"TahoeShell.Settings"; // AppUserModelID окна «Системных настроек» (src/settings)
    s.exePath = toLower(settingsAppExe());
    return s;
}

// Окно нашего приложения «Системные настройки» (а не «Параметров» Windows под тем же значком)
bool isOwnSettingsWindow(HWND hwnd) {
    wchar_t cls[64] = {};
    GetClassNameW(hwnd, cls, (int)std::size(cls));
    return wcscmp(cls, L"TahoeShell.Settings") == 0;
}

// [≈] Программа на Squirrel (Discord) обновилась: папки версии из записи больше нет — запись переезжает на exe самой новой
// версии (у Mac значок держится за приложение, а не за путь; на Windows путь меняется с каждым обновлением). Без этого
// щелчок по закреплённому Discord запускал несуществующий файл — значок прыгал без толку, а запущенный Discord вставал
// рядом вторым значком. true — запись изменилась
bool healMovedExe(PinnedEntry& e) {
    if (e.kind != PinnedEntry::Kind::App || e.exe.empty() || GetFileAttributesW(e.exe.c_str()) != INVALID_FILE_ATTRIBUTES)
        return false;
    const std::wstring now = currentSquirrelExe(e.exe);
    if (now.empty() || now == e.exe) return false;
    if (toLower(e.launch) == e.exe) e.launch = now;
    if (toLower(e.icon) == e.exe) e.icon = now;
    e.exe = now;
    return true;
}

} // namespace

void Dock::loadPinned() {
    items_.clear();
    auto entries = store_.load();
    bool healed = DockStore::normalizeSteam(entries);
    for (auto& e : entries) {
        healed |= healMovedExe(e);
        auto item = std::make_unique<DockItem>();
        item->kind = e.kind;
        item->pinned = true;
        item->entry = e;
        items_.push_back(std::move(item));
    }
    // Гарантируем разделитель и Корзину в конце (как в macOS)
    if (separatorIndex() < 0) {
        auto sep = std::make_unique<DockItem>();
        sep->kind = PinnedEntry::Kind::Separator;
        sep->pinned = true;
        items_.push_back(std::move(sep));
    }
    for (auto& it : items_) requestIcon(*it);
    if (healed) savePinned();
    recents_ = store_.loadRecents();
    bool recentsHealed = DockStore::normalizeSteam(recents_);
    for (auto& e : recents_) recentsHealed |= healMovedExe(e);
    if (recentsHealed && !testMode_) store_.saveRecents(recents_);
    // Записи прежних версий: «Параметры» Windows отдельным приложением (теперь их окна — у «Системных настроек») и
    // приложения UWP, запомненные по рамке («Application Frame Host» — запуск рамки ничего не открывает). Это и был
    // второй значок настроек в недавних
    const size_t was = recents_.size();
    recents_.erase(std::remove_if(recents_.begin(), recents_.end(),
                                  [](const PinnedEntry& e) {
                                      return isWindowsSettings(e.aumid, e.exe) || endsWith(e.exe, L"\\applicationframehost.exe");
                                  }),
                   recents_.end());
    if (recents_.size() != was && !testMode_) store_.saveRecents(recents_);
    syncRecents();
}

void Dock::savePinned() {
    if (testMode_) return; // самопроверка не трогает список пользователя
    std::vector<PinnedEntry> entries;
    for (auto& it : items_) {
        if (!it->pinned) continue;
        PinnedEntry e = it->entry;
        e.kind = it->kind;
        entries.push_back(std::move(e));
    }
    store_.save(entries);
    if (env_.pinnedChanged) env_.pinnedChanged();
}

void Dock::syncPressIndex() {
    pressIndex_ = -1;
    if (!pressItem_) return;
    for (size_t i = 0; i < items_.size(); ++i)
        if (items_[i].get() == pressItem_) {
            pressIndex_ = (int)i;
            return;
        }
    pressItem_ = nullptr;
}

void Dock::reloadPinned() {
    // Миниатюры свёрнутых окон — не в dock.json: переносим как есть
    std::vector<std::unique_ptr<DockItem>> windows;
    for (auto& it : items_)
        if (it->kind == PinnedEntry::Kind::Window && !it->removing) windows.push_back(std::move(it));
    hoverIndex_ = tipIndex_ = pressIndex_ = -1;
    pressItem_ = nullptr;
    dragItem_ = nullptr;
    landingItem_ = nullptr;
    loadPinned();
    for (auto& w : windows) {
        size_t pos = items_.size();
        for (size_t i = 0; i < items_.size(); ++i)
            if (items_[i]->kind == PinnedEntry::Kind::Trash) pos = i;
        items_.insert(items_.begin() + pos, std::move(w));
    }
    onWindowsChanged();
    for (auto& it : items_) {
        it->slot.snap(it->removing ? 0 : 1);
        it->dot.snap(it->running() ? 1 : 0);
    }
    layout();
    updateHitRegion();
    markDirty();
}

bool Dock::ownsWindow(HWND hwnd) const {
    if (!hwnd) return false;
    if (genie_.prepared() == hwnd || genie_.armed() == hwnd || iconGenies_.count(hwnd)) return true;
    // Уходящая миниатюра ещё свёрнутого окна — его разворачивает обратный «Джинн» (окно развернётся в его конце): окно наше,
    // а не «свёрнутое мимо Dock» (App::adoptMinimized поставил бы ему карточку на время разворачивания)
    for (auto& it : items_)
        if (it->kind == PinnedEntry::Kind::Window && it->window == hwnd && (!it->removing || IsIconic(hwnd))) return true;
    return false;
}

int Dock::separatorIndex() const {
    for (size_t i = 0; i < items_.size(); ++i)
        if (items_[i]->kind == PinnedEntry::Kind::Separator && !items_[i]->recentSep && !items_[i]->entry.divider) return (int)i;
    return -1;
}

bool Dock::hiddenFromDock(const AppIdentity& app) const {
    const auto& hidden = env_.cfg->theme().dock.hiddenApps;
    if (hidden.empty()) return false;
    const std::wstring key = toLower(dockIdentity(app).key());
    return std::any_of(hidden.begin(), hidden.end(), [&](const DockTheme::HiddenApp& h) { return h.key == key; });
}

int Dock::runningInsertIndex() const {
    const int sep = separatorIndex() >= 0 ? separatorIndex() : (int)items_.size();
    // Раздел «Недавние» есть — запущенные незакреплённые в нём, в конце (как у Mac)
    if (recentSepIndex() >= 0) return sep;
    // Свой разделитель среди закреплённых: новые программы — перед первым, после него — только те, что перенесли туда
    // сами (пользователь: «приложения должны появляться до разделителя, слева»)
    for (int i = 0; i < sep; ++i)
        if (items_[(size_t)i]->divider() && !items_[(size_t)i]->removing) return i;
    return sep;
}

int Dock::recentSepIndex() const {
    for (size_t i = 0; i < items_.size(); ++i)
        if (items_[i]->recentSep) return (int)i;
    return -1;
}

int Dock::pinnedEnd() const {
    const int r = recentSepIndex();
    if (r >= 0) return r;
    const int s = separatorIndex();
    return s >= 0 ? s : (int)items_.size();
}

namespace {
bool sameApp(const PinnedEntry& a, const PinnedEntry& b) {
    if ((steam::isClient(a.launch) || steam::isClient(b.launch)) && a.args != b.args) return false;
    if (!a.aumid.empty() && a.aumid == b.aumid) return true;
    if (!a.exe.empty() && stableExeKey(a.exe) == stableExeKey(b.exe)) return true; // Discord прошлой версии — тот же
    return !a.launch.empty() && toLower(a.launch) == toLower(b.launch);
}
} // namespace

bool Dock::isRecent(const DockItem& it) const {
    const int n = std::min((int)recents_.size(), env_.cfg->theme().dock.recentCount);
    for (int i = 0; i < n; ++i)
        if (sameApp(recents_[(size_t)i], it.entry)) return true;
    return false;
}

void Dock::rememberRecent(const DockItem& it) {
    if (it.kind != PinnedEntry::Kind::App || it.entry.launch.empty()) return;
    recents_.erase(std::remove_if(recents_.begin(), recents_.end(), [&](const PinnedEntry& e) { return sameApp(e, it.entry); }),
                   recents_.end());
    recents_.insert(recents_.begin(), it.entry);
    if (recents_.size() > 10) recents_.resize(10);
    if (!testMode_) store_.saveRecents(recents_);
}

void Dock::syncRecents() {
    const auto& d = env_.cfg->theme().dock;
    const auto& mo = env_.cfg->motion().dock;
    int rs = recentSepIndex();
    if (!d.showRecents) {
        // Выключили: разделитель и закрытые недавние уходят; запущенные остаются — сразу за закреплёнными
        for (auto& it : items_)
            if (it->recentSep || (it->kind == PinnedEntry::Kind::App && !it->pinned && !it->running() && !it->removing)) {
                it->removing = true;
                it->slot.setTarget(0, mo.slot);
            }
        return;
    }
    if (rs < 0) {
        // Разделитель — сразу за закреплёнными, перед незакреплёнными запущенными
        int at = separatorIndex() >= 0 ? separatorIndex() : (int)items_.size();
        for (int i = 0; i < at; ++i)
            if (items_[(size_t)i]->kind == PinnedEntry::Kind::App && !items_[(size_t)i]->pinned) {
                at = i;
                break;
            }
        auto sep = std::make_unique<DockItem>();
        sep->kind = PinnedEntry::Kind::Separator;
        sep->recentSep = true;
        sep->slot.setEpsilon(0.001);
        sep->slot.snap(0);
        items_.insert(items_.begin() + at, std::move(sep));
        rs = at;
    }
    // Недавно закрытые, которых ещё нет в Dock, — в конец раздела
    const int n = std::min((int)recents_.size(), d.recentCount);
    for (int i = 0; i < n; ++i) {
        const PinnedEntry& e = recents_[(size_t)i];
        bool present = false;
        for (auto& it : items_)
            if (it->kind == PinnedEntry::Kind::App && !it->removing && sameApp(it->entry, e)) present = true;
        if (present) continue;
        auto item = std::make_unique<DockItem>();
        item->kind = PinnedEntry::Kind::App;
        item->entry = e;
        item->slot.setEpsilon(0.001);
        item->dot.setEpsilon(0.002);
        item->press.setEpsilon(0.002);
        item->slot.snap(0);
        item->slot.setTarget(1, mo.slot);
        requestIcon(*item);
        const int at = separatorIndex() >= 0 ? separatorIndex() : (int)items_.size();
        items_.insert(items_.begin() + at, std::move(item));
    }
    // Закрытые, что выпали из недавних, уходят; разделитель виден, только если в разделе что-то есть
    rs = recentSepIndex();
    const int end = separatorIndex() >= 0 ? separatorIndex() : (int)items_.size();
    bool any = false;
    for (int i = rs + 1; i < end; ++i) {
        DockItem& it = *items_[(size_t)i];
        if (it.kind != PinnedEntry::Kind::App || it.pinned) continue;
        if (!it.running() && !it.removing && !isRecent(it)) {
            it.removing = true;
            it.slot.setTarget(0, mo.slot);
        }
        any |= !it.removing;
    }
    DockItem& sep = *items_[(size_t)rs];
    sep.removing = false;
    if (sep.slot.target() != (any ? 1.0 : 0.0)) sep.slot.setTarget(any ? 1.0 : 0.0, mo.slot);
}

DockItem* Dock::findItemForApp(const AppIdentity& identity) {
    const AppIdentity app = dockIdentity(identity);
    std::wstring aumid = toLower(app.aumid);
    const std::wstring exeKey = stableExeKey(app.exePath);
    for (auto& it : items_) {
        if (it->kind != PinnedEntry::Kind::App || (it->removing && it->pinned)) continue;
        if (!it->pinned && it->runKey == app.key()) return it.get();
        if (!it->entry.aumid.empty() && it->entry.aumid == aumid) return it.get();
        // Путь без папки версии: закреплённый Discord прошлой версии — тот же значок, а не второй рядом
        if (!it->entry.exe.empty() && !app.exePath.empty() && stableExeKey(it->entry.exe) == exeKey) return it.get();
    }
    return nullptr;
}

void Dock::onWindowsChanged() {
    for (auto& it : items_) it->windows.clear();
    const std::vector<TrackedWindow> windows = env_.tracker->windows(); // копия: список может смениться по ходу
    for (auto& w : windows) {
        if (hiddenFromDock(w.app)) continue; // «Не показывать в Dock»: работает, но в Dock его нет
        DockItem* it = findItemForApp(w.app);
        if (!it) {
            const AppIdentity app = dockIdentity(w.app);
            auto item = std::make_unique<DockItem>();
            item->kind = PinnedEntry::Kind::App;
            item->runKey = app.key();
            item->entry.exe = app.exePath;
            item->entry.aumid = toLower(app.aumid);
            bool packaged = !app.aumid.empty() && (app.exePath.empty() || isPackagedExe(app.exePath));
            item->entry.launch = packaged ? L"aumid:" + app.aumid : app.exePath;
            item->entry.name = packaged ? displayNameForAumid(app.aumid) : L"";
            if (item->entry.name.empty()) item->entry.name = displayNameForExe(app.exePath);
            // «Системные настройки» — процесс того же exe (--app settings): своё имя, значок и запуск, а не «TahoeShell»
            if (item->entry.aumid == L"tahoeshell.settings") {
                item->entry.name = L"Системные настройки";
                item->entry.launch = settingsAppExe();
                item->entry.args = settingsAppArgs();
                item->entry.icon = settingsAppIconPath(*env_.dev);
            }
            // Запрос прав администратора (consent.exe): имя — заголовок окна («Контроль учётных записей»), значок — щит.
            // Не запускается и не закрепляется (запуск пустой): живёт, пока висит запрос
            if (isConsentExe(app.exePath)) {
                wchar_t title[128] = L"";
                GetWindowTextW(w.hwnd, title, (int)std::size(title));
                item->entry.name = title[0] ? title : L"Контроль учётных записей";
                item->entry.icon = L"stock:shield";
                item->entry.launch.clear();
                pendingFlash_.push_back(w.hwnd); // [M] просит внимания сразу — как программа, ждущая ответа на Mac
            }
            item->slot.setEpsilon(0.001);
            item->dot.setEpsilon(0.002);
            item->press.setEpsilon(0.002);
            item->slot.snap(0);
            item->slot.setTarget(1, env_.cfg->motion().dock.slot);
            it = item.get();
            requestIcon(*item);
            items_.insert(items_.begin() + runningInsertIndex(), std::move(item));
        } else if (it->pinned && it->kind == PinnedEntry::Kind::App && !it->entry.exe.empty() && !w.app.exePath.empty() &&
                   it->entry.exe != w.app.exePath && stableExeKey(it->entry.exe) == stableExeKey(w.app.exePath)) {
            // Закреплённый Discord прошлой версии, а работает новая — запись переезжает на её exe (запуск и значок)
            const std::wstring old = it->entry.exe;
            if (toLower(it->entry.launch) == old) it->entry.launch = w.app.exePath;
            if (toLower(it->entry.icon) == old) it->entry.icon = w.app.exePath;
            it->entry.exe = w.app.exePath;
            savePinned();
        }
        it->windows.push_back(w.hwnd);
    }
    // Мигнувшие до того, как попали в Dock
    std::erase_if(pendingFlash_, [this](HWND h) { return !IsWindow(h) || attention(h); });
    const auto& mo = env_.cfg->motion().dock;
    const auto checkedAt=GetTickCount64();
    std::erase_if(iconGenies_,[checkedAt](const auto& e) {
        return !IsWindow(e.first) || (!IsIconic(e.first) && checkedAt-e.second.at>600);
    });
    // Миниатюра свёрнутого окна живёт, пока окно свёрнуто (первые полсекунды — пока сворачивание не завершилось)
    for (auto& it : items_) {
        if (it->kind != PinnedEntry::Kind::Window || it->removing) continue;
        const bool gone = !IsWindow(it->window);
        if (gone || (it->age > 0.5 && !IsIconic(it->window))) {
            it->removing = true;
            it->slot.setTarget(0, mo.slot);
        }
    }
    for (auto& it : items_) {
        if (it->kind != PinnedEntry::Kind::App) continue;
        it->dot.setTarget(it->running() ? 1 : 0, mo.dot);
        const bool was = it->wasRunning;
        it->wasRunning = it->running();
        if (!it->pinned && !it->running() && !it->removing) {
            if (was) rememberRecent(*it); // только что закрылось
            if (!(env_.cfg->theme().dock.showRecents && isRecent(*it))) {
                it->removing = true;
                it->slot.setTarget(0, mo.slot);
            }
        } else if (it->removing && it->running()) {
            it->removing = false;
            it->slot.setTarget(1, mo.slot);
        }
        if (it->running() && it->bounce == DockItem::Bounce::Launch) requestBounceStop(*it);
    }
    syncRecents();
    markDirty();
}

std::wstring Dock::appNameFor(const AppIdentity& app) {
    DockItem* it = findItemForApp(app);
    // Без значка в Dock — окна «Параметров» Windows: они тоже «Системных настроек»
    if (!it && isWindowsSettings(app.aumid, app.exePath)) return lang::tr(L"Системные настройки");
    return it ? displayName(*it) : std::wstring{};
}

// «Системные настройки» — наше приложение: имя на языке интерфейса (строка меню и переключатель рисуют имена программ
// как есть)
std::wstring Dock::displayName(const DockItem& it) const {
    if (it.entry.aumid == L"tahoeshell.settings") return lang::tr(L"Системные настройки");
    return it.name();
}

bool Dock::isFinder(const DockItem& it) {
    const std::wstring& exe = it.entry.exe;
    return it.kind == PinnedEntry::Kind::App && exe.size() >= 12 && _wcsicmp(exe.c_str() + exe.size() - 12, L"explorer.exe") == 0;
}

size_t Dock::switcherCount() const {
    size_t n = 0;
    for (const auto& it : items_)
        if (it->kind == PinnedEntry::Kind::App && !it->removing && (it->running() || isFinder(*it))) ++n;
    return n;
}

std::vector<Dock::SwitcherApp> Dock::switcherApps(float squirclePx) {
    std::vector<SwitcherApp> out;
    const auto& t = env_.cfg->theme().dock;
    const float N = std::ceil(squirclePx / t.iconFraction);
    for (auto& it : items_) {
        if (it->kind != PinnedEntry::Kind::App || it->removing) continue;
        const bool finder = isFinder(*it);
        if (!it->running() && !finder) continue;
        if (it->image.valid() && (!it->switcherTile || std::abs(it->switcherTileN - N) > 0.5f)) {
            it->switcherTile = makeTile(*it, N);
            it->switcherTileN = N;
        }
        SwitcherApp a;
        a.name = displayName(*it);
        a.windows = it->windows;
        a.tile = it->switcherTile;
        a.finder = finder;
        out.push_back(std::move(a));
    }
    return out;
}

void Dock::onFlash(HWND hwnd) {
    if (!attention(hwnd) && IsWindow(hwnd)) {
        // Окна ещё нет в Dock: мигает сразу, как появилось (до пересчёта списка окон), — внимание при его появлении
        if (std::find(pendingFlash_.begin(), pendingFlash_.end(), hwnd) == pendingFlash_.end()) pendingFlash_.push_back(hwnd);
        if (pendingFlash_.size() > 16) pendingFlash_.erase(pendingFlash_.begin()); // мигающие окна, которых в Dock не будет
    }
}

// [M] Программа просит внимания (мигает кнопка в панели задач Windows): значок подпрыгивает, пока на неё не перейдут.
// Мигать может и диалог, принадлежащий главному окну (у него нет своей кнопки), — тогда это значок его владельца.
// false — такого окна в Dock нет
bool Dock::attention(HWND hwnd) {
    HWND root = hwnd ? GetAncestor(hwnd, GA_ROOTOWNER) : nullptr;
    for (auto& it : items_) {
        auto has = [&](HWND w) { return w && std::find(it->windows.begin(), it->windows.end(), w) != it->windows.end(); };
        if (!has(hwnd) && !has(root)) continue;
        if (has(env_.tracker->foreground())) return true;
        if (it->bounce == DockItem::Bounce::None) startBounce(*it, DockItem::Bounce::Attention);
        return true;
    }
    return false;
}

bool Dock::keepOnTop() {
    if (!visual_ || !hit_ || fullscreenHidden_) return false;
    if (!keepTopmost(visual_)) return false;
    keepTopmost(hit_);
    // Окно «Джинна» — сразу под Dock, как его ставит GenieEffect::ensureWindow (стоящее наготове там не переставляется)
    if (HWND g = genie_.window(); g && IsWindow(g))
        SetWindowPos(g, visual_, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER);
    wchar_t cls[64] = L"";
    if (HWND fg = GetForegroundWindow()) GetClassNameW(fg, cls, 64);
    TLOG("dock: was under other windows (foreground [%s]) - back on top", narrow(cls).c_str());
    return true;
}

void Dock::onForeground(HWND hwnd) {
    // Впереди окно программы или её диалог (свой владелец) — внимание получено
    HWND owner = hwnd ? GetAncestor(hwnd, GA_ROOTOWNER) : nullptr;
    for (auto& it : items_)
        if (it->bounce == DockItem::Bounce::Attention &&
            (std::find(it->windows.begin(), it->windows.end(), hwnd) != it->windows.end() ||
             (owner && std::find(it->windows.begin(), it->windows.end(), owner) != it->windows.end())))
            requestBounceStop(*it);
    if (hidden_.empty()) return;
    // Скрытые, которые вернул кто-то другой (сама программа, Windows), — уже не скрыты
    std::erase_if(hidden_, [](HWND w) { return !IsWindow(w) || !IsIconic(w); });
    // [M] Перешли в скрытую программу (переключатель, Alt+Tab, её окно развернули) — у Mac возвращаются все её окна
    HWND root = hwnd ? GetAncestor(hwnd, GA_ROOTOWNER) : nullptr;
    for (auto& it : items_)
        if (it->kind == PinnedEntry::Kind::App && std::find(it->windows.begin(), it->windows.end(), root ? root : hwnd) != it->windows.end()) {
            showHidden(it->windows, root ? root : hwnd);
            break;
        }
}

// ───────────────────────────── «Скрыть» ─────────────────────────────

void Dock::hideWindows(const std::vector<HWND>& windows) {
    std::vector<HWND> list;
    for (HWND w : windows)
        if (IsWindow(w) && IsWindowVisible(w) && !IsIconic(w) && !isHidden(w)) list.push_back(w);
    if (list.empty()) return;
    // Активное окно «Джинн» держит наготове (сторож покажет его картинку, едва окно свернётся) — «Скрыть» не «Джинн»
    if (std::find(list.begin(), list.end(), genie_.armed()) != list.end()) armMinimize(nullptr);
    if (HWND p = genie_.prepared(); p && std::find(list.begin(), list.end(), p) != list.end()) genie_.cancelPrepared();
    for (HWND w : list) {
        hidden_.push_back(w);
        // [M] У Mac скрытая программа исчезает сразу
        winanim::setForWindow(w, false);
        showWindowCommand(w, SW_MINIMIZE);
    }
    TLOG("dock: hid %zu windows", list.size());
}

bool Dock::showHidden(const std::vector<HWND>& appWindows, HWND activate) {
    std::vector<HWND> back;
    for (HWND w : appWindows)
        if (isHidden(w)) back.push_back(w);
    std::erase_if(hidden_, [&](HWND w) { return std::find(back.begin(), back.end(), w) != back.end() || !IsWindow(w); });
    std::erase_if(back, [](HWND w) { return !IsWindow(w) || !IsIconic(w); });
    if (back.empty()) return false;
    TLOG("dock: shows %zu hidden windows", back.size());
    // Сразу, как у Mac: анимации Windows выключены, пока окна возвращаются (включаются, когда окно перестанет быть
    // активным или — если не станет — через kTimerHideAnim)
    for (auto w = back.rbegin(); w != back.rend(); ++w) {
        winanim::setForWindow(*w, false);
        // SW_RESTORE, а не «показать без активации»: та вернула бы развёрнутому окну обычный размер
        if (*w != back.front() || activate) showWindowCommand(*w, SW_RESTORE);
        unhidden_.push_back(*w);
    }
    SetTimer(hit_, kTimerHideAnim, 600, nullptr);
    activateWindowNow(activate ? activate : back.front());
    return true;
}

void Dock::showAllHidden() {
    std::vector<HWND> all = hidden_;
    showHidden(all, nullptr);
}

void Dock::restoreHiddenAnimations() {
    // Окна вернулись — анимации Windows как были (активному их выключает «Джинн» сам — armMinimize)
    for (HWND w : unhidden_)
        if (IsWindow(w) && w != genie_.armed()) winanim::setForWindow(w, true);
    unhidden_.clear();
}

// ───────────────────────────── иконки ─────────────────────────────

void Dock::requestIcon(DockItem& item) {
    std::wstring source;
    if (item.divider()) buildDividerTile(item);
    if (item.kind == PinnedEntry::Kind::Separator) return;
    // Значок Apple из выгрузки с Mac пользователя: двойник программы на Mac, папка, Корзина. Нет — значок Windows
    item.appleIcon = false;
    if (appleicons::available()) {
        const auto style = appleicons::styleFrom(env_.cfg->theme().iconAppearance, env_.cfg->isDark());
        std::wstring apple;
        if (item.kind == PinnedEntry::Kind::Trash) {
            apple = appleicons::trash(trashFull_ > 0, style, 256);
        } else if (item.kind == PinnedEntry::Kind::Stack) {
            apple = appleicons::folder(appleicons::folderKind(item.entry.launch), appleFolderColor(*env_.cfg), 256);
        } else if (item.kind == PinnedEntry::Kind::App) {
            apple = appleicons::forWindowsApp(item.entry.name, item.entry.exe, item.entry.aumid, style, 256);
        }
        if (!apple.empty()) {
            item.appleIcon = true;
            item.iconRequest = env_.icons->request(apple, 256);
            return;
        }
    }
    if (item.kind == PinnedEntry::Kind::Trash) {
        source = kRecycleBin;
    } else if (item.kind == PinnedEntry::Kind::Stack) {
        source = item.entry.launch; // значок папки (у «Загрузок» — свой)
    } else if (!item.entry.icon.empty()) {
        source = item.entry.icon;
    } else if (item.entry.launch.rfind(L"aumid:", 0) == 0) {
        source = item.entry.launch;
    } else if (!item.entry.exe.empty() && !isPackagedExe(item.entry.exe)) {
        source = item.entry.exe;
    } else if (!item.entry.aumid.empty()) {
        source = L"aumid:" + item.entry.aumid;
    } else {
        source = item.entry.launch;
    }
    item.iconRequest = env_.icons->request(source, 256);
}

bool Dock::onIconReady(uint64_t id, IconImage& image) {
    for (auto& it : items_) {
        if (it->iconRequest != id) continue;
        it->image = std::move(image);
        buildTile(*it);
        markDirty();
        return true;
    }
    return false;
}

void Dock::watchTrash() {
    // Оболочка сообщает об удалении, восстановлении, очистке Корзины. Следим за всем пространством имён: удаление в
    // Корзину приходит как удаление исходного файла, очистка — как смена значка Корзины
    PIDLIST_ABSOLUTE root = nullptr;
    if (SUCCEEDED(SHGetFolderLocation(nullptr, CSIDL_DESKTOP, nullptr, 0, &root))) {
        SHChangeNotifyEntry e{root, TRUE};
        trashNotify_ = SHChangeNotifyRegister(hit_, SHCNRF_ShellLevel | SHCNRF_NewDelivery,
                                              SHCNE_DELETE | SHCNE_RMDIR | SHCNE_CREATE | SHCNE_MKDIR | SHCNE_UPDATEDIR | SHCNE_UPDATEIMAGE |
                                                  SHCNE_RENAMEITEM | SHCNE_RENAMEFOLDER,
                                              WM_APP_TRASH, 1, &e);
        CoTaskMemFree(root);
    }
    queryTrash();
}

void Dock::queryTrash() {
    if (trashQuery_) {
        trashAgain_ = true;
        return;
    }
    trashQuery_ = true;
    HWND target = hit_;
    // SHQueryRecycleBin обходит корзины всех дисков — в фоне
    std::thread([target] {
        SHQUERYRBINFO info{sizeof(info)};
        const bool full = SUCCEEDED(SHQueryRecycleBinW(nullptr, &info)) && info.i64NumItems > 0;
        PostMessageW(target, WM_APP_TRASH_STATE, full ? 1 : 0, 0);
    }).detach();
}

void Dock::rebuildAllTiles() {
    for (auto& it : items_)
        if (it->image.valid()) buildTile(*it);
}

void Dock::buildTile(DockItem& item) {
    const auto& t = env_.cfg->theme().dock;
    const float N = std::ceil(pt((t.magnification ? t.magnifiedSize : t.iconSize) / t.iconFraction));
    ComPtr<ID2D1Bitmap1> tile = makeTile(item, N);
    if (!tile) return;
    item.tile = colorLayer_.convert(env_.dev->d2d.Get(), tile.Get());
    item.switcherTile.Reset(); // значок сменился — плитка переключателя тоже
    // Миниатюры окон программы — с новым значком (значок пришёл позже миниатюры, сменились размер, оформление, стиль)
    if (item.kind == PinnedEntry::Kind::App)
        for (auto& w : items_)
            if (w->kind == PinnedEntry::Kind::Window && !w->removing &&
                std::find(item.windows.begin(), item.windows.end(), w->window) != item.windows.end()) {
                w->badge = item.tile;
                buildWindowTile(*w);
            }
}

ComPtr<ID2D1Bitmap1> Dock::makeTile(const DockItem& item, float N) {
    // Значок Apple — во весь сквиркл; пак, Корзина, стопки — как есть; программы Windows — по настройке «Значки программ
    // Windows» (render/IconTile: те же плитки у Spotlight)
    IconTileKind kind = windowsIconKind(*env_.cfg);
    if (item.appleIcon) kind = IconTileKind::Apple;
    else if (item.image.fromPack || item.kind == PinnedEntry::Kind::Trash || item.kind == PinnedEntry::Kind::Stack) kind = IconTileKind::Original;
    return renderIconTile(*env_.dev, *env_.cfg, item.image, kind, N);
}

// ───────────────────────────── подпрыгивание ─────────────────────────────

double Dock::bounceCycle(const DockItem& item) const {
    const auto& m = env_.cfg->motion().dock;
    return item.bounce == DockItem::Bounce::Launch ? m.launchPeriod : m.attentionRepeat;
}

void Dock::startBounce(DockItem& item, DockItem::Bounce kind) {
    item.bounce = kind;
    item.bounceTime = 0;
    item.bounceEnd = -1;
    markDirty();
}

// Прыжок серии «внимание», в котором иконка в миг local от начала серии: высота, время начала и длительность. false —
// серия кончилась (иконка стоит до следующей). [M] C5: как мячик — каждый следующий прыжок ниже в decay раз и короче в
// √decay раз (высота ∝ квадрату времени полёта)
bool Dock::attentionHop(double local, double& height, double& start, double& period) const {
    const auto& m = env_.cfg->motion().dock;
    height = m.attentionHeightTiles * pt(iconPt());
    period = m.attentionFirstPeriod;
    start = 0;
    for (int k = 0; k < m.attentionBounces; ++k) {
        if (local < start + period) return true;
        start += period;
        height *= m.attentionDecay;
        period *= std::sqrt(m.attentionDecay);
    }
    return false;
}

void Dock::requestBounceStop(DockItem& item) {
    if (item.bounce == DockItem::Bounce::None || item.bounceEnd >= 0) return;
    // Иконка не обрывает прыжок в воздухе — дожидается приземления
    if (item.bounce == DockItem::Bounce::Attention) {
        const double cycle = bounceCycle(item), series = std::floor(item.bounceTime / cycle) * cycle;
        double height = 0, start = 0, period = 0;
        item.bounceEnd = attentionHop(item.bounceTime - series, height, start, period) ? series + start + period : item.bounceTime;
        return;
    }
    double cycle = bounceCycle(item);
    item.bounceEnd = std::ceil(item.bounceTime / cycle) * cycle;
    if (item.bounceEnd <= item.bounceTime) item.bounceEnd = item.bounceTime;
}

double Dock::bounceOffset(const DockItem& item) const {
    if (item.bounce == DockItem::Bounce::None) return 0;
    if (item.bounceEnd >= 0 && item.bounceTime >= item.bounceEnd) return 0;
    const auto& m = env_.cfg->motion().dock;
    double period, height, local;
    if (item.bounce == DockItem::Bounce::Launch) {
        period = m.launchPeriod;
        height = m.launchHeightTiles * pt(iconPt());
        local = std::fmod(item.bounceTime, period);
    } else {
        double start = 0;
        if (!attentionHop(std::fmod(item.bounceTime, m.attentionRepeat), height, start, period)) return 0;
        local = std::fmod(item.bounceTime, m.attentionRepeat) - start;
    }
    double ph = local / period;
    return 4.0 * height * ph * (1.0 - ph); // баллистика: вверх с замедлением, вниз с ускорением
}

// ───────────────────────────── кадр ─────────────────────────────

void Dock::markDirty() {
    dirty_ = true;
    if (env_.requestFrame) env_.requestFrame();
}


bool Dock::autohide() const { return env_.cfg->motion().dock.autohide; }

LONG Dock::platterTop() const {
    if (vertical() || !visual_ || !IsWindowVisible(visual_) || hide_.value() > 0.5 || platter_.h <= 0) return -1;
    RECT wr{};
    GetWindowRect(visual_, &wr);
    return wr.top + (LONG)std::floor(platter_.y);
}

std::vector<HWND> Dock::minimizedWindows() const {
    std::vector<HWND> out;
    for (auto& it : items_)
        if (it->kind == PinnedEntry::Kind::Window && it->window && !it->removing) out.push_back(it->window);
    return out;
}

std::vector<HWND> Dock::appWindowsOf(HWND window) const {
    if (!window) return {};
    const HWND root = GetAncestor(window, GA_ROOT), owner = GetAncestor(window, GA_ROOTOWNER);
    for (auto& it : items_)
        if (it->kind == PinnedEntry::Kind::App)
            for (HWND w : it->windows)
                if (w == window || w == root || w == owner) return it->windows;
    return {};
}

bool Dock::minimizedPicture(HWND hwnd, ComPtr<ID3D11Texture2D>& tex, RECT& crop) const {
    for (auto& it : items_)
        if (it->kind == PinnedEntry::Kind::Window && it->window == hwnd && it->genieFrame) {
            tex = it->genieFrame;
            crop = it->genieCrop;
            return true;
        }
    return false;
}

RECT Dock::platterScreenRect() const {
    if (!visual_ || !IsWindowVisible(visual_) || hide_.value() > 0.5 || platter_.w <= 0 || platter_.h <= 0) return RECT{};
    RECT wr{};
    GetWindowRect(visual_, &wr);
    return RECT{wr.left + (LONG)std::floor(platter_.x), wr.top + (LONG)std::floor(platter_.y), wr.left + (LONG)std::ceil(platter_.right()),
                wr.top + (LONG)std::ceil(platter_.bottom())};
}

bool Dock::tick(double dt) {
    const auto& m = env_.cfg->motion().dock;
    bool anim = magnify_.step(dt);
    if (hiding()) {
        const bool menuOpen = env_.menus && env_.menus->tracking() && !env_.menus->bar();
        const bool shownTarget = hide_.target() < 0.5;
        if (!shownTarget) {
            // Спрятан: показываем, если курсор задержался у кромки
            if (edgeHover_) {
                edgeTime_ += dt;
                anim = true;
                if (edgeTime_ >= m.autohideShowDelay) hide_.setTarget(0.0, m.autohideSlide);
            }
        } else if (!hovering_ && !edgeHover_ && !menuOpen && !dragItem_ && pressIndex_ < 0 && !genie_.active()) {
            // Показан, но курсор ушёл (и «Джинн» долетел): прячем после паузы
            leaveTime_ += dt;
            anim = true;
            if (leaveTime_ >= m.autohideHideDelay) {
                hide_.setTarget(1.0, m.autohideSlide);
                edgeHover_ = false;
                edgeTime_ = 0;
            }
        } else {
            leaveTime_ = 0;
        }
    } else if (hide_.target() != 0.0) {
        hide_.setTarget(0.0, m.autohideSlide);
    }
    if (hide_.step(dt)) anim = true;
    anim |= springTick(dt);
    for (auto& it : items_) {
        it->age += dt;
        anim |= it->slot.step(dt);
        anim |= it->dot.step(dt);
        anim |= it->press.step(dt);
        anim |= it->restX.step(dt);
        if (it->bounce != DockItem::Bounce::None) {
            it->bounceTime += dt;
            if (it->bounce == DockItem::Bounce::Launch && it->bounceTime > m.launchTimeout) requestBounceStop(*it);
            // Последняя серия — до конца, потом стоит
            if (const double last = bounceCycle(*it) * (m.attentionMaxSeries - 1);
                it->bounce == DockItem::Bounce::Attention && it->bounceEnd < 0 && it->bounceTime >= last) {
                double total = 0, period = m.attentionFirstPeriod;
                for (int k = 0; k < m.attentionBounces; ++k, period *= std::sqrt(m.attentionDecay)) total += period;
                it->bounceEnd = last + total;
            }
            if (it->bounceEnd >= 0 && it->bounceTime >= it->bounceEnd) it->bounce = DockItem::Bounce::None;
            anim = true;
        }
    }
    // Удаляем исчезнувшие иконки, когда их слот схлопнулся
    size_t before = items_.size();
    items_.erase(std::remove_if(items_.begin(), items_.end(),
                                [this](const std::unique_ptr<DockItem>& it) {
                                    // Значок, который сейчас тащат, не удалять: на него смотрит dragItem_ (программа
                                    // закрылась, пока её значок держали за пределами Dock, — падение на следующем
                                    // движении мыши). Его судьбу решит endDrag
                                    const bool gone = it->removing && !it->dragging && it->slot.resting() && it->slot.value() <= 0.001;
                                    if (gone && it.get() == pressItem_) pressItem_ = nullptr; // до удаления: адрес мог бы занять новый значок
                                    return gone;
                                }),
                 items_.end());
    if (items_.size() != before) {
        hoverIndex_ = -1;
        tipIndex_ = -1;
        // Раньше номер нажатого просто обнулялся: у нажатого соседа затемнение оставалось (его снимает только
        // отпускание), а щелчок терялся. Теперь нажатый остаётся нажатым под своим новым номером
        syncPressIndex();
    }
    anim |= tipOpacity_.step(dt);
    // Отпущенная иконка летит туда, где её место сейчас (соседи ещё расходятся, Dock сжимается после увеличения)
    if (landingItem_) {
        const bool alive = std::any_of(items_.begin(), items_.end(), [this](const auto& u) { return u.get() == landingItem_; });
        if (!alive || !ghost_.flying()) {
            if (alive) landingItem_->landing = false;
            landingItem_ = nullptr;
            anim = true;
        } else if (ghost_.landed()) {
            ghost_.end();
            landingItem_->landing = false;
            landingItem_ = nullptr;
            anim = true;
        } else {
            POINT home{(LONG)std::lround(landingItem_->iconRect.cx()), (LONG)std::lround(landingItem_->iconRect.cy())};
            ClientToScreen(hit_, &home);
            ghost_.retarget(home);
            anim = true;
        }
    }
    if (anim) dirty_ = true;
    anim |= ghost_.tick(dt);
    // Пока идёт «Джинн», стекло Dock каждый кадр видит воронку под собой (genieBackdrop) — и после последнего кадра тоже
    const bool genieWas = genie_.active();
    anim |= genie_.tick(dt);
    if (genieWas) dirty_ = true;
    if (genieWas && !genie_.visible()) scheduleStandBy(); // окно эффекта свободно — картинку активного окна снова наготове
    if (genie_.active()) checkReveal(); // захвата у окна нет — картинку по-старому, через kRevealS
    return anim;
}

ID3D11ShaderResourceView* Dock::genieBackdrop() {
    if (!genie_.active() || !backdrop_ || backdropRegion_ < 0) return nullptr;
    ID3D11Texture2D* src = backdrop_->regionTexture(backdropRegion_);
    if (!src) return nullptr;
    D3D11_TEXTURE2D_DESC d{};
    src->GetDesc(&d);
    D3D11_TEXTURE2D_DESC have{};
    if (genieBg_) genieBg_->GetDesc(&have);
    if (!genieBg_ || have.Width != d.Width || have.Height != d.Height || have.MipLevels != d.MipLevels) {
        genieBg_.Reset();
        genieBgSrv_.Reset();
        genieBgRtv_.Reset();
        auto* d3d = env_.dev->d3d.Get();
        if (FAILED(d3d->CreateTexture2D(&d, nullptr, &genieBg_)) || FAILED(d3d->CreateShaderResourceView(genieBg_.Get(), nullptr, &genieBgSrv_)))
            return nullptr;
        D3D11_RENDER_TARGET_VIEW_DESC rd{};
        rd.Format = d.Format;
        rd.ViewDimension = D3D11_RTV_DIMENSION_TEXTURE2D;
        rd.Texture2D.MipSlice = 0;
        if (FAILED(d3d->CreateRenderTargetView(genieBg_.Get(), &rd, &genieBgRtv_))) return nullptr;
    }
    // Фон области (mip 0) + воронка поверх — на месте окна Dock на экране, потом mip для размытия
    env_.dev->ctx->CopySubresourceRegion(genieBg_.Get(), 0, 0, 0, 0, src, 0, nullptr);
    if (!genie_.drawInto(genieBgRtv_.Get(), d.Width, d.Height, windowRect_)) return nullptr;
    env_.dev->ctx->GenerateMips(genieBgSrv_.Get());
    return genieBgSrv_.Get();
}

void Dock::layout() {
    const auto& t = env_.cfg->theme().dock;
    // Все значки не влезают вдоль края — Dock целиком меньше (как у Mac); считаем по размеру «в покое», без увеличения
    {
        int icons = 0, separators = 0;
        for (const auto& it : items_) {
            if (it->removing) continue;
            if (it->kind == PinnedEntry::Kind::Separator) ++separators;
            else ++icons;
        }
        // Округление промежутка до чётного числа пикселей на дробном DPI может съесть по пикселю
        // на значок. Ищем размер с тем же округлением, что ниже в самой раскладке.
        const float available = axisTo_ - axisFrom_ - pt(2 * t.bottomMargin);
        auto needed = [&](float k) {
            const float size = t.iconSize * k;
            const float gap = 2 * std::round(pt(size * t.gapRatio) * 0.5f);
            const float pad = pt(std::min(t.paddingHRatio * size, t.paddingHMax));
            return 2 * pad + icons * pt(size) + std::max(0, icons - 1) * gap + separators * std::round(pt(size * t.separatorSlot));
        };
        fit_ = 1;
        if (available > 0 && needed(1) > available) {
            float lo = 0, hi = 1;
            for (int step = 0; step < 12; ++step) {
                const float mid = (lo + hi) * 0.5f;
                if (needed(mid) <= available) lo = mid;
                else hi = mid;
            }
            fit_ = std::max(lo, 1.0f / std::max(1.0f, pt(t.iconSize)));
        }
    }
    const float icon = iconPt();
    const float padV = std::min(t.paddingVRatio * icon, t.paddingVMax), padH = std::min(t.paddingHRatio * icon, t.paddingHMax);
    // Иконка + промежуток (Tahoe: 0.31 от иконки). [M] Всё на целых точках экрана: у Mac значки и края плашки стоят ровно по пикселям.
    // На половине точки боковая кромка расплывалась на два ряда — шире и бледнее верхней. Зазор чётный: значок ровно посередине места
    const float gapPx = 2.0f * std::round(pt(icon * t.gapRatio) * 0.5f);
    const float slot = pt(icon) + gapPx;

    std::vector<float> widths(items_.size());
    float total = 0;
    for (size_t i = 0; i < items_.size(); ++i) {
        float base = items_[i]->kind == PinnedEntry::Kind::Separator ? std::round(pt(icon * t.separatorSlot)) : slot;
        widths[i] = base * (float)std::max(0.0, items_[i]->slot.value());
        total += widths[i];
    }
    const float restLeft = std::floor((axisFrom_ + axisTo_) * 0.5f - total * 0.5f);

    // Магнификация: масштаб — cos² от расстояния до курсора; позиции — интеграл масштаба,
    // поэтому точка под курсором неподвижна, а соседи раздвигаются в обе стороны.
    const float M = t.magnification ? t.magnifiedSize / icon : 1.0f;
    float k = (M - 1.0f) * (float)std::max(0.0, magnify_.value());
    const float R = std::max(1.0f, t.influenceTiles * slot);
    float uc = 0, vc = 0;
    fromWindow(hoverX_, hoverY_, uc, vc);

    // Места значков «в покое» — до увеличения: край ряда нужен, чтобы ограничить курсор (ниже)
    float u = restLeft;
    float minEdge = 1e9f, maxEdge = -1e9f;
    const SpringParams& move = env_.cfg->motion().dock.slot;
    for (size_t i = 0; i < items_.size(); ++i) {
        auto& it = *items_[i];
        float target = u + widths[i] * 0.5f;
        u += widths[i];
        if (!it.placed) {
            it.restX.setEpsilon(0.05);
            it.restX.snap(target);
            it.placed = true;
        } else {
            it.restX.setTarget(target, move);
        }
        const float c = (float)it.restX.value();
        minEdge = std::min(minEdge, c - widths[i] * 0.5f);
        maxEdge = std::max(maxEdge, c + widths[i] * 0.5f);
    }
    if (items_.empty()) minEdge = maxEdge = (axisFrom_ + axisTo_) * 0.5f;
    // [M] Курсор на поле плашки за крайним значком — как на внешнем краю этого значка. Без этого край плашки
    // уезжал к середине (X(край) = край + k·G(край − курсор) > край), из-под курсора: курсор вне Dock → увеличение
    // гаснет → край возвращается под курсор → снова увеличение — Dock дёргался на крайних пикселях. С ограничением
    // край ряда стоит на месте покоя, Dock растёт только в сторону от курсора — как на Mac
    uc = std::clamp(uc, minEdge, maxEdge);
    auto G = [R](float x) {
        if (std::abs(x) >= R) return std::copysign(R * 0.5f, x);
        return x * 0.5f + R / (2.0f * (float)kPi) * std::sin((float)kPi * x / R);
    };
    const float extra = pt(padH) - gapPx * 0.5f;
    if (k > 0) {
        // При увеличении не уводить крайние значки за границу экрана. Точка под мышью остаётся на месте.
        const float growLeft = G(uc - minEdge), growRight = G(maxEdge - uc);
        if (growLeft > 0) k = std::min(k, std::max(0.0f, minEdge - extra - axisFrom_) / growLeft);
        if (growRight > 0) k = std::min(k, std::max(0.0f, axisTo_ - maxEdge - extra) / growRight);
    }
    auto X = [&](float u) { return u + k * G(u - uc); };

    const float platterH = pt(icon + 2 * padV);
    // Автоскрытие уводит весь Dock за край экрана
    const float hideShift = (layoutHide_ >= 0 ? layoutHide_ : (float)hide_.value()) *
                            (platterH + pt(t.bottomMargin) + pt(env_.cfg->glass().shadowRadius) + 2);
    const float platV0 = pt(t.bottomMargin) - hideShift; // край плашки у края экрана
    const float iconBase = platV0 + pt(padV);            // ближний к краю экрана край видимой иконки

    for (size_t i = 0; i < items_.size(); ++i) {
        auto& it = *items_[i];
        const float c = (float)it.restX.value();
        float a = X(c - widths[i] * 0.5f), b = X(c + widths[i] * 0.5f);
        it.slotLeft = a;
        it.slotRight = b;
        const float visible = (b - a) * pt(icon) / slot;
        const float lift = (float)bounceOffset(it); // подскок — от края экрана
        it.centerU = (a + b) * 0.5f;
        it.size = visible;
        it.farV = iconBase + lift + visible;
        it.visibleRect = toWindow(it.centerU - visible * 0.5f, it.centerU + visible * 0.5f, iconBase + lift, it.farV);
        // Картинка иконки больше видимого сквиркла на поля сетки Apple
        const float tile = visible / t.iconFraction;
        it.iconRect = RectF{it.visibleRect.cx() - tile * 0.5f, it.visibleRect.cy() - tile * 0.5f, tile, tile};
    }
    platU0_ = std::round(X(minEdge) - extra);
    platU1_ = std::round(X(maxEdge) + extra);
    platV0_ = platV0;
    platV1_ = platV0 + platterH;
    platter_ = toWindow(platU0_, platU1_, platV0_, platV1_);
    // Иконка под курсором
    hoverIndex_ = -1;
    if (hovering_) hoverIndex_ = itemAt(hoverX_, hoverY_);
    for (size_t i = 0; i < items_.size(); ++i) items_[i]->hovered = (int)i == hoverIndex_;
}

int Dock::itemAt(float x, float y) const {
    float u = 0, v = 0;
    fromWindow(x, y, u, v);
    for (size_t i = 0; i < items_.size(); ++i) {
        auto& it = *items_[i];
        if ((it.kind == PinnedEntry::Kind::Separator && !it.divider()) || it.removing) continue;
        if (u >= it.slotLeft && u < it.slotRight && v <= std::max(it.farV, platV1_) && v >= platV0_) return (int)i;
    }
    return -1;
}

void Dock::updateHitRegion() {
    std::vector<RECT> rects;
    auto pixels = [](const RectF& r) {
        return RECT{(LONG)std::floor(r.x), (LONG)std::floor(r.y), (LONG)std::ceil(r.right()), (LONG)std::ceil(r.bottom())};
    };
    // Полоска в 2 px у края экрана напротив Dock: курсор, упёртый в край, — над Dock
    const RECT strip = pixels(toWindow(platU0_, platU1_, 0, 2));
    if (hiding() && hide_.target() > 0.5 && hide_.value() > 0.95) {
        // Спрятан: только полоска — курсор, упёртый в край, показывает его
        if (lastHitRects_.size() == 1 && EqualRect(&lastHitRects_[0], &strip)) return;
        lastHitRects_ = {strip};
        SetWindowRgn(hit_, CreateRectRgnIndirect(&strip), FALSE);
        return;
    }
    // Плашка вместе с зазором до края экрана: курсор, упёртый в край у Dock, — над Dock
    rects.push_back(pixels(toWindow(platU0_, platU1_, std::min(0.0f, platV0_), platV1_)));
    for (auto& it : items_) {
        if (it->kind == PinnedEntry::Kind::Separator || it->farV <= platV1_) continue;
        rects.push_back(pixels(toWindow(it->centerU - it->size * 0.5f, it->centerU + it->size * 0.5f, platV1_ - 1, it->farV)));
    }
    // [M] И полоска у края, пока Dock выезжает или уезжает: плашка ещё (или уже) за краем экрана. Без неё в начале выезда
    // курсор, упёртый в край, проваливался в окно под Dock (видео пользователя: у развёрнутого Claude — курсор «растянуть»),
    // Dock получал WM_MOUSELEAVE, через hideDelay уезжал обратно, так и не показавшись, — и так по кругу, пока не сдвинешь мышь
    rects.push_back(strip);
    if (rects.size() == lastHitRects_.size() &&
        std::equal(rects.begin(), rects.end(), lastHitRects_.begin(), [](const RECT& a, const RECT& b) { return EqualRect(&a, &b); }))
        return;
    lastHitRects_ = rects;
    const auto& dt = env_.cfg->theme().dock;
    const int rad = (int)std::round(pt(dt.cornerRadiusRatio * iconPt()) * 2);
    HRGN rgn = CreateRoundRectRgn(rects[0].left, rects[0].top, rects[0].right + 1, rects[0].bottom + 1, rad, rad);
    for (size_t i = 1; i < rects.size(); ++i) {
        HRGN r = CreateRectRgnIndirect(&rects[i]);
        CombineRgn(rgn, rgn, r, RGN_OR);
        DeleteObject(r);
    }
    SetWindowRgn(hit_, rgn, FALSE); // система владеет rgn
}

void Dock::render(const std::wstring& fpsText) {
    ghost_.render();
    genie_.render();
    if (!dirty_ || fullscreenHidden_ || !surface_.hwnd()) return;
    if (!surface_.ready()) return; // очередь занята — попробуем на следующем тике
    dirty_ = false;
    ++g_stats.dockRenders;
    layout();
    updateHitRegion();

    // Следим за изменениями фона только там, где стекло его действительно видит
    if (backdrop_ && backdropRegion_ >= 0) {
        const GlassStyle& gs = env_.cfg->glass();
        const auto& dk = env_.cfg->theme().dock;
        float m = pt(gs.refraction + gs.blur * 3 + 8);
        float farEdge = platV1_; // («far» — макрос Windows)
        for (auto& it : items_) farEdge = std::max(farEdge, it->farV);
        // Подпись — дальше от края экрана: над значком или (Dock слева и справа) сбоку от него
        if (tipOpacity_.value() > 0.002 || hovering_)
            farEdge += pt(dk.tooltipGap) + (vertical() ? pt(dk.tooltipMaxWidth + dk.tooltipPaddingH * 2) : pt(40));
        const RectF wr = toWindow(platU0_ - m, platU1_ + m, platV0_ - m, farEdge + m);
        RECT watch{(LONG)std::floor(wr.x), (LONG)std::floor(wr.y), (LONG)std::ceil(wr.right()), (LONG)std::ceil(wr.bottom())};
        backdrop_->setRegionWatch(backdropRegion_, watch);
    }

    const auto& theme = env_.cfg->theme();
    const auto& t = theme.dock;
    const auto& mo = env_.cfg->motion().dock;
    const GlassStyle& style = env_.cfg->glass();
    const Palette& pal = env_.cfg->palette();
    auto* d2d = env_.dev->d2d.Get();
    const UINT W = surface_.width(), H = surface_.height();

    BackdropView bg;
    if (backdrop_ && backdropRegion_ >= 0) {
        SIZE bgSize = backdrop_->regionSize(backdropRegion_);
        bg = BackdropView{backdrop_->regionSrv(backdropRegion_), (UINT)bgSize.cx, (UINT)bgSize.cy, 0, 0};
        if (ID3D11ShaderResourceView* g = genieBackdrop()) bg.srv = g; // окно уходит под стекло — сквозь него видно
    }

    ID3D11RenderTargetView* rtv = surface_.beginFrame();
    GlassShape plat;
    plat.rect = platter_;
    plat.radius = std::min(pt(t.cornerRadiusRatio * iconPt()), std::min(platter_.w, platter_.h) * 0.5f); // [M] 0.7 значка
    plat.cornerExponent = t.cornerExponent; // [M] непрерывный угол: суперэллипс с показателем 2.6 (Mac пользователя)
    env_.glass->draw(rtv, W, H, bg, style, plat, scale_, theme.glassDebug);

    d2d->SetTarget(surface_.d2dTarget());
    d2d->BeginDraw();
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());

    // [M] Тёмное оформление: разделитель и точки — свет, прибавленный к стеклу (стекло +67 и +123 в каждом канале и над тёмными,
    // и над яркими обоями). В светлом — цвета палитры
    const bool addLight = env_.cfg->isDark();
    // Разделитель — поперёк Dock
    for (auto& it : items_) {
        if (it->kind != PinnedEntry::Kind::Separator || it->dragging || it->landing) continue;
        const float cu = (it->slotLeft + it->slotRight) * 0.5f, cv = (platV0_ + platV1_) * 0.5f;
        const float len = pt(iconPt()) * t.separatorHeightFraction, width = std::max(1.0f, std::round(pt(t.separatorWidth)));
        Color sc = addLight ? Color{1, 1, 1, t.separatorAddDark} : pal.separator;
        sc.a *= (float)std::clamp(it->slot.value(), 0.0, 1.0);
        brush_->SetColor(toD2D(sc));
        if (addLight) d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
        // На целых точках экрана [M]: у Mac линия ровно в 1 px, а не размытая на два
        const float u0 = std::round(cu - width * 0.5f);
        d2d->FillRectangle(toD2D(toWindow(u0, u0 + width, cv - len * 0.5f, cv + len * 0.5f)), brush_.Get());
        d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    }
    // Иконки
    for (auto& it : items_) {
        if (it->kind == PinnedEntry::Kind::Separator || !it->tile || it->dragging || it->landing) continue;
        const RectF& r = it->iconRect;
        if (r.w < 0.5f) continue;
        d2d->DrawBitmap(it->tile.Get(), toD2D(r), 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr);
        float darken = (float)(it->press.value() * mo.pressDarken) * springLit(*it);
        if (darken > 0.002f) {
            d2d->SetAntialiasMode(D2D1_ANTIALIAS_MODE_ALIASED);
            brush_->SetColor(D2D1::ColorF(0, 0, 0, darken));
            d2d->FillOpacityMask(it->tile.Get(), brush_.Get(), toD2D(r), nullptr);
            d2d->SetAntialiasMode(D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
        }
    }
    // Индикаторы запущенных приложений
    for (auto& it : items_) {
        float a = (float)it->dot.value();
        if (a < 0.002f || it->dragging || it->landing || !t.showDots) continue;
        Color c = addLight ? Color{1, 1, 1, t.dotAddDark} : pal.dot; // [M] цвет — по оформлению, а не по обоям под плашкой
        c.a *= a;
        brush_->SetColor(toD2D(c));
        if (addLight) d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
        // Точка — между значком и краем экрана, по целым точкам (у Mac — ровный круг 4 × 4 px)
        const float rr = pt(t.dotSize) * 0.5f;
        d2d->FillEllipse(D2D1::Ellipse(toWindow(std::round(it->centerU), platV0_ + pt(t.dotOffset)), rr, rr), brush_.Get());
        d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    }
    if (!fpsText.empty() && fpsFormat_) {
        brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.9f));
        d2d->DrawTextW(fpsText.c_str(), (UINT32)fpsText.size(), fpsFormat_.Get(),
                       D2D1::RectF(platter_.x, platter_.y - pt(18), platter_.x + pt(300), platter_.y - pt(4)), brush_.Get());
    }
    d2d->EndDraw();

    // Подпись над иконкой
    // Пока открыто меню значка или Dock, подписи нет — как у Mac
    const bool menuOpen = env_.menus && env_.menus->tracking() && !env_.menus->bar();
    updatePreview(menuOpen);
    // Над значком открыта панель его окон — подписи нет (в панели и так имя программы и окон)
    const bool showTip = hovering_ && hoverIndex_ >= 0 && pressIndex_ < 0 && !dragItem_ && !menuOpen && !items_[hoverIndex_]->name().empty() &&
                         !previewShownFor(items_[hoverIndex_].get()) && !aimHolding_;
    if (showTip) {
        tipIndex_ = hoverIndex_;
        const std::wstring& name = items_[tipIndex_]->name();
        if (name != tipText_ || !tipLayout_) {
            tipText_ = name;
            tipLayout_.Reset();
            // Сбоку от значка (Dock слева и справа) подпись не шире tooltipMaxWidth — длинное имя с многоточием
            tipLayout_ = design().layout(tipFont_, tipText_, vertical() ? pt(t.tooltipMaxWidth) : 2000, 200);
            // Текст от верхнего края блока (формат по умолчанию центрирует по высоте 200 px — отсюда был сдвиг на иконку)
            if (tipLayout_) tipLayout_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
            if (tipLayout_ && vertical()) {
                ComPtr<IDWriteInlineObject> dots;
                env_.dev->dwrite->CreateEllipsisTrimmingSign(tipFont_.format.Get(), &dots);
                DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
                tipLayout_->SetTrimming(&trim, dots.Get());
            }
        }
    }
    tipOpacity_.setTarget(showTip ? 1.0 : 0.0, mo.tooltipFade);
    if (!tipOpacity_.resting()) dirty_ = true;
    float tipA = (float)clamp01(tipOpacity_.value());
    if (tipA > 0.002f && tipLayout_ && tipIndex_ >= 0 && tipIndex_ < (int)items_.size()) {
        DWRITE_TEXT_METRICS tm{};
        tipLayout_->GetMetrics(&tm);
        const DockItem& ti = *items_[tipIndex_];
        float w = tm.width - tipFont_.tracking + pt(t.tooltipPaddingH) * 2;
        float h = tm.height + pt(t.tooltipPaddingV) * 2;
        // Над значком (Dock внизу) или сбоку от него, по его середине (Dock слева и справа)
        const D2D1_POINT_2F at = toWindow(ti.centerU, std::max(ti.farV, platV1_) + pt(t.tooltipGap));
        float x = std::clamp(at.x - w * 0.5f, 2.0f, (float)W - w - 2.0f);
        float y = at.y - h;
        if (vertical()) {
            x = edge_ == DockEdge::Left ? at.x : at.x - w;
            y = std::clamp(at.y - h * 0.5f, 2.0f, (float)H - h - 2.0f);
        }
        GlassShape tip;
        tip.rect = RectF{std::round(x), std::round(y), std::round(w), std::round(h)};
        tip.radius = h * 0.5f;
        tip.cornerExponent = 2.0f;
        tip.opacity = tipA;
        tip.blurOverride = theme.tooltipGlass.blur;
        tip.bezelOverride = theme.tooltipGlass.bezel;
        tip.refractionOverride = theme.tooltipGlass.refraction;
        tip.tintBoost = theme.tooltipGlass.tintBoost;
        env_.glass->draw(rtv, W, H, bg, style, tip, scale_, GlassDebug::Off);
        d2d->BeginDraw();
        d2d->SetTransform(D2D1::Matrix3x2F::Identity());
        Color tc = pal.tooltipText;
        tc.a *= tipA;
        brush_->SetColor(toD2D(tc));
        d2d->DrawTextLayout(D2D1::Point2F(tip.rect.x + pt(t.tooltipPaddingH), tip.rect.y + pt(t.tooltipPaddingV)),
                            tipLayout_.Get(), brush_.Get());
        d2d->EndDraw();
    }
    d2d->SetTarget(nullptr);
    if (!snapshotPath_.empty()) {
        ComPtr<ID3D11Resource> res;
        rtv->GetResource(&res);
        ComPtr<ID3D11Texture2D> tex;
        res.As(&tex);
        saveCompositePng(*env_.dev, tex.Get(), backdrop_ ? backdrop_->regionTexture(backdropRegion_) : nullptr, snapshotPath_);
        snapshotPath_.clear();
        if (snapshotDone_) {
            auto done = std::move(snapshotDone_);
            snapshotDone_ = nullptr;
            done();
        }
    }
    surface_.present();
}

DWORD Dock::testFileOver(int index, bool drop) {
    layout();
    if (index < 0 || index >= (int)items_.size()) return DROPEFFECT_NONE;
    const D2D1_POINT_2F c = toWindow(items_[(size_t)index]->centerU, (platV0_ + platV1_) * 0.5f);
    POINT p{(LONG)std::lround(c.x), (LONG)std::lround(c.y)};
    ClientToScreen(hit_, &p);
    // Файл, которого нет: бросок на значок программы открыл бы его ею — проверка бросает только на миниатюры
    const std::vector<std::wstring> files{L"C:\\TahoeShell-selftest-no-such-file.txt"};
    const DWORD effect = externalDragOver(POINTL{p.x, p.y}, files, drop);
    if (drop) externalDragLeave();
    return effect;
}

DWORD Dock::testFileBetween(int index, const std::wstring& file, bool drop) {
    layout();
    if (index < 0 || index >= (int)items_.size()) return DROPEFFECT_NONE;
    const D2D1_POINT_2F c = toWindow(items_[(size_t)index]->slotRight, (platV0_ + platV1_) * 0.5f);
    POINT p{(LONG)std::lround(c.x), (LONG)std::lround(c.y)};
    ClientToScreen(hit_, &p);
    const DWORD effect = externalDragOver(POINTL{p.x, p.y}, {file}, drop);
    if (drop) externalDragLeave();
    return effect;
}

int Dock::testItemWithWindow(HWND window, bool thumbnail) {
    for (size_t k = 0; k < items_.size(); ++k) {
        const DockItem& it = *items_[k];
        if (it.removing) continue;
        if (thumbnail ? it.kind == PinnedEntry::Kind::Window && it.window == window
                      : it.kind == PinnedEntry::Kind::App && std::find(it.windows.begin(), it.windows.end(), window) != it.windows.end())
            return (int)k;
    }
    return -1;
}

void Dock::testEdge(bool touching) {
    if (touching) {
        edgeHover_ = true;
        edgeTime_ = 0;
    } else {
        edgeHover_ = false;
    }
    markDirty();
}

void Dock::testBeginReveal() {
    hide_.setTarget(0.0, env_.cfg->motion().dock.autohideSlide);
    markDirty();
}

bool Dock::testEdgeCatches() {
    layout();
    updateHitRegion();
    const D2D1_POINT_2F p = toWindow((platU0_ + platU1_) * 0.5f, 0.5f);
    HRGN rgn = CreateRectRgn(0, 0, 0, 0);
    const bool inside = GetWindowRgn(hit_, rgn) != ERROR && PtInRegion(rgn, (int)p.x, (int)p.y);
    DeleteObject(rgn);
    return inside;
}

Dock::TestInfo Dock::testInfo() {
    layout();
    TestInfo t;
    t.hoverIndex = hoverIndex_;
    t.iconSize = env_.cfg->theme().dock.iconSize;
    t.genie = genie_.active();
    t.geniePrepared = genie_.tookPrepared();
    t.genieStandIn = lastStandIn_;
    t.genieStandBy = lastStandIn_ && lastStandBy_;
    t.standInFrom = standInFrom_;
    t.watchShownAt = genie_.watchShownAt();
    t.genieUnderlay = genie_.underlayShown();
    t.genieToIcon = lastGenieToIcon_;
    t.reverseTo = lastReverseTo_;
    t.standInTo = standInTo_;
    t.landing = landingItem_ != nullptr;
    t.backdropRegion = backdropRegion_;
    t.springFired = springFired_;
    for (size_t k = 0; k < items_.size(); ++k)
        if (items_[k].get() == springItem_) t.springIndex = (int)k;
    for (auto& it : items_)
        if (it->kind == PinnedEntry::Kind::Window && !it->removing) ++t.windowItems;
    if (hoverIndex_ >= 0) t.hoverName = items_[hoverIndex_]->name();
    t.tooltip = tipText_;
    t.tooltipOpacity = (float)tipOpacity_.value();
    t.magnify = (float)magnify_.value();
    t.hide = (float)hide_.value();
    if (dragItem_) t.dragging = dragItem_->name();
    t.platter = platter_;
    for (auto& it : items_) {
        t.names.push_back(it->kind == PinnedEntry::Kind::Separator ? L"|" : it->name());
        t.icons.push_back(it->visibleRect);
        t.pinned.push_back(it->pinned);
        t.attention.push_back(it->bounce == DockItem::Bounce::Attention && (it->bounceEnd < 0 || it->bounceTime < it->bounceEnd));
    }
    return t;
}

bool Dock::testNarrowAxis() {
    if (!testMode_) return false;
    const float from = axisFrom_, to = axisTo_, x = hoverX_, y = hoverY_, savedScale = scale_;
    const auto oldMagnify = magnify_;
    bool ok = true;
    auto reset = [&] { for (auto& it : items_) it->placed = false; };
    for (float scale : {1.0f, 1.25f, 1.5f, 2.0f}) {
        scale_ = scale;
        for (float span : {390.0f, 768.0f, 1080.0f, 1440.0f}) {
            axisFrom_ = 17;
            axisTo_ = axisFrom_ + span;
            reset();
            magnify_.snap(1);
            for (float ratio : {0.0f, 0.5f, 1.0f}) {
                auto p = toWindow(axisFrom_ + span * ratio, 0);
                hoverX_ = p.x;
                hoverY_ = p.y;
                layout();
                ok &= platU0_ >= axisFrom_ && platU1_ <= axisTo_ && platU1_ > platU0_;
            }
        }
    }
    axisFrom_ = from; axisTo_ = to;
    hoverX_ = x; hoverY_ = y; scale_ = savedScale;
    magnify_ = oldMagnify;
    reset();
    layout();
    return ok;
}

void Dock::testMouse(UINT msg, float fractionX, float dyPt) {
    layout();
    const D2D1_POINT_2F p = toWindow(platU0_ + (platU1_ - platU0_) * fractionX, (platV0_ + platV1_) * 0.5f + pt(dyPt));
    const int x = (int)std::round(p.x), y = (int)std::round(p.y);
    WPARAM keys = (msg == WM_MOUSEMOVE && pressIndex_ >= 0) ? MK_LBUTTON : 0;
    onHitMessage(msg, keys, MAKELPARAM(x, y));
}

void Dock::testMousePx(UINT msg, int x, int y) {
    layout();
    onHitMessage(msg, 0, MAKELPARAM(x, y));
}

void Dock::requestSnapshot(std::wstring path, std::function<void()> done) {
    snapshotPath_ = std::move(path);
    snapshotDone_ = std::move(done);
    markDirty();
}

void Dock::simulateHover(float fraction) {
    layout();
    hovering_ = true;
    const D2D1_POINT_2F p = toWindow(platU0_ + (platU1_ - platU0_) * fraction, (platV0_ + platV1_) * 0.5f);
    hoverX_ = p.x;
    hoverY_ = p.y;
    magnify_.snap(1.0);
    markDirty();
}

// ───────────────────────────── ввод ─────────────────────────────

LRESULT CALLBACK Dock::visualProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCHITTEST) return HTTRANSPARENT;
    if (msg == WM_MOUSEACTIVATE) return MA_NOACTIVATE;
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT CALLBACK Dock::hitProc(HWND hwnd, UINT msg, WPARAM wp, LPARAM lp) {
    if (msg == WM_NCCREATE) {
        auto cs = reinterpret_cast<CREATESTRUCTW*>(lp);
        SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(cs->lpCreateParams));
    }
    auto self = reinterpret_cast<Dock*>(GetWindowLongPtrW(hwnd, GWLP_USERDATA));
    if (self && self->hit_ == hwnd) return self->onHitMessage(msg, wp, lp);
    return DefWindowProcW(hwnd, msg, wp, lp);
}

LRESULT Dock::onHitMessage(UINT msg, WPARAM wp, LPARAM lp) {
    const auto& mo = env_.cfg->motion().dock;
    switch (msg) {
    case WM_DPICHANGED:
        if (env_.appWindow && LOWORD(wp) != monitor_.dpi) PostMessageW(env_.appWindow, WM_APP_MONITOR_DPI, 0, 0);
        return 0;
    case WM_MOUSEACTIVATE:
        return MA_NOACTIVATE;
    case WM_SETCURSOR: {
        // Над разделителем — курсор «растянуть» поперёк Dock: за разделитель меняется размер Dock (как в macOS)
        POINT p;
        GetCursorPos(&p);
        ScreenToClient(hit_, &p);
        if (resizing_ || (LOWORD(lp) == HTCLIENT && separatorAt((float)p.x, (float)p.y) >= 0)) {
            SetCursor(LoadCursorW(nullptr, vertical() ? IDC_SIZEWE : IDC_SIZENS));
            return TRUE;
        }
        break;
    }
    case WM_MOUSEMOVE: {
        if (!tracking_ && !testMode_) {
            TRACKMOUSEEVENT tme{sizeof(tme), TME_LEAVE, hit_, 0};
            TrackMouseEvent(&tme);
            tracking_ = true;
        }
        if (resizing_) {
            const auto& t = env_.cfg->theme().dock;
            // Дальний от края экрана край плашки идёт за курсором: подбираем размер иконки, при котором толщина плашки
            // больше исходной на сдвиг курсора от края (v не зависит от того, что окно на время выросло)
            float cu = 0, cv = 0;
            fromWindow((float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp), cu, cv);
            float want = t.platterHeightFor(resizeStartSize_) + (cv - resizeStartV_) / scale_;
            float size = want - 2 * t.paddingVMax;                       // если поля упёрлись в предел
            if (t.paddingVRatio * size < t.paddingVMax) size = want / (1 + 2 * t.paddingVRatio);
            size = std::clamp(size, t.minIconSize, t.maxIconSize);
            env_.cfg->setDockIconSizeLive(size);
            markDirty();
            return 0;
        }
        syncPressIndex();
        if (pressIndex_ >= 0 || dragItem_) {
            POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            if (!dragItem_ && pressIndex_ < (int)items_.size()) {
                const float dx = (float)(p.x - pressPt_.x), dy = (float)(p.y - pressPt_.y);
                auto k = items_[pressIndex_]->kind;
                if (std::hypot(dx, dy) > pt(5) && (k == PinnedEntry::Kind::App || k == PinnedEntry::Kind::Stack || items_[pressIndex_]->divider()))
                    startDrag(pressIndex_, p);
            }
            if (dragItem_) {
                updateDrag(p);
                return 0;
            }
        }
        if (hiding() && hide_.target() > 0.5) {
            if (!edgeHover_) {
                edgeHover_ = true;
                edgeTime_ = 0;
                markDirty();
            }
            return 0;
        }
        leaveTime_ = 0;
        hoverX_ = (float)GET_X_LPARAM(lp);
        hoverY_ = (float)GET_Y_LPARAM(lp);
        {
            POINT sp{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            ClientToScreen(hit_, &sp);
            recordTrail(sp);
        }
        // Курсор должен быть над самим Dock (плашка или поднятая иконка), а не просто в окне
        {
            POINT pnt{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
            bool inside = false;
            for (auto& r : lastHitRects_)
                if (PtInRect(&r, pnt)) { inside = true; break; }
            if (!inside && !lastHitRects_.empty() && GetCapture() != hit_) {
                if (hovering_) {
                    hovering_ = false;
                    magnify_.setTarget(0.0, mo.magnifyExit);
                    markDirty();
                }
                return 0;
            }
        }
        if (!hovering_) {
            hovering_ = true;
            keepOnTop(); // окно «поверх всех» могло стать выше без смены активного (подписи над значками — под ним)
            magnify_.setTarget(1.0, mo.magnifyEnter);
            // WM_MOUSELEAVE иногда теряется (уход во время нажатия, смена формы окна под курсором) —
            // пока Dock увеличен, сверяем положение курсора сами
            if (!testMode_) SetTimer(hit_, kTimerHoverCheck, env_.cfg->motion().dock.hoverCheckMs, nullptr);
        }
        markDirty();
        return 0;
    }
    case WM_TIMER:
        if (wp == kTimerHoverCheck) checkHover();
        if (wp == kTimerAim) {
            KillTimer(hit_, kTimerAim);
            // Замер по пути к панели: вершина треугольника догнала курсор — проверка в updatePreview отдаст значок под ним
            recordTrail(trail_.empty() ? POINT{} : trail_.back().p);
            markDirty();
        }
        if (wp == kTimerPreview) {
            KillTimer(hit_, kTimerPreview);
            for (auto& it : items_)
                if (it.get() == previewCand_) showPreviewFor(previewCand_);
        }
        if (wp == kTimerStandBy) {
            KillTimer(hit_, kTimerStandBy);
            if (std::exchange(standByTimer_,false)) refreshStandBy();
        }
        if (wp == kTimerReveal) {
            KillTimer(hit_, kTimerReveal);
            revealQuiet();
        }
        if (wp == kTimerRefit) {
            KillTimer(hit_, kTimerRefit);
            refitMaximized();
        }
        if (wp == kTimerHideAnim) {
            KillTimer(hit_, kTimerHideAnim);
            restoreHiddenAnimations();
        }
        if (wp == kTimerWatchSettle) {
            KillTimer(hit_, kTimerWatchSettle);
            genie_.settleFastShow(watchedWindow_);
            genie_.settleUnderlay(watchedWindow_);
        }
        if (wp == kTimerArm) {
            KillTimer(hit_, kTimerArm);
            const ULONGLONG now = GetTickCount64();
            if (now < armResumeAt_) {
                SetTimer(hit_, kTimerArm, (UINT)(armResumeAt_ - now), nullptr);
            } else if (genie_.armSuspended()) {
                genie_.resumeArm();
                armedMoved(); // окно, пока анимации были включены, развернули или сдвинули — его новое место и картинка
            }
        }
        if (wp == kTimerTrash) {
            KillTimer(hit_, kTimerTrash);
            queryTrash();
        }
        return 0;
    case WM_APP_TRASH: {
        // Сами события не нужны — только «что-то изменилось»; разделяемую память уведомления освобождаем
        PIDLIST_ABSOLUTE* pidls = nullptr;
        LONG event = 0;
        if (HANDLE lock = SHChangeNotification_Lock((HANDLE)wp, (DWORD)lp, &pidls, &event)) SHChangeNotification_Unlock(lock);
        SetTimer(hit_, kTimerTrash, kTrashSettleMs, nullptr);
        return 0;
    }
    case WM_APP_GENIE_WATCHED:
        watchedWindow_ = reinterpret_cast<HWND>(lp);
        SetTimer(hit_, kTimerWatchSettle, kWatchSettleMs, nullptr);
        return 0;
    case WM_APP_TRASH_STATE:
        trashQuery_ = false;
        if ((int)wp != trashFull_) {
            trashFull_ = (int)wp;
            for (auto& it : items_)
                if (it->kind == PinnedEntry::Kind::Trash) requestIcon(*it);
        }
        if (trashAgain_) {
            trashAgain_ = false;
            queryTrash();
        }
        return 0;
    case WM_MOUSELEAVE:
        tracking_ = false;
        trail_.clear(); // вернётся — след начнётся заново (старая точка дала бы ложный треугольник)
        edgeHover_ = edgeHook_; // курсор ещё у края (хук) — окно под Dock могло перехватить его своей рамкой
        if (!edgeHook_) edgeTime_ = 0;
        if (GetCapture() == hit_) return 0;
        hovering_ = false;
        magnify_.setTarget(0.0, mo.magnifyExit);
        markDirty();
        return 0;
    case WM_LBUTTONDOWN: {
        layout();
        closePreview();
        int idx = itemAt((float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp));
        if (idx < 0 && separatorAt((float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp)) >= 0) {
            resizing_ = true;
            resizeStartSize_ = env_.cfg->theme().dock.iconSize;
            float su = 0;
            fromWindow((float)GET_X_LPARAM(lp), (float)GET_Y_LPARAM(lp), su, resizeStartV_);
            positionWindows(); // окно сразу под самый большой размер
            if (!testMode_) SetCapture(hit_);
            return 0;
        }
        pressIndex_ = idx;
        pressItem_ = idx >= 0 ? items_[idx].get() : nullptr;
        pressPt_ = POINT{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (idx >= 0) items_[idx]->press.setTarget(1.0, mo.press);
        if (!testMode_) SetCapture(hit_); // в самопроверке настоящая мышь не должна вмешиваться
        markDirty();
        return 0;
    }
    case WM_LBUTTONUP: {
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        if (resizing_) {
            if (GetCapture() == hit_) ReleaseCapture();
            finishResize();
            return 0;
        }
        syncPressIndex(); // пока держали, значки могли вставить перед нажатым — номер указывал бы на соседа
        int pressed = pressIndex_;
        pressIndex_ = -1;
        pressItem_ = nullptr;
        if (dragItem_) {
            endDrag(p);
            if (GetCapture() == hit_) ReleaseCapture();
            return 0;
        }
        if (GetCapture() == hit_) ReleaseCapture();
        int idx = itemAt((float)p.x, (float)p.y);
        if (pressed >= 0 && pressed < (int)items_.size()) {
            items_[pressed]->press.setTarget(0.0, mo.press);
            if (idx == pressed) {
                // ⌘-щелчок у Mac (⌘ = Ctrl) — показать программу или папку стопки в Проводнике, не открывая её
                const DockItem& it = *items_[idx];
                const std::wstring where = it.kind == PinnedEntry::Kind::App     ? it.entry.exe
                                           : it.kind == PinnedEntry::Kind::Stack ? it.entry.launch
                                                                                 : std::wstring();
                if (!testMode_ && GetKeyState(VK_CONTROL) < 0 && !where.empty()) revealInExplorer(where);
                else clickItem(idx);
            }
        }
        checkHover(); // отпустили за пределами Dock — WM_MOUSELEAVE уже не придёт
        markDirty();
        return 0;
    }
    case WM_CAPTURECHANGED:
        if (resizing_) finishResize();
        if (dragItem_) {
            POINT p;
            GetCursorPos(&p);
            ScreenToClient(hit_, &p);
            endDrag(p);
        }
        syncPressIndex();
        if (pressIndex_ >= 0 && pressIndex_ < (int)items_.size()) items_[pressIndex_]->press.setTarget(0.0, mo.press);
        pressIndex_ = -1;
        pressItem_ = nullptr;
        checkHover();
        markDirty();
        return 0;
    case WM_RBUTTONUP: {
        closePreview();
        const float x = (float)GET_X_LPARAM(lp), y = (float)GET_Y_LPARAM(lp);
        int idx = itemAt(x, y);
        POINT p{GET_X_LPARAM(lp), GET_Y_LPARAM(lp)};
        ClientToScreen(hit_, &p);
        if (idx >= 0) showContextMenu(idx, p);
        else if (platter_.contains(x, y)) showDockMenu(p); // разделитель или пустое место плашки — меню Dock
        return 0;
    }
    }
    return DefWindowProcW(hit_, msg, wp, lp);
}

void Dock::finishResize() {
    resizing_ = false;
    const auto& t = env_.cfg->theme().dock;
    const float size = std::round(t.iconSize * 2) / 2;
    positionWindows();
    markDirty();
    // Сохраняем в личные настройки; перечитывание конфига пересоберёт плитки под новый размер
    if (env_.setUser && !testMode_) {
        env_.setUser("theme.dock.magnifiedSize", Json((double)std::round(t.magnifiedSize * 2) / 2));
        env_.setUser("theme.dock.iconSize", Json((double)size));
    } else {
        applyConfig();
    }
}

int Dock::separatorAt(float x, float y) const {
    float u = 0, v = 0;
    fromWindow(x, y, u, v);
    if (v < platV0_ || v > platV1_) return -1;
    for (size_t i = 0; i < items_.size(); ++i) {
        auto& it = *items_[i];
        if (it.kind != PinnedEntry::Kind::Separator || it.divider()) continue;
        if (u >= it.slotLeft - pt(3) && u <= it.slotRight + pt(3)) return (int)i;
    }
    return -1;
}

void Dock::checkHover() {
    if (testMode_ || !hit_) return;
    if (!hovering_) {
        KillTimer(hit_, kTimerHoverCheck);
        return;
    }
    if (GetCapture() == hit_ || dragItem_) return;             // жест ещё идёт
    if (env_.menus && env_.menus->tracking() && !env_.menus->bar()) return; // открыто меню иконки
    POINT p;
    GetCursorPos(&p);
    ScreenToClient(hit_, &p);
    bool inside = false;
    for (auto& r : lastHitRects_)
        if (PtInRect(&r, p)) {
            inside = true;
            break;
        }
    if (inside) return;
    KillTimer(hit_, kTimerHoverCheck);
    hovering_ = false;
    tracking_ = false;
    edgeHover_ = edgeHook_; // как по WM_MOUSELEAVE: курсор ушёл и с края — иначе спрятавшийся Dock не уезжал бы
    edgeTime_ = 0;
    magnify_.setTarget(0.0, env_.cfg->motion().dock.magnifyExit);
    markDirty();
}

// ───────────────────────────── файлы из Проводника ─────────────────────────────

// IDropTarget окна ввода: файл на иконку — открыть этим приложением, на Корзину — в Корзину,
// между иконками — закрепить в Dock.
class Dock::DropTarget : public IDropTarget {
public:
    explicit DropTarget(Dock* dock) : dock_(dock) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (riid == IID_IUnknown || riid == IID_IDropTarget) {
            *out = static_cast<IDropTarget*>(this);
            AddRef();
            return S_OK;
        }
        *out = nullptr;
        return E_NOINTERFACE;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --refs_;
        if (!r) delete this;
        return r;
    }
    HRESULT STDMETHODCALLTYPE DragEnter(IDataObject* data, DWORD, POINTL pt, DWORD* effect) override {
        files_ = readFiles(data);
        *effect = files_.empty() ? DROPEFFECT_NONE : dock_->externalDragOver(pt, files_, false);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragOver(DWORD, POINTL pt, DWORD* effect) override {
        *effect = files_.empty() ? DROPEFFECT_NONE : dock_->externalDragOver(pt, files_, false);
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE DragLeave() override {
        dock_->externalDragLeave();
        files_.clear();
        return S_OK;
    }
    HRESULT STDMETHODCALLTYPE Drop(IDataObject* data, DWORD, POINTL pt, DWORD* effect) override {
        files_ = readFiles(data);
        *effect = files_.empty() ? DROPEFFECT_NONE : dock_->externalDragOver(pt, files_, true);
        dock_->externalDragLeave();
        files_.clear();
        return S_OK;
    }

private:
    static std::vector<std::wstring> readFiles(IDataObject* data) {
        std::vector<std::wstring> out;
        FORMATETC fmt{CF_HDROP, nullptr, DVASPECT_CONTENT, -1, TYMED_HGLOBAL};
        STGMEDIUM med{};
        if (FAILED(data->GetData(&fmt, &med))) return out;
        if (auto drop = static_cast<HDROP>(GlobalLock(med.hGlobal))) {
            UINT n = DragQueryFileW(drop, 0xFFFFFFFF, nullptr, 0);
            for (UINT i = 0; i < n; ++i) {
                wchar_t path[MAX_PATH * 2];
                if (DragQueryFileW(drop, i, path, (UINT)std::size(path))) out.push_back(path);
            }
            GlobalUnlock(med.hGlobal);
        }
        ReleaseStgMedium(&med);
        return out;
    }
    Dock* dock_;
    std::atomic<ULONG> refs_{1};
    std::vector<std::wstring> files_;
};

void Dock::registerDrop() {
    dropTarget_ = new DropTarget(this);
    if (FAILED(RegisterDragDrop(hit_, dropTarget_))) TLOG("dock: RegisterDragDrop failed");
}

void Dock::revokeDrop() {
    if (hit_) RevokeDragDrop(hit_);
    if (dropTarget_) dropTarget_->Release();
    dropTarget_ = nullptr;
}

namespace {

std::wstring resolveShortcut(const std::wstring& lnk) {
    ComPtr<IShellLinkW> link;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link)))) return {};
    ComPtr<IPersistFile> file;
    if (FAILED(link.As(&file)) || FAILED(file->Load(lnk.c_str(), STGM_READ))) return {};
    wchar_t target[MAX_PATH * 2] = {};
    if (FAILED(link->GetPath(target, (int)std::size(target), nullptr, SLGP_RAWPATH))) return {};
    return target;
}

std::wstring extOf(const std::wstring& path) {
    size_t dot = path.find_last_of(L'.');
    size_t slash = path.find_last_of(L"\\/");
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) return {};
    return toLower(path.substr(dot));
}

// [M] Что можно оставить в Dock, бросив между значками: программы, их ярлыки и папки — как у Mac (документ слева от
// разделителя не встаёт). Раньше закреплялся любой файл: у пользователя в Dock сам собой оказался en.json — файл,
// который несли мимо Dock и отпустили над ним
bool keepableInDock(const std::wstring& f) {
    const DWORD attr = GetFileAttributesW(f.c_str());
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY)) return true;
    const std::wstring ext = extOf(f);
    return ext == L".exe" || ext == L".lnk" || ext == L".appref-ms";
}

} // namespace

DWORD Dock::externalDragOver(POINTL screen, const std::vector<std::wstring>& files, bool drop) {
    POINT p{screen.x, screen.y};
    ScreenToClient(hit_, &p);
    layout();
    hovering_ = true;
    hoverX_ = (float)p.x;
    hoverY_ = (float)p.y;
    magnify_.setTarget(1.0, env_.cfg->motion().dock.magnifyEnter);
    int idx = itemAt((float)p.x, (float)p.y);
    float pu = 0, pv = 0;
    fromWindow((float)p.x, (float)p.y, pu, pv);
    // Над самой иконкой (не у края слота) — действие с этим приложением
    DockItem* target = nullptr;
    if (idx >= 0) {
        auto& it = *items_[idx];
        const float inner = it.size * 0.30f;
        if (pu > it.centerU - it.size * 0.5f + inner && pu < it.centerU + it.size * 0.5f - inner) target = &it;
    }
    for (auto& it : items_) it->press.setTarget(it.get() == target ? 0.6 : 0.0, env_.cfg->motion().dock.press);
    if (target != springItem_) {
        // Новый значок под файлом — ожидание «пружины» заново (springTick); есть ли что делать — один раз (папка — диск)
        springItem_ = target;
        springTime_ = 0;
        springFired_ = false;
        springOk_ = target && springable(*target);
    }
    markDirty();
    // Миниатюра свёрнутого окна файл не принимает (у Mac тоже) — над ней только ждут, пока окно развернётся
    const bool keepable = std::any_of(files.begin(), files.end(), keepableInDock);
    DWORD effect = !target                                        ? (keepable ? DROPEFFECT_LINK : DROPEFFECT_NONE)
                   : target->kind == PinnedEntry::Kind::Window   ? DROPEFFECT_NONE
                   : target->kind == PinnedEntry::Kind::Trash || target->kind == PinnedEntry::Kind::Stack ? DROPEFFECT_MOVE
                                                                  : DROPEFFECT_COPY;
    if (!drop) return effect;
    springItem_ = nullptr;

    if (target && target->kind == PinnedEntry::Kind::Window) {
        // ничего: файл бросили на миниатюру окна
    } else if (target && target->kind == PinnedEntry::Kind::Stack) {
        // Файлы на стопку — переносим в эту папку (как на Mac)
        std::wstring list;
        for (auto& f : files) list += f + L'\0';
        list += L'\0';
        std::wstring dest = target->entry.launch + L'\0';
        SHFILEOPSTRUCTW op{};
        op.wFunc = FO_MOVE;
        op.pFrom = list.c_str();
        op.pTo = dest.c_str();
        op.fFlags = FOF_ALLOWUNDO;
        SHFileOperationW(&op);
    } else if (target && target->kind == PinnedEntry::Kind::Trash) {
        // В Корзину Windows (можно восстановить) — как перетаскивание в Корзину на Mac
        std::wstring list;
        for (auto& f : files) list += f + L'\0';
        list += L'\0';
        SHFILEOPSTRUCTW op{};
        op.wFunc = FO_DELETE;
        op.pFrom = list.c_str();
        op.fFlags = FOF_ALLOWUNDO;
        SHFileOperationW(&op);
    } else if (target && target->kind == PinnedEntry::Kind::App) {
        // Открыть файлы этим приложением
        std::wstring args;
        for (auto& f : files) args += L"\"" + f + L"\" ";
        std::wstring exe = target->entry.exe;
        if (!exe.empty() && fileExists(exe)) launchApp(exe, args);
        else for (auto& f : files) openShellPath(f);
    } else if (keepable) {
        // Закрепить: программы, ярлыки, папки — место между иконками (среди закреплённых)
        int end = pinnedEnd();
        int k = 0;
        for (int j = 0; j < end; ++j)
            if (items_[j]->restX.value() < pu) k = j + 1;
        for (auto& f : files) {
            if (!keepableInDock(f)) continue;
            auto item = std::make_unique<DockItem>();
            item->kind = PinnedEntry::Kind::App;
            item->pinned = true;
            std::wstring ext = extOf(f);
            std::wstring linkTarget = ext == L".lnk" ? resolveShortcut(f) : f;
            item->entry.launch = f;
            item->entry.exe = (extOf(linkTarget) == L".exe") ? toLower(linkTarget) : L"";
            item->entry.name = ext == L".exe" ? displayNameForExe(f) : L"";
            if (item->entry.name.empty()) {
                size_t slash = f.find_last_of(L"\\/");
                std::wstring name = slash == std::wstring::npos ? f : f.substr(slash + 1);
                if (!ext.empty() && name.size() > ext.size()) name.resize(name.size() - ext.size());
                item->entry.name = name;
            }
            DockStore::normalizeSteamEntry(item->entry);
            if (steam::isClient(item->entry.exe) && std::any_of(items_.begin(), items_.end(), [&](const auto& other) {
                return other->pinned && !other->removing && other->entry.exe == item->entry.exe && other->entry.args == item->entry.args;
            })) continue;
            item->slot.setEpsilon(0.001);
            item->dot.setEpsilon(0.002);
            item->press.setEpsilon(0.002);
            item->slot.snap(0);
            item->slot.setTarget(1, env_.cfg->motion().dock.slot);
            requestIcon(*item);
            items_.insert(items_.begin() + std::min(k, (int)items_.size()), std::move(item));
            ++k;
        }
        savePinned();
        onWindowsChanged(); // вдруг такое приложение уже запущено
    }
    return effect;
}

void Dock::externalDragLeave() {
    springItem_ = nullptr;
    springFired_ = false;
    for (auto& it : items_) it->press.setTarget(0.0, env_.cfg->motion().dock.press);
    hovering_ = false;
    magnify_.setTarget(0.0, env_.cfg->motion().dock.magnifyExit);
    markDirty();
}

// ─────────────────────── «пружинящие» значки (файл держат над значком) ───────────────────────
//
// [M] Как spring-loading у Mac: файл держат над значком Dock — значок темнеет (как нажатый), через springLoad.delay мигает и
// срабатывает. Запущенная программа: одно окно — оно выходит вперёд (свёрнутое — разворачивается обратным «Джинном»), окон
// несколько — «Показать все окна» (App Exposé, как у Mac), где так же держат файл над нужным окном (AppExpose). Миниатюра
// свёрнутого окна — окно разворачивается. Папка и стопка — открывается окно папки. Не запущенная программа ничего не
// делает (у Mac тоже): файл, брошенный на значок, откроется ею, как раньше.
// Вперёд окно выводит activateWindow → activateWindowNow: во время перетаскивания передний план у программы-источника
// (у неё захват мыши), и свой SetForegroundWindow Windows нам не даёт — помогает подключение к её очереди ввода
// (AttachThreadInput), прототип 02.11.2026 (docs/architecture.md → «Пружинящие значки»)

bool Dock::alive(const DockItem* it) const {
    if (!it) return false;
    for (auto& p : items_)
        if (p.get() == it) return !it->removing;
    return false;
}

bool Dock::springable(const DockItem& it) const {
    switch (it.kind) {
    case PinnedEntry::Kind::Window:
        return it.window && IsWindow(it.window);
    case PinnedEntry::Kind::Stack:
        return !it.entry.launch.empty();
    case PinnedEntry::Kind::App: {
        if (it.running()) return true;
        // Закреплённая папка (не программа) — как стопка
        if (!it.entry.exe.empty() || it.entry.launch.empty() || !it.entry.aumid.empty()) return false;
        const DWORD a = GetFileAttributesW(it.entry.launch.c_str());
        return a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY);
    }
    default:
        return false;
    }
}

float Dock::springLit(const DockItem& it) const {
    const auto& sl = env_.cfg->motion().dock.springLoad;
    if (&it != springItem_ || springFired_ || springTime_ < sl.delay) return 1.0f;
    // Мигание: каждый период — сначала погасший, потом снова тёмный (как папка Finder перед тем, как раскрыться)
    const double phase = std::fmod(springTime_ - sl.delay, sl.blinkPeriod) / sl.blinkPeriod;
    return phase < 0.5 ? 0.0f : 1.0f;
}

bool Dock::springTick(double dt) {
    const auto& sl = env_.cfg->motion().dock.springLoad;
    if (!springItem_ || springFired_ || !springOk_ || !sl.enabled) return false;
    if (!alive(springItem_)) {
        springItem_ = nullptr;
        return false;
    }
    const bool wasLit = springLit(*springItem_) > 0.5f;
    springTime_ += dt;
    if (springTime_ >= sl.delay + sl.blinks * sl.blinkPeriod) {
        springFired_ = true;
        markDirty();
        springAction(*springItem_);
        return true;
    }
    if ((springLit(*springItem_) > 0.5f) != wasLit) markDirty();
    return true; // время идёт — кадры нужны, пока ждём
}

void Dock::springAction(DockItem& it) {
    TLOG("dock: spring-loaded %s (%zu windows)", narrow(it.name()).c_str(), it.windows.size());
    if (it.kind == PinnedEntry::Kind::Window) {
        activateWindow(it.window); // обратный «Джинн» из миниатюры, как по щелчку
        return;
    }
    if (it.kind == PinnedEntry::Kind::Stack || (it.kind == PinnedEntry::Kind::App && !it.running())) {
        // Папка: окно папки (у Mac — окно Finder), в него и бросают файл. Программа, что закрылась, пока ждали, — ничего
        if (it.kind == PinnedEntry::Kind::App && !springable(it)) return;
        allowForegroundDuringDrag();
        openShellPath(it.entry.launch);
        return;
    }
    if (it.kind != PinnedEntry::Kind::App) return;
    if (showHidden(it.windows)) return; // скрытая программа («Скрыть») — её окна возвращаются
    if (it.windows.size() == 1) {
        activateWindow(it.windows.front());
        return;
    }
    // Окон несколько — какое вперёд, выбирают в «Показать все окна» (у Mac — так же)
    if (env_.showAllWindows) env_.showAllWindows(it.windows);
    else activateWindows(it.windows);
}

// ───────────────────────────── перетаскивание ─────────────────────────────

void Dock::addDivider(int after) {
    // [M] Как пустое место (spacer-tile) у Mac, но линией — разделителем Dock: после значка или в конце закреплённых;
    // дальше его перетаскивают, как значок, и убирают, вытащив из Dock или из его меню
    auto sep = std::make_unique<DockItem>();
    sep->kind = PinnedEntry::Kind::Separator;
    sep->entry.kind = PinnedEntry::Kind::Separator;
    sep->entry.divider = true;
    sep->pinned = true;
    sep->slot.setEpsilon(0.001);
    sep->slot.snap(0);
    sep->slot.setTarget(1, env_.cfg->motion().dock.slot);
    buildDividerTile(*sep);
    const int end = pinnedEnd();
    const int at = after >= 0 && after < end ? after + 1 : end;
    items_.insert(items_.begin() + at, std::move(sep));
    savePinned();
    markDirty();
}

void Dock::buildDividerTile(DockItem& item) {
    // Картинка разделителя для перетаскивания (DragGhost): линия разделителя посередине прозрачной плитки размером со значок
    const auto& t = env_.cfg->theme().dock;
    const int n = 256;
    const float visible = n * t.iconFraction;
    const int len = std::clamp((int)std::lround(visible * t.separatorHeightFraction), 4, n);
    const int w = std::max(2, (int)std::lround(visible * t.separatorWidth / std::max(1.0f, t.iconSize)));
    item.image = IconImage{};
    item.image.width = item.image.height = n;
    item.image.fromPack = true; // как есть — без подложки
    item.image.pixels.assign((size_t)n * n * 4, 0);
    const uint8_t a = 110, c = env_.cfg->isDark() ? a : 0; // премультиплицированная: белая или чёрная, полупрозрачная
    for (int y = (n - len) / 2; y < (n + len) / 2; ++y)
        for (int x = (n - w) / 2; x < (n + w) / 2; ++x) {
            uint8_t* px = &item.image.pixels[((size_t)y * n + x) * 4];
            px[0] = px[1] = px[2] = c;
            px[3] = a;
        }
    buildTile(item);
}

bool Dock::removable(const DockItem& it) const {
    // Как в macOS: Finder и Корзину из Dock не убрать
    if (it.kind == PinnedEntry::Kind::Stack || it.divider()) return true;
    if (it.kind != PinnedEntry::Kind::App) return false;
    std::wstring exe = it.entry.exe;
    return !(exe.size() >= 12 && exe.compare(exe.size() - 12, 12, L"explorer.exe") == 0);
}

bool Dock::dragInside(POINT p) const {
    const float slot = pt(env_.cfg->theme().dock.slot() * fit_);
    float u = 0, v = 0;
    fromWindow((float)p.x, (float)p.y, u, v);
    return u >= platU0_ - slot && u <= platU1_ + slot && v <= platV1_ + (platV1_ - platV0_) * 0.9f;
}

void Dock::startDrag(int index, POINT p) {
    DockItem* it = items_[index].get();
    dragItem_ = it;
    it->dragging = true;
    dragWasPinned_ = it->pinned;
    dragHomeNext_ = index + 1 < (int)items_.size() ? items_[(size_t)index + 1].get() : nullptr;
    {
        float v = 0;
        fromWindow((float)pressPt_.x, (float)pressPt_.y, dragStartU_, v);
    }
    dragMaxShift_ = 0;
    it->press.setTarget(0.0, env_.cfg->motion().dock.press);
    dragGrab_ = POINT{(LONG)std::round(p.x - it->iconRect.cx()), (LONG)std::round(p.y - it->iconRect.cy())};
    POINT c{p.x - dragGrab_.x, p.y - dragGrab_.y};
    ClientToScreen(hit_, &c);
    // Разделитель узкий — его картинка размером со значок, линия посередине
    const float size = it->divider() ? pt(iconPt()) / env_.cfg->theme().dock.iconFraction : it->iconRect.w;
    ghost_.begin(it->tile, size, c, scale_);
    markDirty();
}

void Dock::updateDrag(POINT p) {
    DockItem* it = dragItem_;
    POINT c{p.x - dragGrab_.x, p.y - dragGrab_.y};
    ClientToScreen(hit_, &c);
    ghost_.move(c);
    const bool inside = dragInside(p) || !removable(*it);
    ghost_.setRemoveLabel(!inside);
    it->slot.setTarget(inside ? 1.0 : 0.0, env_.cfg->motion().dock.slot);
    hovering_ = inside;
    magnify_.setTarget(inside ? 1.0 : 0.0, inside ? env_.cfg->motion().dock.magnifyEnter : env_.cfg->motion().dock.magnifyExit);
    float pu = 0, pv = 0;
    fromWindow((float)p.x, (float)p.y, pu, pv);
    dragMaxShift_ = std::max(dragMaxShift_, std::abs(pu - dragStartU_));
    const D2D1_POINT_2F h = toWindow(pu, (platV0_ + platV1_) * 0.5f);
    hoverX_ = h.x;
    hoverY_ = h.y;
    if (inside && (it->kind == PinnedEntry::Kind::App || it->divider())) {
        // Новое место среди приложений (до разделителя): по центрам «в покое» соседей
        auto self = std::find_if(items_.begin(), items_.end(), [it](auto& u) { return u.get() == it; });
        std::unique_ptr<DockItem> moving = std::move(*self);
        items_.erase(self);
        const int end = pinnedEnd(); // недавние справа — не место для закреплённых
        int k = 0;
        for (int j = 0; j < end; ++j)
            if (items_[j]->restX.value() < pu) k = j + 1;
        items_.insert(items_.begin() + k, std::move(moving));
    }
    markDirty();
}

void Dock::endDrag(POINT p) {
    DockItem* it = dragItem_;
    dragItem_ = nullptr;
    if (!it) return;
    it->dragging = false;
    const bool inside = dragInside(p) || !removable(*it);
    POINT screen = p;
    ClientToScreen(hit_, &screen);
    // [M] Незакреплённый значок (запущенная программа, недавняя) закрепляется, только если его и правда перенесли — дальше
    // половины места значка вдоль Dock. Раньше любой сдвиг больше 5 pt при щелчке (рука дрогнула) начинал перенос, значок
    // переезжал к закреплённым и сохранялся в user.json — Dock «сам» закреплял программы
    if (inside && !dragWasPinned_ && it->kind == PinnedEntry::Kind::App &&
        (dragMaxShift_ < pt(iconPt()) * 0.5f || it->entry.launch.empty())) { // запустить нечем (запрос UAC) — не закрепить
        auto self = std::find_if(items_.begin(), items_.end(), [it](auto& u) { return u.get() == it; });
        if (self != items_.end()) {
            std::unique_ptr<DockItem> moving = std::move(*self);
            items_.erase(self);
            auto home = std::find_if(items_.begin(), items_.end(), [this](auto& u) { return u.get() == dragHomeNext_; });
            if (!dragHomeNext_ || home == items_.end()) home = items_.begin() + std::min((int)items_.size(), runningInsertIndex());
            items_.insert(home, std::move(moving));
        }
        it->slot.setTarget(1.0, env_.cfg->motion().dock.slot);
        if (landingItem_) landingItem_->landing = false;
        landingItem_ = it;
        it->landing = true;
        layout();
        POINT home{(LONG)std::lround(it->iconRect.cx()), (LONG)std::lround(it->iconRect.cy())};
        ClientToScreen(hit_, &home);
        ghost_.flyTo(home);
        hovering_ = false;
        magnify_.setTarget(0.0, env_.cfg->motion().dock.magnifyExit);
        markDirty();
        return; // список закреплённых не менялся — не сохраняем
    }
    if (inside) {
        // Брошенное в Dock приложение закрепляется (как в macOS)
        it->pinned = true;
        it->removing = false;
        it->slot.setTarget(1.0, env_.cfg->motion().dock.slot);
        // Как у Mac: иконка не появляется на месте сразу, а прилетает туда от точки, где её отпустили
        if (landingItem_) landingItem_->landing = false;
        landingItem_ = it;
        it->landing = true;
        POINT home{(LONG)std::lround(it->iconRect.cx()), (LONG)std::lround(it->iconRect.cy())};
        ClientToScreen(hit_, &home);
        ghost_.flyTo(home);
    } else {
        ghost_.poof(screen);
        uisound::poof();
        it->pinned = false;
        if (it->running()) {
            // Запущенное приложение остаётся в Dock до закрытия — в конце списка приложений
            it->runKey = dockIdentity(identifyWindow(it->windows.front())).key();
            auto self = std::find_if(items_.begin(), items_.end(), [it](auto& u) { return u.get() == it; });
            std::unique_ptr<DockItem> moving = std::move(*self);
            items_.erase(self);
            int sep = separatorIndex();
            items_.insert(sep >= 0 ? items_.begin() + sep : items_.end(), std::move(moving));
            it->slot.setTarget(1.0, env_.cfg->motion().dock.slot);
        } else {
            it->removing = true;
            it->slot.setTarget(0.0, env_.cfg->motion().dock.slot);
        }
    }
    hovering_ = false;
    magnify_.setTarget(0.0, env_.cfg->motion().dock.magnifyExit);
    savePinned();
    markDirty();
}

bool Dock::previewShownFor(const DockItem* item) const {
    return item && item == previewShown_ && env_.previewsOpen && env_.previewsOpen();
}

void Dock::updatePreview(bool menuOpen) {
    if (!env_.showPreviews) return;
    DockItem* hovered = hovering_ && hoverIndex_ >= 0 && hoverIndex_ < (int)items_.size() ? items_[hoverIndex_].get() : nullptr;
    if (hovered != previewSuppress_) previewSuppress_ = nullptr;
    DockItem* cand = nullptr;
    // Панель — только у программ с окнами; не во время нажатия, перетаскивания, меню значка и самопроверки
    if (env_.cfg->theme().dock.windowPreviews && hovered && hovered != previewSuppress_ && pressIndex_ < 0 && !dragItem_ && !menuOpen &&
        !testMode_ && hovered->kind == PinnedEntry::Kind::App && hovered->running())
        cand = hovered;
    if (previewShown_ && !(env_.previewsOpen && env_.previewsOpen())) previewShown_ = nullptr; // закрылась сама (щелчок мимо, выбор окна)
    // [≈ подменю Mac, «menu aim»] Панель открыта, курсор ушёл с её значка наискосок к ней — над соседними значками и
    // пустым местом Dock она не переключается и не закрывается, пока курсор к ней приближается. Замер на соседнем значке
    // (aimHold) — переключается на него; ведут вдоль Dock — переключается сразу, как раньше
    // Вершина треугольника — где курсор был aimLookback назад (откуда пошёл); замер — вершина его догоняет, треугольник
    // пропадает, и панель переключается на значок под ним (будильник kTimerAim — проверить и без движения)
    if (previewShown_ && hovering_ && hovered != previewShown_ && cand != previewShown_) {
        POINT cursor{(LONG)std::lround(hoverX_), (LONG)std::lround(hoverY_)};
        ClientToScreen(hit_, &cursor);
        if (aimingAtPreview(cursor)) return; // идёт к панели — она та же; подписи соседнего значка нет (aimHolding_)
    }
    if (aimHolding_) {
        KillTimer(hit_, kTimerAim);
        aimHolding_ = false;
    }
    if (cand == previewCand_) {
        // Окна программы сменились, пока панель открыта (окно открыли или закрыли) — панель обновляется на месте
        if (cand && previewShown_ == cand) {
            std::vector<HWND> list = cand->windows;
            if (env_.tracker)
                std::stable_sort(list.begin(), list.end(),
                                 [this](HWND a, HWND b) { return env_.tracker->createdOrder(a) < env_.tracker->createdOrder(b); });
            if (list != previewWindows_) showPreviewFor(cand);
        }
        return;
    }
    previewCand_ = cand;
    if (env_.previewHover) env_.previewHover(cand != nullptr && cand == previewShown_);
    if (!cand) {
        KillTimer(hit_, kTimerPreview);
        if (env_.previewWarm) env_.previewWarm({});
        return;
    }
    if (env_.previewWarm) env_.previewWarm(cand->windows);
    // Панель уже открыта (у соседнего значка) — сразу на новый значок, без ожидания, как у панели задач Windows
    if (previewShown_) {
        KillTimer(hit_, kTimerPreview);
        showPreviewFor(cand);
        return;
    }
    SetTimer(hit_, kTimerPreview, (UINT)std::lround(env_.cfg->motion().dock.previewDelay * 1000), nullptr);
}

bool Dock::aimingAtPreview(POINT cursor) {
    if (!env_.previewRect || trail_.empty()) return false;
    const auto& wp = env_.cfg->theme().windowPreview;
    const POINT apex = trail_.front().p;
    float dist = 0;
    if (!aimsAt(apex, cursor, env_.previewRect(), edge_, pt(wp.aimSlack), pt(wp.aimStep), &dist)) return false;
    // Идёт к панели — ждать дальше; замрёт — будильник проверит снова (вершина к тому времени догонит курсор)
    SetTimer(hit_, kTimerAim, (UINT)std::lround(env_.cfg->motion().dock.previewAimHold * 1000), nullptr);
    if (!aimHolding_) TLOG("dock: the pointer heads for the window panel - it stays (%.0f px to go)", dist);
    aimHolding_ = true;
    return true;
}

void Dock::recordTrail(POINT screen) {
    const ULONGLONG now = GetTickCount64(), look = (ULONGLONG)(env_.cfg->motion().dock.previewAimLookback * 1000);
    trail_.push_back({now, screen});
    // Всё моложе look и одна точка старше (откуда пошли; после остановки — где стояли)
    while (trail_.size() >= 2 && now - trail_[1].t >= look) trail_.pop_front();
    if (trail_.size() > 256) trail_.pop_front();
}

void Dock::showPreviewFor(DockItem* item) {
    if (!item || !env_.showPreviews || !item->running()) return;
    std::vector<HWND> list = item->windows;
    // Как меню значка: по порядку открытия — карточки не переставляются, когда другое окно выходит вперёд
    if (env_.tracker)
        std::stable_sort(list.begin(), list.end(), [this](HWND a, HWND b) { return env_.tracker->createdOrder(a) < env_.tracker->createdOrder(b); });
    previewWindows_ = list;
    // Середина края значка, обращённого от края экрана (как у стопки), — над увеличенным значком
    const D2D1_POINT_2F a = toWindow(item->centerU, std::max(item->farV, platV1_));
    POINT anchor{(LONG)std::round(a.x), (LONG)std::round(a.y)};
    ClientToScreen(hit_, &anchor);
    TLOG("dock: window panel for '%s' (%zu windows, %s)", narrow(item->name()).c_str(), list.size(),
         previewShown_ == item ? "same app" : previewShown_ ? "moved from another icon" : "opened");
    previewShown_ = item;
    env_.showPreviews(list, item->name(), item->image, anchor);
    if (env_.previewHover) env_.previewHover(previewCand_ == item);
    markDirty(); // подпись над значком гаснет
}

void Dock::closePreview() {
    if (env_.previewWarm) env_.previewWarm({});
    KillTimer(hit_, kTimerPreview);
    KillTimer(hit_, kTimerAim);
    aimHolding_ = false;
    if (previewShown_ && env_.hidePreviews) env_.hidePreviews();
    previewShown_ = nullptr;
    previewSuppress_ = hovering_ && hoverIndex_ >= 0 && hoverIndex_ < (int)items_.size() ? items_[hoverIndex_].get() : nullptr;
    previewCand_ = nullptr;
}

void Dock::clickItem(int index) {
    auto& it = *items_[index];
    if (it.kind == PinnedEntry::Kind::Window) {
        // Разворачивается из миниатюры: обратный «Джинн» (Dock::restoreWithGenie — через activateWindow), без кадра окна —
        // масштабированием Windows (HSHELL_GETMINRECT)
        activateWindow(it.window);
        return;
    }
    if (it.kind == PinnedEntry::Kind::Trash) {
        openShellPath(L"shell:RecycleBinFolder");
        return;
    }
    if (it.kind == PinnedEntry::Kind::Stack) {
        // Середина края иконки, обращённого от края экрана: стопка встаёт над ней (Dock слева и справа — сбоку)
        const D2D1_POINT_2F a = toWindow(it.centerU, std::max(it.farV, platV1_));
        POINT anchor{(LONG)std::round(a.x), (LONG)std::round(a.y)};
        ClientToScreen(hit_, &anchor);
        if (env_.openStack) env_.openStack(it.entry.launch, it.name(), anchor, it.entry.sort);
        else openShellPath(it.entry.launch);
        return;
    }
    if (it.kind != PinnedEntry::Kind::App) return;
    if(isFinder(it) && it.entry.args.empty() && (env_.cfg->theme().finderEnabled ||
        std::any_of(it.windows.begin(),it.windows.end(),finder::isBrowserWindow))) {
        bool own=env_.cfg->theme().finderEnabled;
        std::vector<HWND> preferred;
        for(auto w:it.windows) if(IsWindow(w) && finder::isBrowserWindow(w)==own) preferred.push_back(w);
        if(preferred.empty()) {
            if(own) finder::launchBrowser();
            else launchApp(it.entry.launch,it.entry.args);
            if(!it.running() && env_.cfg->motion().dock.launchBounce) startBounce(it,DockItem::Bounce::Launch);
        } else if(!showHidden(preferred)) {
            HWND active=GetForegroundWindow();
            if(!active || std::find(preferred.begin(),preferred.end(),active)==preferred.end())
                activateWindow(preferred.front());
        }
        return;
    }
    if (steam::isClient(it.entry.exe) && it.entry.args.empty()) {
        // Если открыты только друзья или клиент в трее, запросить именно главное окно.
        // У уже показанного окна срабатывает обычная активация, в том числе обратный «Джинн».
        if (HWND main = steam::mainWindow(it.windows)) {
            if (!showHidden({main}, main)) activateWindow(main);
        } else {
            if (toLower(it.entry.launch).ends_with(L".lnk")) launchApp(it.entry.launch);
            else if (fileExists(it.entry.exe)) launchApp(it.entry.exe, steam::mainArgs);
            else launchApp(L"steam://open/main");
            if (!it.running() && env_.cfg->motion().dock.launchBounce) startBounce(it, DockItem::Bounce::Launch);
        }
        return;
    }
    // У «Системных настроек» открыты только «Параметры» Windows (окна под тем же значком) — щелчок открывает само приложение
    const bool onlyWindowsSettings = it.entry.aumid == L"tahoeshell.settings" && it.running() &&
                                     std::none_of(it.windows.begin(), it.windows.end(), isOwnSettingsWindow);
    if (!it.running() || onlyWindowsSettings) {
        // Обновился, пока работала оболочка (Discord ставит новую версию при каждом запуске) — запускать новую
        if (healMovedExe(it.entry)) {
            if (it.pinned) savePinned();
            requestIcon(it);
        }
        launchApp(it.entry.launch, it.entry.args);
        if (env_.cfg->motion().dock.launchBounce) startBounce(it, DockItem::Bounce::Launch);
        return;
    }
    // Скрытая программа («Скрыть») — все её окна возвращаются
    if (showHidden(it.windows)) return;
    // Как в macOS: клик по уже активному приложению ничего не сворачивает,
    // по неактивному — поднимает все его окна (не только верхнее). Активное — по настоящему активному окну (Dock фокус не
    // забирает): сведения трекера отстают, а свёрнутое последним окно Windows бывает оставляет «активным» — тогда
    // программа казалась активной, и щелчок не поднимал ни одного её окна
    HWND fg = GetForegroundWindow();
    if (HWND root = fg ? GetAncestor(fg, GA_ROOTOWNER) : nullptr) fg = root;
    const bool isActive = fg && !IsIconic(fg) && IsWindowVisible(fg) &&
                          std::find(it.windows.begin(), it.windows.end(), fg) != it.windows.end();
    bool anyShown = false;
    for (HWND w : it.windows) anyShown |= !IsIconic(w);
    if (isActive && anyShown) return;
    // [M] A3, A3b, A3c (Mac пользователя, 29.10.2026): все окна свёрнуты — разворачивается ОДНО, самое новое (созданное
    // последним), что бы ни сворачивали последним; повторные щелчки больше ничего не разворачивают. Видимые есть —
    // поднимаются все видимые (A1), свёрнутые остаются в Dock (A2)
    if (!anyShown && env_.tracker) {
        HWND newest = nullptr;
        uint64_t best = 0;
        for (HWND w : it.windows)
            if (const uint64_t c = env_.tracker->createdOrder(w); c >= best) {
                best = c;
                newest = w;
            }
        if (newest) {
            activateWindow(newest);
            return;
        }
    }
    activateWindows(it.windows);
}

void Dock::togglePin(int index) {
    auto& it = *items_[index];
    if (it.kind != PinnedEntry::Kind::App || (!it.pinned && it.entry.launch.empty())) return; // запрос UAC — не закрепить
    it.pinned = !it.pinned;
    if (it.pinned && index > pinnedEnd()) {
        // «Оставить в Dock» у недавнего — в конец закреплённых (как у Mac)
        std::unique_ptr<DockItem> moving = std::move(items_[(size_t)index]);
        items_.erase(items_.begin() + index);
        items_.insert(items_.begin() + pinnedEnd(), std::move(moving));
    }
    if (!it.pinned) {
        if (it.running()) {
            it.runKey = dockIdentity(identifyWindow(it.windows.front())).key();
        } else {
            it.removing = true;
            it.slot.setTarget(0, env_.cfg->motion().dock.slot);
        }
    }
    savePinned();
    markDirty();
}

// [M] Как у Mac: в меню значка Dock — пункты самой программы (Safari: «Новое окно», «Новое частное окно») и её недавние
// документы. У Windows то же самое — список переходов, который панель задач показывает правым щелчком по значку
// (platform/JumpLists): задачи — пунктами после окон (Chrome: «New window», «New Incognito window»), разделы программы
// («Frequent» у Zen) — подменю, недавние документы — подменю, которое читается в фоне (десятки миллисекунд). Finder —
// своё меню, как у Mac
void Dock::appendJumpList(const DockItem& item, std::vector<MenuItem>& menu) {
    if (item.kind != PinnedEntry::Kind::App || isFinder(item)) return;
    const std::wstring& exe = item.entry.exe;
    std::vector<std::wstring> ids;
    if (!item.entry.aumid.empty()) ids.push_back(item.entry.aumid);
    if (item.entry.launch.rfind(L"aumid:", 0) == 0) ids.push_back(item.entry.launch.substr(6));
    if (!item.windows.empty()) {
        const AppIdentity id = identifyWindow(item.windows.front());
        if (!id.aumid.empty()) ids.push_back(id.aumid);
    }
    if (const std::wstring s = jumplist::shortcutAppId(item.entry.launch); !s.empty()) ids.push_back(s);
    if (ids.empty() && exe.empty()) return;
    const JumpList jl = jumplist::read(ids, exe);
    if (jl.empty()) return;
    // Документ — той же программой (как панель задач); программы из Магазина (WindowsApps) так не запустить — по умолчанию
    const bool packaged = exe.find(L"\\windowsapps\\") != std::wstring::npos;
    const std::wstring opener = packaged ? std::wstring() : exe;
    auto entry = [](const JumpItem& j, const std::wstring& by) {
        MenuItem m;
        m.title = j.title;
        m.raw = true; // слова программы — как есть
        m.action = [j, by] { jumplist::launch(j, by); };
        return m;
    };
    bool added = false;
    for (const JumpItem& t : jl.tasks) {
        if (t.separator) {
            if (added && !menu.back().separator) menu.push_back(MenuItem::sep());
            continue;
        }
        menu.push_back(entry(t, {}));
        added = true;
    }
    for (const JumpCategory& c : jl.categories) {
        MenuItem sub;
        sub.title = c.title;
        sub.raw = true;
        for (const JumpItem& t : c.items)
            if (!t.separator) sub.children.push_back(entry(t, {}));
        if (sub.children.empty()) continue;
        menu.push_back(std::move(sub));
        added = true;
    }
    if (!jl.recentAppId.empty()) {
        MenuItem recent;
        recent.title = L"Недавние документы";
        const std::wstring appId = jl.recentAppId;
        recent.populateAsync = [appId, opener, entry](std::function<void(std::vector<MenuItem>)> deliver) {
            jumplist::recentItems(appId, (unsigned)kJumpRecent, [deliver, opener, entry](std::vector<JumpItem> docs) {
                std::vector<MenuItem> items;
                for (const JumpItem& d : docs) items.push_back(entry(d, opener));
                if (items.empty()) {
                    MenuItem none;
                    none.title = L"Нет недавних документов";
                    none.enabled = false;
                    items.push_back(std::move(none));
                }
                deliver(std::move(items));
            });
        };
        menu.push_back(std::move(recent));
        added = true;
    }
    if (added && !menu.empty() && !menu.back().separator) menu.push_back(MenuItem::sep());
}

void Dock::showContextMenu(int index, POINT screen) {
    (void)screen;
    if (!env_.menus) return;
    DockItem* item = items_[index].get();
    // Пункт меню мог пережить саму иконку (приложение закрылось, пока меню открыто) — проверяем
    auto alive = [this](DockItem* p) {
        for (auto& it : items_)
            if (it.get() == p) return true;
        return false;
    };
    auto act = [this, item, alive](std::function<void(DockItem&)> fn) {
        return [this, item, alive, fn] {
            if (alive(item)) fn(*item);
        };
    };
    std::vector<MenuItem> menu;
    auto add = [&](std::wstring title, std::function<void()> action) {
        MenuItem m;
        m.title = std::move(title);
        m.action = std::move(action);
        menu.push_back(std::move(m));
    };
    const bool alt = GetKeyState(VK_MENU) < 0; // с Alt (⌥ на Mac): «Скрыть остальные», «Завершить принудительно»
    if (item->divider()) {
        add(L"Убрать разделитель", act([this](DockItem& d) {
            d.pinned = false;
            d.removing = true;
            d.slot.setTarget(0, env_.cfg->motion().dock.slot);
            savePinned();
            markDirty();
        }));
        add(L"Добавить разделитель", act([this](DockItem& d) {
            for (size_t i = 0; i < items_.size(); ++i)
                if (items_[i].get() == &d) addDivider((int)i);
        }));
    } else if (item->kind == PinnedEntry::Kind::Window) {
        HWND w = item->window;
        add(L"Развернуть", [w] { activateWindow(w); });
        menu.push_back(MenuItem::sep());
        add(L"Закрыть", [w] { closeWindow(w); });
    } else if (item->kind == PinnedEntry::Kind::Stack) {
        std::wstring folder = item->entry.launch;
        // «Сортировать» [M] (как у стопки на Mac): по имени, дате добавления, дате изменения, типу. «По дате создания»
        // у Windows та же дата, что «добавления», — его нет
        MenuItem sort;
        sort.title = L"Сортировать";
        const std::string current = item->entry.sort.empty() ? "added" : item->entry.sort;
        for (auto [key, title] : {std::pair{"name", L"по имени"}, std::pair{"added", L"по дате добавления"},
                                  std::pair{"modified", L"по дате изменения"}, std::pair{"kind", L"по типу"}}) {
            MenuItem s;
            s.title = title;
            s.checked = current == key;
            const std::string k = key;
            s.action = act([this, k](DockItem& d) {
                d.entry.sort = k == "added" ? std::string() : k;
                savePinned();
            });
            sort.children.push_back(std::move(s));
        }
        menu.push_back(std::move(sort));
        menu.push_back(MenuItem::sep());
        if(finder::validAddress(folder)) add(L"Открыть в Finder",[folder]{finder::launchBrowser(folder);});
        add(L"Открыть в Проводнике", [folder] { openShellPath(folder); });
        menu.push_back(MenuItem::sep());
        add(L"Убрать из Dock", act([this](DockItem& d) {
            d.pinned = false;
            d.removing = true;
            d.slot.setTarget(0, env_.cfg->motion().dock.slot);
            savePinned();
            markDirty();
        }));
    } else if (item->kind == PinnedEntry::Kind::Trash) {
        add(L"Открыть", [] { openShellPath(L"shell:RecycleBinFolder"); });
        menu.push_back(MenuItem::sep());
        HWND owner = env_.appWindow;
        add(L"Очистить Корзину…", [owner] { shellops::emptyRecycleBin(owner); }); // Windows сама спросит подтверждение
    } else {
        // Как в macOS: сверху окна приложения, затем «Параметры», затем действия. [M] A4 (Mac пользователя): окна — по
        // порядку создания, у каждого значок окна; галочка — у переднего окна программы, ромб — у свёрнутых
        std::vector<HWND> list(item->windows.begin(), item->windows.begin() + std::min<size_t>(item->windows.size(), 12));
        std::stable_sort(list.begin(), list.end(),
                         [this](HWND a, HWND b) { return env_.tracker->createdOrder(a) < env_.tracker->createdOrder(b); });
        HWND front = nullptr; // windows — по порядку окон, переднее первым
        for (HWND w : item->windows)
            if (!IsIconic(w)) {
                front = w;
                break;
            }
        for (HWND w : list) {
            wchar_t title[256] = {};
            GetWindowTextW(w, title, (int)std::size(title));
            MenuItem m;
            m.title = title[0] ? title : item->name();
            m.raw = true; // заголовок окна или имя программы
            m.titleIcon = "macwindow";
            m.checked = w == front;
            m.diamond = !m.checked && IsIconic(w);
            m.action = [w] { activateWindow(w); };
            menu.push_back(std::move(m));
        }
        if (!item->windows.empty()) menu.push_back(MenuItem::sep());
        if(isFinder(*item)) {
            add(L"Открыть Finder",[]{finder::launchBrowser();});
            add(L"Открыть Проводник",[]{launchApp(L"explorer.exe");});
            menu.push_back(MenuItem::sep());
        }
        appendJumpList(*item, menu);

        MenuItem options;
        options.title = L"Параметры";
        MenuItem keep;
        keep.title = L"Оставить в Dock";
        keep.checked = item->pinned;
        keep.action = act([this](DockItem& d) {
            for (size_t i = 0; i < items_.size(); ++i)
                if (items_[i].get() == &d) togglePin((int)i);
        });
        options.children.push_back(std::move(keep));
        if (item->pinned) {
            MenuItem divider;
            divider.title = L"Добавить разделитель справа";
            divider.action = act([this](DockItem& d) {
                for (size_t i = 0; i < items_.size(); ++i)
                    if (items_[i].get() == &d) addDivider((int)i);
            });
            options.children.push_back(std::move(divider));
        }
        if (!item->entry.launch.empty()) {
            // Ярлык в папке автозагрузки Windows — настоящий «Открывать при входе»
            MenuItem login;
            login.title = L"Открывать при входе";
            const bool on = loginItemEnabled(item->name());
            login.checked = on;
            std::wstring name = item->name(), launch = item->entry.launch, args = item->entry.args;
            login.action = [name, launch, args, on] { setLoginItem(name, launch, args, !on); };
            options.children.push_back(std::move(login));
        }
        if (!item->entry.exe.empty()) {
            options.children.push_back(MenuItem::sep());
            MenuItem reveal;
            reveal.title = L"Показать в Проводнике";
            std::wstring exe = item->entry.exe;
            reveal.action = [exe] { revealInExplorer(exe); };
            options.children.push_back(std::move(reveal));
        }
        if (!item->pinned && item->running() && env_.setUser && !item->runKey.empty()) {
            // Не из macOS: программа работает дальше, но её значка и миниатюр окон в Dock больше нет — до «Показывать в
            // Dock» в «Системных настройках» → «Рабочий стол и Dock» (пользователь: PowerShell администратора и т. п.)
            options.children.push_back(MenuItem::sep());
            MenuItem hide;
            hide.title = L"Не показывать в Dock";
            hide.action = act([this](DockItem& d) {
                Json list = Json::array();
                for (const auto& h : env_.cfg->theme().dock.hiddenApps) {
                    Json e = Json::object();
                    e.set("key", narrow(h.key));
                    e.set("name", narrow(h.name));
                    list.push(std::move(e));
                }
                Json e = Json::object();
                e.set("key", narrow(toLower(d.runKey)));
                e.set("name", narrow(d.name()));
                list.push(std::move(e));
                d.removing = true;
                d.slot.setTarget(0, env_.cfg->motion().dock.slot);
                // Миниатюры свёрнутых окон программы — тоже прочь
                for (auto& w : items_)
                    if (w->kind == PinnedEntry::Kind::Window && !w->removing &&
                        std::find(d.windows.begin(), d.windows.end(), w->window) != d.windows.end()) {
                        w->removing = true;
                        w->slot.setTarget(0, env_.cfg->motion().dock.slot);
                    }
                markDirty();
                env_.setUser("theme.dock.hiddenApps", std::move(list));
            });
            options.children.push_back(std::move(hide));
        }
        menu.push_back(std::move(options));
        menu.push_back(MenuItem::sep());
        if (item->running()) {
            if (alt) {
                add(L"Скрыть остальные", act([this](DockItem& d) {
                    std::vector<HWND> others;
                    for (auto& other : items_)
                        if (other.get() != &d && other->kind == PinnedEntry::Kind::App)
                            others.insert(others.end(), other->windows.begin(), other->windows.end());
                    hideWindows(others);
                }));
                if(!isFinder(*item)) add(L"Завершить принудительно", act([](DockItem& d) {
                    std::vector<DWORD> pids;
                    for (HWND w : d.windows) {
                        DWORD pid = 0;
                        GetWindowThreadProcessId(w, &pid);
                        if (std::find(pids.begin(), pids.end(), pid) == pids.end()) {
                            pids.push_back(pid);
                            killWindowProcess(w);
                        }
                    }
                }));
            } else {
                // [M] «Скрыть»: окна программы исчезают, значок с точкой остаётся; щелчок по нему возвращает их. Уже
                // скрытую — «Показать»
                const bool hiddenNow = std::any_of(item->windows.begin(), item->windows.end(), [this](HWND w) { return isHidden(w); });
                // [M] A4, A5: «Показать все окна» — App Exposé (окна этой программы на весь экран)
                if (!item->windows.empty() && env_.showAllWindows)
                    add(L"Показать все окна", act([this](DockItem& d) { env_.showAllWindows(d.windows); }));
                if (hiddenNow) add(L"Показать", act([this](DockItem& d) { showHidden(d.windows); }));
                else add(L"Скрыть", act([this](DockItem& d) { hideWindows(d.windows); }));
                if(!isFinder(*item)) add(L"Завершить", act([this](DockItem& d) {
                    if (env_.quitting && !d.windows.empty()) env_.quitting(d.windows.front());
                    for (HWND w : d.windows) closeWindow(w);
                }));
            }
        } else {
            add(L"Открыть", act([this](DockItem& d) {
                for (size_t i = 0; i < items_.size(); ++i)
                    if (items_[i].get() == &d) clickItem((int)i);
            }));
        }
    }
    // Меню над иконкой, по центру, с небольшим зазором; у Dock слева и справа — сбоку от неё, по её середине
    const D2D1_POINT_2F a = toWindow(item->centerU, std::max(item->farV, platV1_) + pt(8));
    POINT anchor{(LONG)std::round(a.x), (LONG)std::round(a.y)};
    ClientToScreen(hit_, &anchor);
    env_.menus->openAt(std::move(menu), anchor, monitor_, backdrop_,
                       edge_ == DockEdge::Left ? MenuPlace::Right : edge_ == DockEdge::Right ? MenuPlace::Left : MenuPlace::Above);
    markDirty(); // подпись гаснет, пока открыто меню
}

void Dock::showDockMenu(POINT screen) {
    if (!env_.menus) return;
    const bool hiding = autohide();
    const bool magnify = env_.cfg->theme().dock.magnification;
    const bool intoIcon = env_.cfg->theme().dock.minimizeIntoAppIcon;
    std::vector<MenuItem> menu;
    auto setUser = [this](std::string path, Json value) {
        return [this, path, value] {
            if (env_.setUser) env_.setUser(path, value);
        };
    };
    auto add = [&](std::wstring title, std::function<void()> action, bool checked = false) {
        MenuItem m;
        m.title = std::move(title);
        m.checked = checked;
        m.action = std::move(action);
        menu.push_back(std::move(m));
    };
    // Как меню разделителя Dock в macOS: скрытие, увеличение, сворачивание, настройки
    add(hiding ? L"Выключить скрытие" : L"Включить скрытие", setUser("motion.dock.autohide.enabled", Json(!hiding)));
    add(magnify ? L"Выключить увеличение" : L"Включить увеличение", setUser("theme.dock.magnification", Json(!magnify)));
    menu.push_back(MenuItem::sep());
    add(L"Добавить разделитель", [this] { addDivider(-1); });
    menu.push_back(MenuItem::sep());
    MenuItem minimize;
    minimize.title = L"Сворачивать окна";
    MenuItem intoDock, intoApp;
    intoDock.title = L"В Dock";
    intoDock.checked = !intoIcon;
    intoDock.action = setUser("theme.dock.minimizeInto", Json("dock"));
    intoApp.title = L"В значок приложения";
    intoApp.checked = intoIcon;
    intoApp.action = setUser("theme.dock.minimizeInto", Json("appIcon"));
    minimize.children.push_back(std::move(intoDock));
    minimize.children.push_back(std::move(intoApp));
    menu.push_back(std::move(minimize));
    menu.push_back(MenuItem::sep());
    add(L"Настройки Dock…", [this] {
        if (env_.openSettings) env_.openSettings();
    });
    // У курсора вдоль Dock, за плашкой (над ней или сбоку)
    POINT local = screen;
    ScreenToClient(hit_, &local);
    float su = 0, sv = 0;
    fromWindow((float)local.x, (float)local.y, su, sv);
    const D2D1_POINT_2F a = toWindow(su, platV1_ + pt(8));
    POINT anchor{(LONG)std::round(a.x), (LONG)std::round(a.y)};
    ClientToScreen(hit_, &anchor);
    env_.menus->openAt(std::move(menu), anchor, monitor_, backdrop_,
                       edge_ == DockEdge::Left ? MenuPlace::Right : edge_ == DockEdge::Right ? MenuPlace::Left : MenuPlace::Above);
    markDirty(); // подпись гаснет, пока открыто меню
}

DockItem* Dock::findWindowItem(HWND hwnd) {
    for (auto& it : items_)
        if (it->kind == PinnedEntry::Kind::Window && it->window == hwnd && !it->removing) return it.get();
    return nullptr;
}

RECT Dock::screenRectOf(const DockItem& it) const {
    const RectF& r = it.visibleRect;
    POINT a{(LONG)std::round(r.x), (LONG)std::round(r.y)}, b{(LONG)std::round(r.right()), (LONG)std::round(r.bottom())};
    ClientToScreen(hit_, &a);
    ClientToScreen(hit_, &b);
    return RECT{a.x, a.y, b.x, b.y};
}

RECT Dock::revealedRectOf(DockItem& it) {
    if (hide_.value() < 0.01 && hide_.target() < 0.5) {
        layout();
        return screenRectOf(it);
    }
    // [M] B8a (Mac пользователя, автоскрытие): спрятанный Dock при сворачивании НЕ выезжает — окно уходит «джинном» за
    // край экрана, туда, где спрятан Dock (у Mac — точка правее середины под нижним краем). Так же и обратно
    layoutHide_ = 1;
    layout();
    const RECT r = screenRectOf(it);
    layoutHide_ = -1;
    layout();
    markDirty();
    return r;
}

// Миниатюра свёрнутого окна (как в macOS): снимок окна, вписанный в место иконки, со скруглением
// и тонкой светлой кромкой; в правом нижнем углу — значок приложения
void Dock::buildWindowTile(DockItem& item) {
    const auto& t = env_.cfg->theme().dock;
    auto* d2d = env_.dev->d2d.Get();
    const float N = std::ceil(pt((t.magnification ? t.magnifiedSize : t.iconSize) / t.iconFraction));
    const auto props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
                                               D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    ComPtr<ID2D1Bitmap1> tile, content;
    if (FAILED(d2d->CreateBitmap(D2D1::SizeU((UINT32)N, (UINT32)N), nullptr, 0, props, &tile))) return;
    if (FAILED(d2d->CreateBitmap(D2D1::SizeU((UINT32)N, (UINT32)N), nullptr, 0, props, &content))) return;
    ComPtr<ID2D1Bitmap> img;
    const IconImage& th = item.thumb;
    if (th.valid())
        d2d->CreateBitmap(D2D1::SizeU(th.width, th.height), th.pixels.data(), th.width * 4,
                          D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &img);
    const float P = N * t.iconFraction;
    const bool placeholder = !th.valid() && item.placeholderAspect > 0;
    const float w = placeholder ? item.placeholderAspect : (float)std::max(1, th.width);
    const float h = placeholder ? 1.0f : (float)std::max(1, th.height);
    const float k = std::min(P / w, P / h);
    const float tw = w * k, thh = h * k;
    const D2D1_RECT_F dst = D2D1::RectF((N - tw) / 2, (N - thh) / 2, (N + tw) / 2, (N + thh) / 2);
    const float radius = std::max(tw, thh) * t.thumbnailRadius;

    d2d->SetTarget(content.Get());
    d2d->BeginDraw();
    d2d->Clear(D2D1::ColorF(0, 0, 0, 0));
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    if (img) {
        ComPtr<ID2D1RoundedRectangleGeometry> rr;
        env_.dev->d2dFactory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(dst, radius, radius), &rr);
        ComPtr<ID2D1Layer> layer;
        d2d->CreateLayer(&layer);
        d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), rr.Get()), layer.Get());
        d2d->DrawBitmap(img.Get(), dst, 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr);
        d2d->PopLayer();
        brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.35f));
        d2d->DrawRoundedRectangle(D2D1::RoundedRect(dst, radius, radius), brush_.Get(), std::max(1.0f, N / 96.0f));
    } else if (placeholder) {
        // Кадра нет: карточка окна цвета окон Tahoe, посередине — значок программы (он же вместо значка в углу)
        const Color& bg = env_.cfg->palette().windowBackground;
        brush_->SetColor(D2D1::ColorF(bg.r, bg.g, bg.b, bg.a));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(dst, radius, radius), brush_.Get());
        brush_->SetColor(D2D1::ColorF(1, 1, 1, 0.35f));
        d2d->DrawRoundedRectangle(D2D1::RoundedRect(dst, radius, radius), brush_.Get(), std::max(1.0f, N / 96.0f));
        if (item.badge) {
            const float S = std::min(tw, thh) * t.thumbnailPlaceholderIcon / t.iconFraction; // плитка с полями сетки
            d2d->DrawBitmap(item.badge.Get(), D2D1::RectF(N / 2 - S / 2, N / 2 - S / 2, N / 2 + S / 2, N / 2 + S / 2), 1.0f,
                            D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr);
        }
    }
    if (item.badge && !placeholder) {
        // Значок приложения: его сквиркл — доля thumbnailBadge от иконки, в правом нижнем углу миниатюры
        const float B = P * t.thumbnailBadge / t.iconFraction; // размер плитки значка с полями
        const float right = std::min((float)N, dst.right + B * (1 - t.iconFraction) * 0.5f + P * 0.04f);
        const float bottom = std::min((float)N, dst.bottom + B * (1 - t.iconFraction) * 0.5f + P * 0.04f);
        d2d->DrawBitmap(item.badge.Get(), D2D1::RectF(right - B, bottom - B, right, bottom), 1.0f,
                        D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC, nullptr);
    }
    d2d->EndDraw();

    d2d->SetTarget(tile.Get());
    d2d->BeginDraw();
    d2d->Clear(D2D1::ColorF(0, 0, 0, 0));
    ComPtr<ID2D1Effect> shadow;
    if (SUCCEEDED(d2d->CreateEffect(CLSID_D2D1Shadow, &shadow))) {
        shadow->SetInput(0, content.Get());
        shadow->SetValue(D2D1_SHADOW_PROP_BLUR_STANDARD_DEVIATION, N / 48.0f);
        shadow->SetValue(D2D1_SHADOW_PROP_COLOR, D2D1::Vector4F(0, 0, 0, 0.35f));
        d2d->DrawImage(shadow.Get(), D2D1::Point2F(0, N / 64.0f));
    }
    d2d->DrawBitmap(content.Get());
    d2d->EndDraw();
    d2d->SetTarget(nullptr);
    item.tile = tile;
}

bool Dock::prepareMinimize(HWND window, DWORD timeoutMs) {
    // «Джинн» играет, только когда окно уходит миниатюрой (как в onMinRect); в значок программы окно уводит Windows
    if (!window || !hit_ || !env_.cfg->motion().dock.genie.enabled || !env_.captureFrame) return false;
    // Почему не вышло — в журнал: такое окно Windows свернёт со своим растворением на месте («призрак»)
    const char* why = IsIconic(window) ? "already minimized" : fullscreenHidden_ ? "dock hidden (fullscreen)"
                                       : findWindowItem(window) ? "already has a thumbnail" : genie_.active() ? "genie busy" : nullptr;
    // Окно ещё на экране: где оно сейчас (развёрнутое — по рабочей области, без невидимых рамок)
    RECT wr{}, vis{};
    if (!why && !GetWindowRect(window, &wr)) why = "no window rect";
    vis = visibleFrame(window, wr);
    if (!why) measureBorder(window, wr, vis);
    const RECT shown = onScreenPart(vis);
    ComPtr<ID3D11Texture2D> frame;
    RECT crop{};
    if (!why && !env_.captureFrame(window, wr, vis, shown, frame, crop)) why = "no captured frame yet"; // пусть анимирует Windows
    const bool ok = !why && genie_.prepare(window, frame, crop, shown, genieArea(), timeoutMs);
    if (ok) lastStandIn_ = false;
    TLOG("dock: window %p will minimize: %s", (void*)window, ok ? "its picture waits on top" : why ? why : "not prepared");
    return ok;
}

void Dock::keepGenieFrame(DockItem& item) {
    item.genieFrame = genie_.frame();
    item.genieCrop = genie_.crop();
    item.genieRect = genie_.preparedFrom(); // откуда «Джинн» начался — где окно стояло
    item.genieAt = GetTickCount64();
    // Лишние — с самых давно свёрнутых: их развернёт Windows, своим масштабированием
    trimGenieFrames();
}

void Dock::releaseFrameCache() {
    iconGenies_.clear();
    for (auto& item:items_) item->genieFrame.Reset();
    if (!genie_.active()) {
        genie_.trimIdle();
        genieBgSrv_.Reset();
        genieBgRtv_.Reset();
        genieBg_.Reset();
    }
}

void Dock::trimGenieFrames() {
    // Both minimize modes compete for the same budget. Eight 4K frames
    // with mip maps would otherwise take over 330 MiB per display.
    struct Cached {
        ULONGLONG when;
        ComPtr<ID3D11Texture2D>* image;
    };
    std::vector<Cached> cached;
    for (auto& it:items_) if (it->genieFrame) cached.push_back({it->genieAt,std::addressof(it->genieFrame)});
    for (auto& [hwnd,g]:iconGenies_) if (g.frame) cached.push_back({g.at,std::addressof(g.frame)});
    std::sort(cached.begin(),cached.end(),[](auto& a,auto& b) {return a.when>b.when;});
    uint64_t left=kGenieBytesKept;
    size_t count=0;
    for (auto& entry:cached) {
        D3D11_TEXTURE2D_DESC d{};
        entry.image->Get()->GetDesc(&d);
        uint64_t cost=0;
        for (UINT i=0;i<std::max(1u,d.MipLevels);++i) {
            cost+=uint64_t(std::max(1u,d.Width>>i))*std::max(1u,d.Height>>i)*4;
        }
        if (!cost || cost>left || count>=kGenieFramesKept) entry.image->Reset();
        else {left-=cost;++count;}
    }
    std::erase_if(iconGenies_,[](const auto& pair) {return !pair.second.frame;});
}

bool Dock::restoreWithGenie(HWND window) {
    const auto& mo = env_.cfg->motion().dock;
    if (!mo.genie.enabled || genie_.visible() || !hit_ || fullscreenHidden_ || !IsIconic(window)) return false;
    // Из миниатюры или — окно свернулось в значок программы — из значка
    DockItem* it = findWindowItem(window);
    const auto icon = iconGenies_.find(window);
    DockItem* app = !it && icon != iconGenies_.end() ? findItemForApp(identifyWindow(window)) : nullptr;
    if (!(it && it->genieFrame) && !app) return false;
    const ComPtr<ID3D11Texture2D> frame = it ? it->genieFrame : icon->second.frame;
    const RECT crop = it ? it->genieCrop : icon->second.crop, was = it ? it->genieRect : icon->second.rect;
    RECT wr{}, vis{};
    if (!preMinimizeRects(window, wr, vis)) return false; // где окно встанет, когда развернётся
    RECT to = onScreenPart(vis);
    // Где окно стояло, когда свернулось, — туда оно и развернётся (точнее, чем по WINDOWPLACEMENT); сильно не совпадает —
    // окно с тех пор переставили, тогда по WINDOWPLACEMENT
    if (!IsRectEmpty(&was) && std::abs(was.left - to.left) <= 16 && std::abs(was.top - to.top) <= 16 && std::abs(was.right - to.right) <= 16 &&
        std::abs(was.bottom - to.bottom) <= 16)
        to = was;
    const RECT slot = revealedRectOf(it ? *it : *app);
    // [M] Окно «поверх всех» (Claude) Windows, разворачивая и делая активным, ставит наверх их слоя — над картинкой, и оно
    // показывалось поверх неё ещё пустым (видео пользователя: мигание в конце). Такое — развернуть без активации и сразу
    // под картинку (прототип: порядок «развернуть, потом под картинку» держится, обратный — нет, развёрнутое встаёт
    // наверх), активным — когда картинка уходит
    const bool topmost = (GetWindowLongPtrW(window, GWL_EXSTYLE) & WS_EX_TOPMOST) != 0;
    auto reveal = [this, window, topmost] {
        revealWindow_ = window;
        revealSince_ = GetTickCount64();
        if (!topmost) {
            activateWindowNow(window);
            return;
        }
        showWindowCommand(window, SW_SHOWNOACTIVATE);
        if (HWND g = genie_.window())
            SetWindowPos(window, g, 0, 0, 0, 0, SWP_NOMOVE | SWP_NOSIZE | SWP_NOACTIVATE | SWP_NOOWNERZORDER | SWP_ASYNCWINDOWPOS);
    };
    std::function<void()> gone;
    if (topmost) gone = [window] { activateWindowNow(window); };
    // Сетка цветов картинки — с ней сравниваются кадры развёрнутого окна (checkReveal)
    revealGrid_.clear();
    if (env_.dev) textureGrid(*env_.dev, frame.Get(), crop, kRevealGridCols, kRevealGridRows, revealGrid_);
    revealDetail_ = gridDetail(revealGrid_, kRevealGridCols, kRevealGridRows);
    revealPart_ = to;
    revealChecked_ = 0;
    revealGood_ = false;
    keepOnTop(); // обратный «Джинн» — над окнами, а не за ними
    if (!genie_.startReverse(frame, crop, to, slot, edge_, window, reveal, gone)) return false;
    lastReverseTo_ = to;
    TLOG("dock: window %p restores from its %s at %ld,%ld (genie)", (void*)window, it ? "thumbnail" : "app icon", slot.left, slot.top);
    if (!it) {
        iconGenies_.erase(window);
        return true;
    }
    // Миниатюра уходит, пока окно вытекает из неё
    it->genieFrame.Reset();
    it->removing = true;
    it->slot.setTarget(0, mo.slot);
    markDirty();
    return true;
}

void Dock::keepIconGenie(HWND hwnd) {
    IconGenie g;
    g.frame = genie_.frame();
    g.crop = genie_.crop();
    g.rect = genie_.preparedFrom();
    g.at = GetTickCount64();
    std::erase_if(iconGenies_, [](const auto& e) { return !IsWindow(e.first) || !IsIconic(e.first); });
    iconGenies_[hwnd] = std::move(g);
    // Лишние — с самых давно свёрнутых (кадр окна во весь экран — ~8 МБ видеопамяти)
    trimGenieFrames();
}

void Dock::armMinimize(HWND window) {
    HWND root = window ? GetAncestor(window, GA_ROOT) : nullptr;
    // Только окна, которые уходят миниатюрой с «Джинном»: в значок программы (и при спрятанном Dock — полноэкранная
    // программа) окно уводит Windows, своей анимацией
    const bool genie = hit_ && !fullscreenHidden_ && env_.cfg->motion().dock.genie.enabled && env_.captureFrame;
    if (!genie || labNoArm_ || !root || !(GetWindowLongPtrW(root, GWL_STYLE) & WS_MINIMIZEBOX) || IsIconic(root)) root = nullptr;
    // Прежнее активное окно уже свернулось, а о его сворачивании ещё не слышали (событие о новом активном окне пришло
    // раньше): анимации Windows у него были выключены, HSHELL_GETMINRECT не будет — «Джинн» ему по
    // EVENT_SYSTEM_MINIMIZESTART, как активному
    if (HWND old = genie_.armed(); old && old != root && IsIconic(old) && !findWindowItem(old)) minimizedArmed_ = old;
    genie_.arm(root);
    InputHooks::get().setGenieArmed(root);
    if (root && armedPlaces_[0].hwnd != root) {
        armedPlaces_[1] = armedPlaces_[0];
        armedPlaces_[0] = ArmedPlace{root};
    }
    if (root) armedMoved();
    else genie_.unstage();
}

void Dock::armedMoved() {
    HWND w = genie_.armed();
    if (!w || w != armedPlaces_[0].hwnd || IsIconic(w)) return;
    RECT wr{}, vis{};
    if (!GetWindowRect(w, &wr)) return;
    vis = visibleFrame(w, wr);
    armedPlaces_[0].wr = wr;
    armedPlaces_[0].vis = vis;
    measureBorder(w, wr, vis);
    genie_.stage(onScreenPart(vis), genieArea());
    if (genie_.standingBy() != w) scheduleStandBy(); // окно сдвинулось или стало активным — картинку на новое место
}

void Dock::suspendArm(HWND window, DWORD ms) {
    HWND root = window ? GetAncestor(window, GA_ROOT) : nullptr;
    if (!hit_ || !root) return;
    genie_.suspendArm(root);
    if (!genie_.armSuspended()) return;
    armResumeAt_ = GetTickCount64() + ms;
    SetTimer(hit_, kTimerArm, ms, nullptr);
}

void Dock::checkReveal() {
    if (!revealWindow_) return;
    if (!genie_.active()) {
        revealWindow_ = nullptr;
        return;
    }
    const int fresh = env_.freshContent ? env_.freshContent(revealWindow_, revealSince_) : -1;
    if (fresh == 0) return;
    // Сплошной цвет — окно ещё рисует, если только оно и до сворачивания не было таким (тогда решает сравнение с картинкой:
    // [M] самопроверка — окно одного цвета, и картинка держалась до предела, секунду)
    if (fresh == 2 && (revealGrid_.empty() || !env_.windowGrid)) return;
    // [M] Свежий кадр — похож ли на картинку (окно нарисовало то же, что было) или хотя бы так же насыщен (содержимое
    // сменилось, пока окно было свёрнуто). Проводник после разворачивания 75–105 мс показывает почти пустое окно
    // (лаборатория, ext-explorer) — «не сплошной цвет» его пропускал, и пустое окно мигало на месте картинки
    if (fresh > 0 && !revealGrid_.empty() && env_.windowGrid) {
        const uint64_t frames = env_.captureFrames ? env_.captureFrames(revealWindow_) : 0;
        if (frames == revealChecked_) return; // этот кадр уже сравнивали
        revealChecked_ = frames;
        std::vector<uint8_t> grid;
        if (env_.windowGrid(revealWindow_, revealPart_, grid)) {
            const double match = gridMatch(grid, revealGrid_), detail = gridDetail(grid, kRevealGridCols, kRevealGridRows);
            const bool good = match >= 0.9 || (revealDetail_ >= 0.04 && detail >= revealDetail_ * 0.7);
            const bool twice = good && revealGood_;
            TLOG("dock: restored window %p frame %llu: same as its picture %.0f%%, detail %.0f%% of the picture's%s", (void*)revealWindow_,
                 (unsigned long long)frames, match * 100, revealDetail_ > 0 ? detail / revealDetail_ * 100 : 0.0,
                 twice ? " - picture goes" : good ? " - good" : "");
            if (!twice) {
                revealGood_ = good;
                revealGoodAt_ = GetTickCount64();
                if (good) SetTimer(hit_, kTimerReveal, kRevealQuietMs, nullptr);
                return;
            }
        } else if (fresh == 2) {
            return; // сравнить не вышло, а кадр — сплошной цвет: ждём
        }
    }
    reveal();
}

void Dock::reveal() {
    KillTimer(hit_, kTimerReveal);
    revealGood_ = false;
    genie_.setRevealReady();
    revealWindow_ = nullptr;
}

void Dock::revealQuiet() {
    // Верный кадр был, а новых с тех пор нет — окно дорисовалось
    if (!revealWindow_ || !revealGood_) return;
    if (!genie_.active()) {
        revealWindow_ = nullptr;
        return;
    }
    const uint64_t frames = env_.captureFrames ? env_.captureFrames(revealWindow_) : 0;
    if (frames != revealChecked_ || GetTickCount64() - revealGoodAt_ < kRevealQuietMs - 5) return; // пришёл новый — решит checkReveal
    TLOG("dock: restored window %p is quiet after a good frame - picture goes", (void*)revealWindow_);
    reveal();
}

void Dock::preparedMoved() {
    HWND w = genie_.prepared();
    if (!w || IsIconic(w) || genie_.active()) return;
    RECT wr{}, vis{};
    if (!GetWindowRect(w, &wr)) return;
    vis = visibleFrame(w, wr);
    // Нажали не «Свернуть», а «Развернуть» (или окно сдвинули): картинка на старом месте не нужна — сразу прочь, а не через
    // 0.25 с после отпускания
    const RECT shown = onScreenPart(vis);
    if (!EqualRect(&shown, &genie_.preparedFrom())) {
        TLOG("dock: window %p waiting to minimize moved or resized - not minimizing", (void*)w);
        genie_.cancelPrepared();
        scheduleStandBy();
    }
}

void Dock::windowFramesArrived() {
    checkReveal();
    HWND w = genie_.armed();
    if (!w || !env_.captureFrames) return;
    const uint64_t n = env_.captureFrames(w);
    if (n == 0 || (n == standByFrames_ && genie_.standingBy() == w)) return;
    scheduleStandBy();
}

void Dock::scheduleStandBy() {
    if (!hit_) return;
    const ULONGLONG now = GetTickCount64();
    if (now - standByAt_ >= kStandByMs && !genie_.visible()) {
        if (std::exchange(standByTimer_,false)) KillTimer(hit_,kTimerStandBy);
        refreshStandBy();
        return;
    }
    if (standByTimer_) return;
    const auto delay=std::max<ULONGLONG>(USER_TIMER_MINIMUM,kStandByMs-std::min(kStandByMs,now-standByAt_));
    standByTimer_=SetTimer(hit_,kTimerStandBy,(UINT)delay,nullptr)!=0;
}

void Dock::refreshStandBy() {
    if (genie_.visible()) { // «Джинн» идёт — после него
        scheduleStandBy();
        return;
    }
    if (GetTickCount64() < holdStandByUntil_) return; // нажали у угла окна — до сворачивания картинку не менять (endUnderlay)
    HWND w = genie_.armed();
    RECT wr{}, vis{};
    if (!w || IsIconic(w) || !env_.captureFrame || !armedPlace(w, wr, vis)) return;
    const RECT shown = onScreenPart(vis);
    auto frame=genie_.standbyTarget(w,shown);
    if (frame && env_.captureFrames && standByFrames_==env_.captureFrames(w)) return;
    RECT crop{};
    standByAt_ = GetTickCount64();
    if (!env_.captureFrame(w, wr, vis, shown, frame, crop)) return;
    standByFrames_ = env_.captureFrames ? env_.captureFrames(w) : 0;
    const bool ok = genie_.standBy(w, frame, crop, shown, genieArea());
    // Не вышло — в журнал, когда причина сменилась. «Цепочка занята» — обычное дело: прошлый кадр, нарисованный за пустой
    // обрезкой, композитор забирает не сразу; его не пишем, а повторяем чуть позже (окно может больше не перерисоваться)
    const char* why = ok ? nullptr : genie_.standByFailure();
    const bool busy = why && strcmp(why, "surface not ready") == 0;
    if (why && !busy && why != standByWhy_) TLOG("dock: picture of the active window %p not drawn beforehand: %s", (void*)w, why);
    if (!busy) standByWhy_ = why;
    else scheduleStandBy();
    // [M] Окно администратора: нажатия по нему оболочке не видны (UIPI — WM_NCHITTEST не отвечает), подкладки «по нажатию у
    // кнопки» не будет — она лежит под ним всё время, пока оно активное (та же картинка, что наготове, и обновляется с ней;
    // окно непрозрачное — её не видно). Без неё — кадр-два без окна и без картинки (--genie-lab, ext-taskmgr)
    if (ok && !labNoUnderlay_ && genie_.underlaid() != w && isElevatedWindow(w)) {
        const bool laid = genie_.underlay(w);
        const char* underlay = laid ? "" : genie_.underlayFailure();
        if (underlay != underlayWhy_) TLOG("dock: administrator's window %p - its picture %s%s", (void*)w, laid ? "lies under it" : "is not under it: ", underlay);
        underlayWhy_ = underlay;
    }
}

void Dock::underlayPress(HWND window) {
    if (!window || labNoUnderlay_ || genie_.underlaid() == window) return;
    // Окно было неактивным (нажатие его и сделало активным) — картинки наготове ещё нет: попробуем снова при отпускании
    const char* why = window != genie_.armed() ? "not the active window" : genie_.standingBy() != window ? "no picture drawn beforehand" : nullptr;
    if (!why) {
        holdStandByUntil_ = GetTickCount64() + 5000;
        if (!genie_.underlay(window)) why = genie_.underlayFailure();
    }
    if (why) TLOG("dock: press near the top right of %p - its picture is not under it: %s", (void*)window, why);
    else TLOG("dock: press near the top right of %p - its picture lies under it", (void*)window);
}

void Dock::endUnderlay() {
    genie_.settleUnderlay(genie_.underlaid());
    if (!holdStandByUntil_) return;
    holdStandByUntil_ = 0;
    scheduleStandBy();
}

bool Dock::expireMinimizePrepare() {
    if (genie_.expirePrepared()) return true;
    scheduleStandBy(); // картинка ожидания ушла (так и не свернули) — картинку активного окна снова наготове
    return false;
}

bool Dock::armedPlace(HWND hwnd, RECT& wr, RECT& vis) const {
    for (const ArmedPlace& p : armedPlaces_)
        if (hwnd && p.hwnd == hwnd && !IsRectEmpty(&p.vis)) {
            wr = p.wr;
            vis = p.vis;
            return true;
        }
    return false;
}

// [M] Миниатюра окна, которое ждало «Джинна», — из той же картинки, что и он: её взяли до нажатия (или раньше), а последний
// кадр захвата бывает уже чёрным — Steam закрашивает окно, едва нажали его «Свернуть» (видео пользователя)
bool Dock::thumbFromGenie(IconImage& out) {
    ID3D11Texture2D* tex = genie_.frame().Get();
    if (!tex || !env_.dev) return false;
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    const RECT c = genie_.crop();
    LONG cw = c.right - c.left, ch = c.bottom - c.top;
    if (cw <= 0 || ch <= 0) return false;
    // Самый мелкий уровень mip, где картинка ещё не меньше миниатюры
    UINT level = 0;
    while (level + 1 < d.MipLevels && std::max(cw, ch) / 2 >= kThumbMax) {
        cw /= 2;
        ch /= 2;
        ++level;
    }
    const UINT mw = std::max(1u, d.Width >> level), mh = std::max(1u, d.Height >> level);
    const UINT x = std::min<UINT>((UINT)c.left >> level, mw - 1), y = std::min<UINT>((UINT)c.top >> level, mh - 1);
    const UINT w = std::min<UINT>((UINT)std::max<LONG>(1, cw), mw - x), h = std::min<UINT>((UINT)std::max<LONG>(1, ch), mh - y);
    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = w;
    sd.Height = h;
    sd.MipLevels = sd.ArraySize = 1;
    sd.Format = d.Format;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(env_.dev->d3d->CreateTexture2D(&sd, nullptr, &staging))) return false;
    const D3D11_BOX box{x, y, 0, x + w, y + h, 1};
    env_.dev->ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, tex, level, &box);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(env_.dev->ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    downscaleBGRA(static_cast<const uint8_t*>(m.pData), m.RowPitch, (int)w, (int)h, kThumbMax, out, true);
    env_.dev->ctx->Unmap(staging.Get(), 0);
    return out.valid();
}

bool Dock::standIn(HWND window, const RECT& wr, const RECT& vis) {
    if (!hit_ || fullscreenHidden_ || !env_.captureFrame || genie_.active()) return false;
    LARGE_INTEGER f{}, a{}, b{}, c{};
    QueryPerformanceFrequency(&f);
    QueryPerformanceCounter(&a);
    // Картинка наготове — сразу (одна команда композитору), следом — она же из самого свежего кадра; не вышло взять
    // свежий — «Джинн» пойдёт из той, что наготове
    lastStandBy_ = genie_.showStandBy(window, 300);
    const RECT shown = onScreenPart(vis);
    ComPtr<ID3D11Texture2D> frame;
    RECT crop{};
    // [M] Свежий кадр — сплошной цвет (Steam закрашивает окно чёрным, едва нажали «Свернуть»): «Джинн» — из картинки наготове
    const bool captured = env_.captureFrame(window, wr, vis, shown, frame, crop) && !(lastStandBy_ && env_.frameBlank && env_.frameBlank(window));
    QueryPerformanceCounter(&b);
    const bool ok = (captured && genie_.prepare(window, frame, crop, shown, genieArea(), 300, false)) || lastStandBy_;
    QueryPerformanceCounter(&c);
    const double ms = 1000.0 / (double)f.QuadPart;
    const double* t = genie_.lastTiming();
    TLOG("dock: window %p minimized without warning: its picture %s%s (frame %.1f ms, on screen %.1f ms: place %.1f, wait %.1f, draw %.1f, "
         "present %.1f, show %.1f)",
         (void*)window, ok ? "stands in" : captured ? "failed" : "has no frame",
         lastStandBy_ ? (genie_.shownByWatch() ? ", drawn beforehand, shown by the watcher" : ", drawn beforehand") : "",
         (double)(b.QuadPart - a.QuadPart) * ms,
         (double)(c.QuadPart - b.QuadPart) * ms, t[0], t[1], t[2], t[3], t[4]);
    lastStandIn_ = ok;
    return ok;
}

bool Dock::onMinimizeStart(HWND hwnd) {
    // [M] У подготовленного окна (prepareMinimize) и у активного (armMinimize) анимации Windows выключены — и
    // HSHELL_GETMINRECT Windows тогда не присылает (самопроверка: ни «Джинна», ни миниатюры). Миниатюра и «Джинн» —
    // отсюда; прямоугольник никому не нужен. Уже есть миниатюра — окно свернулось с анимацией Windows, через
    // HSHELL_GETMINRECT
    // Сторож мог уже показать картинку окна (GenieEffect::onWatchedMinimize): «Джинн» из неё не пошёл — убрать в конце
    struct Settle {
        GenieEffect& genie;
        HWND hwnd;
        ~Settle() {
            genie.settleFastShow(hwnd);
            genie.settleUnderlay(hwnd); // «Джинн» показал картинку (и убрал подкладку) — или не пойдёт вовсе
        }
    } settle{genie_, hwnd};
    holdStandByUntil_ = 0;
    if (hwnd && isHidden(hwnd)) {
        // Скрыли («Скрыть»): ни миниатюры, ни «Джинна»; анимации Windows у окна — как были
        winanim::setForWindow(hwnd, true);
        return false;
    }
    if (!hwnd || !IsIconic(hwnd) || findWindowItem(hwnd)) return false;
    RECT wr{}, vis{};
    const bool armed = (hwnd == genie_.armed() || hwnd == minimizedArmed_) && armedPlace(hwnd, wr, vis);
    if (hwnd == minimizedArmed_) minimizedArmed_ = nullptr;
    const bool unannounced = hwnd != genie_.prepared();
    if (unannounced) {
        if (!armed) {
            // [M] Окно администратора (Диспетчер задач), свёрнутое неактивным: HSHELL_GETMINRECT от него оболочке не
            // приходит (UIPI) — миниатюра отсюда, без «Джинна» (его уводит Windows); без неё окно было только в значке
            if (isElevatedWindow(hwnd)) {
                RECT out{};
                onMinRect(hwnd, out);
            }
            return false;
        }
        // Свернули без предупреждения (кнопка, которую программа рисует сама, сама программа): «призрака» нет, но окно уже
        // исчезает — его картинку на место сразу, раньше миниатюры (каждая миллисекунда — риск, что кадр композитора
        // выйдет и без окна, и без картинки — мигание)
        LARGE_INTEGER a{}, b{};
        QueryPerformanceCounter(&a);
        standIn(hwnd, wr, vis);
        QueryPerformanceCounter(&b);
        standInFrom_ = a.QuadPart;
        standInTo_ = b.QuadPart;
    }
    if (armed) minimizeFrom_ = ArmedPlace{hwnd, wr, vis};
    RECT out{};
    onMinRect(hwnd, out);
    minimizeFrom_ = ArmedPlace{};
    return unannounced;
}

bool Dock::adoptMinimized(HWND hwnd, const AppIdentity& app) {
    const auto& t = env_.cfg->theme().dock;
    if (!hit_ || t.minimizeIntoAppIcon || !IsWindow(hwnd) || !IsIconic(hwnd) || isHidden(hwnd) || findWindowItem(hwnd)) return false;
    if (genie_.prepared() == hwnd || iconGenies_.count(hwnd)) return false; // сворачивается у нас прямо сейчас
    if (app.empty() || hiddenFromDock(app)) return false;
    DockItem* owner = findItemForApp(app);
    if (!owner) return false;
    WINDOWPLACEMENT wp{sizeof(wp)};
    if (!GetWindowPlacement(hwnd, &wp)) return false;
    const float ww = (float)(wp.rcNormalPosition.right - wp.rcNormalPosition.left);
    const float wh = (float)(wp.rcNormalPosition.bottom - wp.rcNormalPosition.top);
    auto item = std::make_unique<DockItem>();
    item->kind = PinnedEntry::Kind::Window;
    item->window = hwnd;
    // Пропорции окна, каким оно развернётся; вырожденные (окно без размера) — как у обычного окна
    item->placeholderAspect = ww > 0 && wh > 0 ? std::clamp(ww / wh, 0.5f, 2.0f) : 1.4f;
    item->badge = owner->tile;
    item->entry.name = owner->name();
    wchar_t title[256] = {};
    GetWindowTextW(hwnd, title, (int)std::size(title));
    if (title[0]) item->entry.name = title;
    item->entry.exe = app.exePath;
    item->slot.setEpsilon(0.001);
    item->dot.setEpsilon(0.002);
    item->press.setEpsilon(0.002);
    buildWindowTile(*item);
    size_t pos = items_.size();
    for (size_t i = 0; i < items_.size(); ++i)
        if (items_[i]->kind == PinnedEntry::Kind::Trash) {
            pos = i;
            break;
        }
    item->slot.snap(0);
    item->slot.setTarget(1, env_.cfg->motion().dock.slot);
    items_.insert(items_.begin() + pos, std::move(item));
    TLOG("dock: window %p was minimized past the Dock - thumbnail without a picture", (void*)hwnd);
    markDirty();
    return true;
}

bool Dock::onMinRect(HWND hwnd, RECT& out) {
    if (!hit_ || fullscreenHidden_) return false;
    const auto& t = env_.cfg->theme().dock;
    const auto& mo = env_.cfg->motion().dock;
    // [M] HSHELL_GETMINRECT приходит, когда состояние окна уже сменилось, но анимация ещё не началась:
    // IsIconic == true — окно только что свернулось, false — только что развернулось
    const bool minimizing = IsIconic(hwnd) != FALSE;
    if (!minimizing) {
        // Окно разворачивается — растёт из своей миниатюры или из значка приложения
        DockItem* it = findWindowItem(hwnd);
        if (it) {
            // Миниатюра уходит, пока окно растёт из неё
            it->removing = true;
            it->slot.setTarget(0, mo.slot);
            markDirty();
        } else {
            iconGenies_.erase(hwnd);
            it = findItemForApp(identifyWindow(hwnd));
        }
        if (!it) return false;
        out = screenRectOf(*it);
        return true;
    }
    const AppIdentity app = identifyWindow(hwnd);
    if (hiddenFromDock(app)) return false; // программы нет в Dock — окно сворачивает Windows, без миниатюры
    const bool waiting = genie_.prepared() == hwnd; // картинка окна уже на его месте (prepareMinimize)
    // Окно администратора, свёрнутое не активным и без подготовки: его уводит Windows, своей анимацией (общий переключатель
    // выключен, только пока такое окно активное или ждёт «Джинна» — platform/WindowAnimations)
    const bool elevated = isElevatedWindow(hwnd) && minimizeFrom_.hwnd != hwnd && !waiting;
    if (isHidden(hwnd)) {
        // Скрытое окно (у администратора анимацию не выключить) уходит в значок своей программы, без миниатюры
        DockItem* owner = findItemForApp(app);
        if (!owner) return false;
        out = revealedRectOf(*owner);
        return true;
    }
    if (!t.minimizeIntoAppIcon && !findWindowItem(hwnd)) {
        IconImage thumb;
        bool captured = false;
        RECT wr = minimizeFrom_.wr, vis = minimizeFrom_.vis;
        const bool rects = minimizeFrom_.hwnd == hwnd || preMinimizeRects(hwnd, wr, vis);
        const RECT shown = onScreenPart(vis);
        if (waiting && thumbFromGenie(thumb)) {
            captured = true;
        } else if (rects && env_.captureWindow) {
            captured = env_.captureWindow(hwnd, wr, vis, shown, thumb);
        }
        TLOG("dock: capture of minimizing window %p: %d (%dx%d), was at %ld,%ld-%ld,%ld visible %ld,%ld-%ld,%ld on screen %ld,%ld-%ld,%ld%s",
             (void*)hwnd, (int)captured, thumb.width, thumb.height, wr.left, wr.top, wr.right, wr.bottom, vis.left, vis.top, vis.right,
             vis.bottom, shown.left, shown.top, shown.right, shown.bottom, waiting ? " (picture waiting)" : "");
        if (captured) {
            auto item = std::make_unique<DockItem>();
            item->kind = PinnedEntry::Kind::Window;
            item->window = hwnd;
            item->thumb = std::move(thumb);
            wchar_t title[256] = {};
            GetWindowTextW(hwnd, title, (int)std::size(title));
            if (DockItem* owner = findItemForApp(app)) {
                item->badge = owner->tile;
                item->entry.name = owner->name();
            }
            if (title[0]) item->entry.name = title;
            item->entry.exe = app.exePath;
            item->slot.setEpsilon(0.001);
            item->dot.setEpsilon(0.002);
            item->press.setEpsilon(0.002);
            buildWindowTile(*item);
            // Справа от разделителя, перед Корзиной — как в macOS
            size_t pos = items_.size();
            for (size_t i = 0; i < items_.size(); ++i)
                if (items_[i]->kind == PinnedEntry::Kind::Trash) {
                    pos = i;
                    break;
                }
            DockItem* target = item.get();
            items_.insert(items_.begin() + pos, std::move(item));
            // Куда полетит окно: место миниатюры, когда она займёт свой слот
            target->slot.snap(1);
            out = revealedRectOf(*target);
            target->slot.snap(0);
            target->slot.setTarget(1, mo.slot);
            // «Джинн»: картинка окна вытягивается в Dock. Ждала на месте окна — продолжается из неё (без мигания); иначе —
            // кадр окна сейчас. Windows тогда даём само место окна
            bool genie = false;
            if (rects && mo.genie.enabled && !elevated) {
                genie = waiting && genie_.launch(hwnd, out, edge_);
                ComPtr<ID3D11Texture2D> frame;
                RECT crop{};
                // [M] «Джинн» занят другим окном (Win+D сворачивает все сразу: активное — с картинкой, остальные следом) —
                // это окно уводит Windows в его миниатюру; новый «Джинн» оборвал бы идущий (картинка пропадала — мигание)
                if (!genie && !genieBusy(hwnd) && env_.captureFrame && env_.captureFrame(hwnd, wr, vis, shown, frame, crop)) {
                    genie_.start(frame, crop, shown, out, edge_, hwnd);
                    genie = true;
                }
            }
            TLOG("dock: window %p minimizes into thumbnail at %ld,%ld%s", (void*)hwnd, out.left, out.top, genie ? " (genie)" : "");
            lastGenieToIcon_ = false;
            if (genie) {
                const RECT slotRect = out;
                out = shown;
                // --genie-lab: другие ответы Windows — пустой прямоугольник в середине окна или никакого
                const POINT c{(shown.left + shown.right) / 2, (shown.top + shown.bottom) / 2};
                if (labMinRect_ == 1) out = RECT{c.x, c.y, c.x, c.y};
                if (labMinRect_ == 3) out = slotRect; // место миниатюры: Windows уводит окно туда же, куда «Джинн»
                keepGenieFrame(*target); // из него — обратный «Джинн», когда окно развернут из Dock
            }
            if (genie_.prepared() == hwnd) genie_.cancelPrepared();
            markDirty();
            return !(genie && labMinRect_ == 2);
        }
    }
    // Миниатюра уже есть: окно свернулось по EVENT_SYSTEM_MINIMIZESTART — бывает, что это событие приходит раньше вопроса
    // (--genie-lab), — и «Джинн» уже идёт. Windows — само место окна: без ответа она увела бы окно в левый нижний угол
    if (!t.minimizeIntoAppIcon && findWindowItem(hwnd)) {
        RECT wr{}, vis{};
        if (!preMinimizeRects(hwnd, wr, vis)) return false;
        out = onScreenPart(vis);
        return true;
    }
    DockItem* target = findItemForApp(app);
    if (!target) {
        if (waiting) genie_.cancelPrepared(); // ни миниатюры, ни значка — картинку окна убрать
        return false;
    }
    out = revealedRectOf(*target);
    // [M] «Джинн» — и в значок программы (как у Mac с «Сворачивать окна в значок программы»): воронка — к значку, кадр
    // окна хранится по окну (iconGenies_) — из него обратный «Джинн», когда окно развернут из значка. Было: в значок окно
    // уводила Windows своим масштабированием, без «Джинна» (пользователь). Второй вопрос о том же окне (Windows спросила
    // и после EVENT_SYSTEM_MINIMIZESTART) — «Джинн» уже идёт: Windows — само место окна
    RECT wr = minimizeFrom_.wr, vis = minimizeFrom_.vis;
    const bool rects = minimizeFrom_.hwnd == hwnd || preMinimizeRects(hwnd, wr, vis);
    const RECT shown = onScreenPart(vis);
    if (const auto kept = iconGenies_.find(hwnd); kept != iconGenies_.end() && genie_.active() && GetTickCount64() - kept->second.at < 2000) {
        out = shown;
        return rects;
    }
    bool genie = false;
    if (rects && mo.genie.enabled && !elevated) {
        genie = waiting && genie_.launch(hwnd, out, edge_);
        ComPtr<ID3D11Texture2D> frame;
        RECT crop{};
        // «Джинн» занят другим окном — как в ветке миниатюр выше: новый оборвал бы идущий (в том числе обратный, из
        // значка: картинка пропадала, окно не разворачивалось). Это окно уводит в значок Windows
        if (!genie && !genieBusy(hwnd) && env_.captureFrame && env_.captureFrame(hwnd, wr, vis, shown, frame, crop)) {
            genie_.start(frame, crop, shown, out, edge_, hwnd);
            genie = true;
        }
    }
    if (waiting && genie_.prepared() == hwnd) genie_.cancelPrepared();
    TLOG("dock: window %p minimizes into app icon at %ld,%ld%s", (void*)hwnd, out.left, out.top, genie ? " (genie)" : "");
    lastGenieToIcon_ = genie;
    if (genie) {
        keepIconGenie(hwnd);
        out = shown; // Windows — само место окна: окно уже под картинкой
    }
    return true;
}

} // namespace tahoe
