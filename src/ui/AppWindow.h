#pragma once
#include "core/Config.h"
#include "core/Spring.h"
#include "design/Design.h"
#include "platform/Monitors.h"
#include "render/Backdrop.h"
#include "render/ColorProfile.h"
#include "render/GlassRenderer.h"
#include "render/GpuTimer.h"
#include "render/LayerSurface.h"
#include "render/Readback.h"
#include "render/Surface.h"
#include "settings/PrefsModel.h"
#include "ui/Icon.h"
#include "ui/MenuController.h"
#include "ui/SmoothScroll.h"
#include "ui/TextEdit.h"

#include <map>
#include <set>

namespace tahoe {

// Каркас окна-приложения Tahoe (docs/design-system.md §8–9): настоящее окно Windows (Alt+Tab, Dock, сворачивание) —
// содержимое через DirectComposition с прозрачными углами, тень — отдельное окно-спутник. Внутри: колонка окна и
// плавающая стеклянная боковая панель (стекло видит обои и окна под окном), светофор, поле поиска, панель инструментов
// «‹ ›», прокручиваемое содержимое и список боковой панели с эффектом края, полосы прокрутки, листы и предупреждения,
// перетаскивание окна и края, открытие и закрытие, «Джинн», снимок и замер плавности.
// Что внутри колонки, списка боковой панели, заголовка панели инструментов и листов — рисует и ловит наследник через
// «крючки» ниже: «Системные настройки» (settings/PrefsWindow), потом Finder. Размеры — тема каркаса (frameTheme, по
// умолчанию theme.json → prefs), цвета — prefs.light/dark, стекло — glass.prefs*
class AppWindow {
public:
    struct Env {
        Device* dev = nullptr;
        Config* cfg = nullptr;
        GlassRenderer* glass = nullptr;
        MenuController* menus = nullptr;
        std::function<void()> requestFrame;
        std::function<Backdrop*(HMONITOR)> backdropFor; // фон монитора, на котором окно
        // Нажали на кнопку, которая откроет меню: стеклу меню понадобится снимок самого окна — начать его заранее
        std::function<void()> menuSoon;
    };
    // Чем приложение отличается от другого (числа — не здесь, а в теме каркаса): имена классов окна и тени (по ним Dock
    // и панели находят окно — не менять у готовых приложений), AppUserModelID (своё имя и значок в Dock), заголовок для
    // Alt+Tab (русский — переводится), метка строк журнала
    struct Spec {
        const wchar_t* windowClass = nullptr;
        const wchar_t* shadowClass = nullptr;
        const wchar_t* appId = nullptr;
        std::wstring title;
        const char* logTag = "app";
        // Ширина окна — за левый и правый край и за углы (Finder); без этого ширина постоянная (theme.windowWidth, как у
        // «Системных настроек»), тянется только высота. Не уже windowMinWidth темы каркаса. Зелёная кнопка и двойное
        // нажатие на панель инструментов тогда — по настройке «Действие при двойном нажатии на строку заголовка» и по
        // обеим осям
        bool resizeWidth = false;
        // Поле поиска: в боковой панели под светофором (настройки) или справа на панели инструментов — круглая кнопка,
        // по нажатию раскрывается в поле (Finder, theme.json → frame.searchCollapsed/searchExpanded)
        bool searchInSidebar = true;
        // Где помнить место и размер окна (JSON); пусто — не помнить (окно по центру монитора). Снимкам и проверкам —
        // пусто: окно должно открываться всегда в одном месте
        std::wstring statePath;
        // Прототип П10 (docs/finder-app.md §7): окно с WS_THICKFRAME | WS_MAXIMIZEBOX без рамки (WM_NCCALCSIZE → 0) —
        // Win+стрелки, развёртывание и «Макеты привязки» Windows 11 над зелёной кнопкой (HTMAXBUTTON). Что подтвердилось и
        // что нет — docs/architecture.md → «Каркас окна-приложения»
        bool snapFrame = false;
        // Содержимое прокручивается слоем (docs/architecture.md → «Каркас окна-приложения» → «Слои»): прокрутка — сдвигом
        // визуала DirectComposition, дорисовываются только открывшиеся полосы; стекло и рамка — только когда сменились.
        // Наследник рисует прокручиваемое отдельно (scrollArea, drawScrolled). Прокрутка рисуется на целых пикселях
        // (drawScroll) — и в полной перерисовке, чтобы картинки совпадали
        bool layeredContent = false;
    };
    // Элемент панели инструментов справа (setToolbar): кнопка, сегменты (переключатель вида Finder — по значку на
    // сегмент) или всплывающая кнопка (значок и «⌄», меню — по нажатию). Значки — SF Symbols (design().drawSymbol)
    struct ToolItem {
        enum class Kind { Button, Segmented, Popup };
        Kind kind = Kind::Button;
        std::string id;                      // ключ анимаций и самопроверки — у каждого свой
        std::vector<std::string> symbols;    // у сегментов — по одному на сегмент, у остальных — один
        int selected = 0;                    // сегменты: выбранный
        bool enabled = true;
        std::function<void(int)> onPress;    // кнопка (0) и сегмент (номер) — по отпусканию над тем же элементом, как у Mac
        std::function<void(RECT)> onMenu;    // всплывающая — по нажатию: экранный прямоугольник элемента (меню — под ним)
    };
    // Группа — одна стеклянная капсула (как «‹ ›»), элементы в ней вплотную; группы — справа налево через toolGroupGap
    struct ToolGroup {
        std::vector<ToolItem> items;
    };
    using Sheet = prefs::Sheet;

    AppWindow() = default;
    AppWindow(const AppWindow&) = delete;
    AppWindow& operator=(const AppWindow&) = delete;
    virtual ~AppWindow() = default;

    bool animateShowClose = true;  // окно появляется и уходит с анимацией (проверки и снимки — нет)
    // Первый показ — с активацией; false — без (окно прошлого раза: под окном на переднем плане, фокус не забирает)
    bool activateOnShow = true;
    std::function<void()> onClosed;                                 // окно закрыли — приложение завершается
    std::function<void()> onPlaceChanged; // место или размер окна сменились (там же, где saveState) — Finder пишет свои окна
    std::function<bool()> onBeforeMinimize; // окно сейчас свернут: оболочка готовит «Джинн» (true — ждать WM_APP_GENIE_READY)

    bool create(const Env& env, const MonitorInfo& monitor);
    void destroy();
    void showWindow();                         // показать (и активировать)
    void activate();                           // вывести вперёд (повторный запуск)
    // История «‹ ›» — у наследника (страницы настроек, папки Finder)
    virtual void goBack() {}
    virtual void goForward() {}
    // Мониторы сменились (расстановка, разрешение): подложки стекла пересоздаются — забыть старые до этого (их адрес может
    // достаться новой, и окно читало бы её несуществующую часть — падение), взять новые после
    void forgetBackdrops() {
        regions_.clear();
        backdrop_ = nullptr;
        forgetWindowAverage();
    }
    void displaysChanged();
    // Панель инструментов справа (у Finder: вид, «Группы», «Поделиться · Теги · Ещё»; поиск — Spec.searchInSidebar).
    // Заголовок слева рисует наследник (drawToolbarContent). Группы и элементы — справа налево, раскладка — на лету
    // (поле поиска раскрывается и сдвигает их). Числа — theme.json → frame, движение — motion.json → frame
    void setToolbar(std::vector<ToolGroup> groups);
    void setToolSelected(const std::string& id, int index); // сегменты: выбранный извне (⌘1–4) — «таблетка» едет к нему
    bool testToolRect(const std::string& id, int segment, RectF& out) const; // где элемент (сегмент), pt окна
    // Зелёная кнопка: «Заполнить экран» и обратно (у окна постоянной ширины — только по высоте, как у настроек)
    void toggleZoom();
    bool zoomed() const { return zoomed_; }
    void showSheet(Sheet s);
    void closeSheet();
    bool sheetOpen() const { return !sheets_.empty(); }
    // Самопроверка поля поиска: что в нём и где оно (pt, координаты окна)
    const std::wstring& testQuery() const { return query_; }
    RectF testSearchRect() const;
    void setQuery(std::wstring q);
    float contentScroll() const { return scroll_.value(); }
    // Прокрутка, с которой рисуется содержимое и с которой считаются попадания мыши: у слоя прокрутки — целые пиксели
    float drawScroll() const { return spec_.layeredContent ? std::round(scroll_.value()) : scroll_.value(); }

    bool tick(double dt);
    bool needsRender() const { return dirty_ || shadowDirty_ || scrollDirty_; }
    void render();
    void invalidate();
    // Сменилась только прокрутка содержимого: у окна со слоями — кадр сдвига полотна (основа как есть), иначе — invalidate
    void invalidateScroll();
    // Сменилась часть прокручиваемого (y документа, px: от docTop до docBottom; пришёл значок строки): у окна со слоями —
    // только эта полоса полотна (основа и остальное полотно как есть), иначе — invalidate
    void invalidateScrolled(float docTop, float docBottom);
    HWND hwnd() const { return hwnd_; }
    bool visible() const { return hwnd_ && IsWindowVisible(hwnd_) && !IsIconic(hwnd_); }
    float scale() const { return scale_; }
    float pt(float v) const { return v * scale_; }
    RectF navRect() const;                     // капсула «‹ ›» на панели инструментов
    const MonitorInfo& monitor() const { return monitor_; }

    // Снимок окна (содержимое с тенью — как на экране, над фоном под окном)
    void requestSnapshot(std::wstring path, std::function<void()> done);
    RECT screenRect() const { return rect_; }
    float shadowMargin() const { return shadowMargin_; }
    void moveTo(int x, int y);                 // левый верхний угол окна на экране
    void setHeight(int h);                     // высота окна в px (снимки: окно той же высоты, что на записи Mac)
    void setWidth(int w);                      // ширина окна в px (Spec.resizeWidth; иначе — ничего)
    // Место и размер — в файл Spec.statePath (сам каркас пишет его после перетаскивания, размера, «Заполнить экран» и при
    // закрытии)
    void saveState() const;

    // Самопроверка
    void testClick(float xPt, float yPt);                 // нажать и отпустить в точке окна (pt)
    void testMouse(UINT msg, float xPt, float yPt);
    void testKey(UINT msg, WPARAM wp);
    void testDoubleClick(float xPt, float yPt);           // двойное нажатие (панель инструментов — «Заполнить экран»)
    // Протянуть мышью от точки до точки (pt окна): край, угол, перетаскивание окна. Курсор не двигается — движение
    // считается от dragStart_ (как GetCursorPos у настоящей мыши)
    void testDrag(float x0Pt, float y0Pt, float x1Pt, float y1Pt);
    int testEdgeAt(float xPt, float yPt) const { return resizeEdgeAt(pt(xPt), pt(yPt)); }
    float testSearchOpen() const { return (float)searchOpen_.value(); }
    void testWheel(float xPt, float yPt, int delta);
    float testScroll() const { return scroll_.target() / scale_; }
    float testMaxScroll() const { return scroll_.max() / scale_; }
    float testHeight() const { return height_ / scale_; }
    float testScrollbarShown(bool side) const { return (float)(side ? sideBar_ : contentBar_).shown.value(); }
    float testScrollbarWide(bool side) const { return (float)(side ? sideBar_ : contentBar_).wide.value(); }
    // Почему полоса видна (в журнал самопроверки): режим, наведение, перетаскивание, курсор, прокрутка
    std::string testScrollbarWhy(bool side) const {
        const ScrollbarState& st = side ? sideBar_ : contentBar_;
        char b[240];
        snprintf(b, sizeof(b), "overlay %d hover %d drag %d mouse %.0f,%.0f scroll %.1f of %.1f, active %.2f s ago", (int)overlayScrollbars(),
                 (int)st.hover, (int)drag_, mouseX_, mouseY_, (double)st.lastValue, (double)(side ? sideScroll_ : scroll_).max(), clock_ - st.lastActive);
        return b;
    }
    RectF testScrollTrack(bool side) const {                           // дорожка полосы прокрутки (pt, координаты окна)
        const RectF r = side ? sideScrollTrack() : contentScrollTrack();
        return RectF{r.x / scale_, r.y / scale_, r.w / scale_, r.h / scale_};
    }
    void testScrollTo(float yPt) { scroll_.jumpTo(std::clamp(pt(yPt), 0.0f, std::max(0.0f, scroll_.max()))); invalidate(); }
    void testSideScrollTo(float yPt) { sideScroll_.jumpTo(std::clamp(pt(yPt), 0.0f, std::max(0.0f, sideScroll_.max()))); invalidate(); }
    // Замер плавности (--bench): прокрутка содержимого (рывками и плавно), высота и ширина окна без мыши. Кадры — по часам
    // композитора, как в работе; на каждый кадр — время процессора на изменение, рисование и вывод (без ожидания темпа) и
    // время видеокарты (метки D3D11_QUERY_TIMESTAMP, render/GpuTimer.h), по частям; в отчёте — p50/p95/p99, кадры дороже
    // периода монитора, пропущенные такты и «hitch» (промежуток больше 2.5 периода, как в журнале оболочки)
    std::string bench();
    double testAnim(const std::string& key) const {                    // где сейчас пружина элемента (-1 — нет такой)
        auto it = anims_.find(key);
        return it == anims_.end() ? -1.0 : it->second.value();
    }
    // Обход всех кнопок (--click-all): открытые листы (без закрывающихся), верхний лист, меню выбора
    size_t testSheetCount() const {
        size_t n = 0;
        for (const auto& s : sheets_) n += s->closing ? 0 : 1;
        return n;
    }
    const Sheet* testTopSheet() const {
        for (auto it = sheets_.rbegin(); it != sheets_.rend(); ++it)
            if (!(*it)->closing) return &(*it)->sheet;
        return nullptr;
    }
    bool testSheetsSettled() const { return std::all_of(sheets_.begin(), sheets_.end(), [](const auto& s) { return !s->closing; }); }
    bool testMenuOpen() const { return env_.menus && env_.menus->depth() > 0; }
    void testCloseMenus() { if (env_.menus) env_.menus->closeAll(false); }
    void setActiveForTest(bool on) { active_ = on; invalidate(); }

    // Тема каркаса и общие средства рисования (строки, элементы управления, свои картинки наследника)
    const PrefsTheme& T() const { return frameTheme(); }
    const PrefsColors& C() const { return frameColors(); }
    ID2D1SolidColorBrush* brush(Color c, float alpha = 1);
    Font font(float sizePt, DWRITE_FONT_WEIGHT w = DWRITE_FONT_WEIGHT_REGULAR, TextAlign a = TextAlign::Leading);
    ComPtr<IDWriteTextLayout> wrapped(const Font& f, const std::wstring& text, float width, float lineHeightPx);
    void fillRound(ID2D1DeviceContext* d2d, RectF r, float radius, Color c);
    // Размытая тень фигуры (как гауссово размытие): сдвиг вниз dy, σ — px, peak — непрозрачность глубоко под фигурой
    void drawSoftShadow(ID2D1DeviceContext* d2d, RectF r, float radius, float sigma, float peak, float dy);
    void drawIcon(ID2D1DeviceContext* d2d, const Icon& icon, RectF r, float alpha = 1);
    // Кнопка Tahoe (лист, строка, низ страницы): высота 24, «непрерывный» угол; основная — цвета акцента (у окна не в
    // фокусе — обычная). Ширина — по надписи с полями
    void drawPushButton(ID2D1DeviceContext* d2d, RectF c, const std::wstring& title, bool pressed, bool enabled, bool primary = false,
                        bool hover = false,bool destructive=false,float opacity=1);
    float pushButtonWidth(const std::wstring& title);
    ID2D1Bitmap* imageFor(const std::wstring& path);   // картинки (значки приложений, аватар), кэш
    ID2D1Bitmap* pngBitmap(const std::wstring& path);  // PNG как есть, в родном размере (значки Apple), кэш
    void requestImage(const std::wstring& path);       // загрузить в фоне
    void imageArrived(const std::wstring& path, std::vector<uint8_t> bgra, int w, int h);
    bool imagesPending() const { return !imagesPending_.empty(); } // снимок ждёт картинки
    Device* device() const { return env_.dev; }
    Config* config() const { return env_.cfg; }
    bool isActive() const { return active_; }
    // Фон окна (sRGB) — с оттенком обоев, как его рисует стекло: вырезы и заливки «под цвет фона»
    Color windowColor() const { return windowColor_; }
    double clock() const { return clock_; }
    // Анимации элементов по ключу (переключатели, флажки, наведение)
    Spring& anim(const std::string& key, double initial);
    // Значение пружины, которая идёт к target: новая — сразу в нём, при смене цели — плавно с параметрами p
    float animTo(const std::string& key, double target, const SpringParams& p);
    bool contentFocused() const { return active_ && !sideFocus_; } // фокус в содержимом окна (не в боковой панели)
    // Синее (акцент) — у окна не в фокусе серое [M] c-00.24.38/24.59
    Color accent(Color c) const { return active_ ? c : C().controlInactive; }
    // Снимки с --hold/--click: настоящая мышь (курсор над окном) не мешает нажатию «понарошку»
    void ignoreRealMouse(bool on) { ignoreRealMouse_ = on; }
    // Снимок окна не в фокусе (--inactive): серый светофор и прочее неактивное
    void forceInactive(bool on) { forceInactive_ = on; active_ = active_ && !on; invalidate(); }
    // Снимок (--snapshot) — окно в фокусе, даже если Windows не дал фокус процессу, запущенному в фоне: иначе первый из
    // нескольких снимков подряд выходил неактивным (ровный серый цвет без кромки панели), а следующие — активными
    void forceActive(bool on) { forceActive_ = on; active_ = (active_ || on) && !forceInactive_; invalidate(); }

protected:
    // Полосы прокрутки — по настройке «Показывать полосы прокрутки» [M]: «Всегда» (и «Автоматически» с мышью) — дорожка
    // и ползунок во всю ширину; «При прокручивании» — тонкий ползунок появляется при прокрутке и гаснет, под курсором
    // (и пока его тянут) — во всю ширину, с дорожкой
    struct ScrollbarState {
        Spring shown{0}, wide{0};
        float lastValue = -1;
        double lastActive = -1e9;
        bool hover = false;
    };
    // Раскладка групп строк (prefs::Group, Row) — у страницы наследника и у листа
    struct LaidRow {
        int group = -1, row = -1;
        RectF rect;              // в координатах содержимого (без прокрутки)
        RectF control;           // главный элемент управления
        bool first = false, last = false;
    };
    struct LaidGroup {
        RectF rect;              // подложка
        RectF titleRect;         // заголовок раздела (и описание)
        RectF leading;           // своя картинка слева от группы (превью обоев)
    };
    // Листы
    struct SheetBody { virtual ~SheetBody()=default; };
    struct SheetState {
        std::shared_ptr<SheetBody> custom;
        Sheet sheet;
        Spring appear{0};
        bool closing = false;
        std::vector<LaidGroup> groups;
        std::vector<LaidRow> rows;
        RectF rect;
        std::vector<RectF> buttons;
    };
    // Перетаскивание. Content — своё у наследника (ползунок, своя строка, позже — рамка выделения Finder): движение,
    // отпускание и потерю захвата получает он (contentDragMove / contentDragEnd / contentCaptureLost)
    enum class Drag { None, Window, Resize, Content, ScrollContent, ScrollSide, Text };

    // ───────────── что делает наследник (крючки каркаса; по умолчанию — ничего) ─────────────
    // Тема каркаса: размеры, цвета, стекло и движение. По умолчанию — «Системных настроек» (theme.json → prefs,
    // glass.prefs*, motion.json → prefs); у Finder будут свои разделы со значениями отсюда же
    using FrameMotion = decltype(Motion::prefs);
    virtual const PrefsTheme& frameTheme() const { return env_.cfg->theme().prefs; }
    virtual const PrefsColors& frameColors() const { return env_.cfg->prefsColors(); }
    virtual const GlassStyle& columnGlass(bool active) const { return env_.cfg->prefsColumnGlass(active); }
    virtual const GlassStyle& sidebarGlass(bool active) const { return env_.cfg->prefsSidebarGlass(active); }
    virtual const GlassStyle& windowGlass() const { return env_.cfg->prefsWindowGlass(); }
    virtual const FrameMotion& frameMotion() const { return env_.cfg->motion().prefs; }
    // Панель инструментов и углы — общее у всех приложений (theme.json → frame, motion.json → frame)
    using ToolMotion = decltype(Motion::frame);
    virtual const FrameTheme& toolbarTheme() const { return env_.cfg->theme().frame; }
    virtual const FrameColors& toolbarColors() const { return env_.cfg->frameColors(); }
    virtual const ToolMotion& toolMotion() const { return env_.cfg->motion().frame; }
    virtual void onCreated() {}                                      // окно создано: собрать боковую панель и прочее
    virtual void layoutContent() {}                                  // размер окна сменился: раскладка заново
    // Слой содержимого (x — от края боковой панели, y — от верха окна; прокрутка — scroll_). Полосу прокрутки рисует каркас
    virtual void drawContent(ID2D1DeviceContext* d2d) {}
    // Слой списка боковой панели (координаты — от её левого верхнего угла; прокрутка — sideScroll_)
    virtual void drawSidebarList(ID2D1DeviceContext* d2d) {}
    // Панель инструментов справа от «‹ ›» (заголовок страницы)
    virtual void drawToolbarContent(ID2D1DeviceContext* d2d, RectF nav) {}
    // Свои символы значков (Icon с символом «tahoe.…»): s — сторона значка
    virtual void drawCustomGlyph(ID2D1DeviceContext* d2d, const std::string& name, ID2D1Brush* b, float cx, float cy, float s) {}
    virtual bool canGoBack() const { return false; }
    virtual bool canGoForward() const { return false; }
    virtual void onQueryChanged() {}                                 // поиск сменился (query_)
    virtual void onSearchFocused() {}                                // фокус ушёл в поле поиска: своё поле — отпустить
    virtual void onSearchSubmit() {}                                 // Enter (↓) в поле поиска
    virtual bool textFieldFocused() const { return false; }          // своё поле ввода в фокусе (мигает курсор)
    // Свой такт (заголовок, индикаторы): true — ещё анимируется. Вызывается после прокрутки и появления окна
    virtual bool tickContent(double dt) { return false; }
    virtual std::string describeContent() const { return {}; }       // строка о содержимом в отчёт --bench
    // Слои (Spec.layeredContent; docs/architecture.md → «Каркас окна-приложения» → «Слои»). Где видно прокручиваемое
    // (px окна; пусто — слоёв нет) и как его нарисовать: часть документа doc (x — как у слоя содержимого, от края колонки;
    // y документа = y окна + drawScroll()) со сдвигом dy (y цели = y документа + dy). Рисовать только то, что
    // пересекает doc: полосы слоёв узкие
    virtual RectF scrollArea() const { return {}; }
    virtual void drawScrolled(ID2D1DeviceContext* d2d, const RectF& doc, float dy) {}
    // «Версия» прокручиваемого: сменилась — полотно рисуется заново. 0 — неизвестно: полотно заново при каждой перерисовке
    // основы (наведение на кнопку панели инструментов перерисовывало бы и все строки). Активность окна, фокус, масштаб и
    // оформление каркас добавляет сам
    virtual uint64_t scrolledVersion() const { return 0; }
    // Рисуется основа окна со слоями: прокручиваемое и полосу прокрутки содержимого не рисовать — они в своих слоях
    bool layerBase() const { return layerBase_; }
    // Листы: строки листа (группы prefs::Group) — раскладка от y (растёт), рисование (координаты листа), нажатие мимо
    // кнопок, поле ввода под точкой (lx, ly — координаты листа); лист открылся (до того, как стал верхним) и закрывается
    virtual void layoutSheetBody(SheetState& s, float width, float pad, float& y) {}
    virtual void drawSheetBody(ID2D1DeviceContext* d2d, const SheetState& s, float alpha) {}
    virtual void sheetBodyMouseDown(SheetState& s, float lx, float ly) {}
    virtual bool sheetTextAt(const SheetState& s, float lx, float ly) const { return false; }
    virtual void onSheetShown(const Sheet& s) {}
    virtual bool sheetButtonEnabled(const SheetState&,size_t) const {return true;}
    virtual bool acceptSheetButton(SheetState&,size_t) {return true;}
    virtual void onSheetClosing() {}
    // Ввод. Порядок — как у окна «Системных настроек» (ui/AppWindowInput.cpp): сначала то, что наследник ловит раньше
    // каркаса (поле ввода в фокусе, правый щелчок), потом листы, светофор, край, «‹ ›», поиск, полосы прокрутки, потом
    // содержимое; пустое место тянет окно
    virtual bool contentMessage(UINT msg, WPARAM wp, LPARAM lp, LRESULT& result) { return false; }
    virtual void onDeactivated() {}                                  // окно ушло из фокуса: нажатое — отпустить
    virtual void clearContentHover() {}                              // курсор ушёл из окна
    virtual void cancelContentPress() {}                             // захват мыши потерян посреди нажатия
    virtual bool contentTextAt(float x, float y) const { return false; } // над своим полем ввода (I-beam)
    virtual bool mouseFirst(UINT msg, float x, float y) { return false; } // true — обработано
    virtual void textDragContent(float x) {}               // Drag::Text не в поиске — выделение в своём поле
    virtual void contentDragMove(float x, float y) {}
    virtual void contentDragEnd(float x, float y) {}    // drag_ уже None
    virtual void contentCaptureLost() {}                             // drag_ ещё Content
    // Наведение: changed — сменилось ли что-то у каркаса (светофор, «‹ ›»); вернуть — сменилось ли что-нибудь вообще
    virtual bool hoverContent(float x, float y, bool changed) { return changed; }
    virtual bool pressContent(UINT msg, float x, float y) { return false; } // true — нажатие взято
    virtual bool releaseContentFirst(float x, float y) { return false; }             // до конца перетаскивания
    virtual void releaseContent(float x, float y) {}                                 // после светофора и «‹ ›»
    virtual bool keyFirst(UINT msg, WPARAM wp) { return false; }  // до листов (поле ввода в фокусе)
    virtual bool keyContent(UINT msg, WPARAM wp) { return false; } // поиск не в фокусе: свои клавиши

    // ───────────── каркас ─────────────
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK shadowProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT onMessage(UINT msg, WPARAM wp, LPARAM lp);
    void setRect(RECT r, bool moveShadow = true);
    void updateBackdrop();
    float scaleOn(const MonitorInfo& m) const;
    void finishMove();
    virtual void frameScaleChanged(float old) {}
    bool changingMonitor_=false;
    void ensureLayers();
    // Меню открыто нажатием: отпускание решит, щелчок это (меню остаётся) или «нажал — повёл — отпустил» (MenuController)
    void armMenuPress();
    void searchEdited(TextEdit::Result res);
    bool textAt(float x, float y) const; // над полем ввода (поиск, поле наследника) — курсор мыши I-beam, как у Mac

    // Рисование
    void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg);
    // Фон для стекла боковой панели — то, что видит стекло Mac: под окном его собственный фон (непрозрачный, цвета
    // color), вокруг — обои и окна (за краем области — продолжение края); всё это уже размыто по Гауссу (σ, px) — стекло
    // берёт его без своего размытия. Пересобирается, когда фон, цвет, σ или место окна сменились. false — не вышло
    bool prepareSidebarBackdrop(const Color& color, float sigmaPx);
    ComPtr<ID3D11Texture2D> fillSrc_, fillOut_;
    ComPtr<ID3D11RenderTargetView> fillSrcRtv_;
    ComPtr<ID3D11ShaderResourceView> fillOutSrv_;
    ComPtr<ID2D1Bitmap1> fillSrcBitmap_, fillOutBitmap_;
    ComPtr<ID2D1Effect> fillBorder_, fillBlur_;
    bool fillDirty_ = true;
    Color fillColor_{};
    RECT fillRect_{};
    float fillSigma_ = 0;
    void drawChrome(ID2D1DeviceContext* d2d);
    void drawRim(ID2D1DeviceContext* d2d, const std::vector<RectF>& clips = {}); // кромка окна (поверх всего)
    // Форма окна (маска содержимого) и кромка — «непрерывные» углы; строить их в каждом кадре — десятки мкс, — с прошлого
    // кадра, пока не сменились размер, масштаб и числа
    ID2D1Geometry* windowShape();
    ID2D1Geometry* rimShape();
    struct ShapeCache {
        float w = -1, h = -1, radius = -1, inset = -1, exponent = -1;
        ComPtr<ID2D1PathGeometry> window, rim;
    } shapes_;
    void drawSidebar(ID2D1DeviceContext* d2d);
    void drawToolbar(ID2D1DeviceContext* d2d);
    bool overlayScrollbars() const;
    RectF sideScrollTrack() const;    // в координатах окна
    RectF contentScrollTrack() const; // в координатах окна
    bool stepScrollbar(ScrollbarState& st, float value, bool can, bool dragging, double dt);
    // Будильники своего окна: 1–15 — каркаса (наследнику — с 16)
    static constexpr UINT_PTR kScrollbarTimer = 1; // будильник угасания полосы
    bool updateScrollbarHover();      // курсор над дорожкой изменился — true
    void drawScrollbar(ID2D1DeviceContext* d2d, RectF track, float scroll, float maxScroll, float view, const ScrollbarState& st);
    // Нажатие в дорожку мимо ползунка: «Пролистывание страниц» — на страницу к месту нажатия, «Переход к месту нажатия» —
    // ползунок под курсор (Alt — наоборот, как Option у Mac). true — нажатие было в дорожке
    bool pressScrollTrack(bool side, float x, float y);
    void drawSheets(ID2D1DeviceContext* d2d);
    float sheetShown() const;   // насколько показан лист (0…1): боковая панель под ним бледнеет [M] s8
    void layoutSheet(SheetState& s);
    void drawEdgeFade(ID2D1DeviceContext* d2d, ID2D1Bitmap1* layer, RectF dst, float center, float scale, float tail, float sigma, float amount);
    void renderShadow();
    ComPtr<ID2D1Bitmap1> shadowMask_;            // маска тени (drawShadow), с запасом
    ComPtr<ID2D1Effect> shadowFx_, shadowCrop_;
    void drawShadow(ID2D1DeviceContext* d2d, ID2D1Image* target, D2D1_SIZE_U size); // тень и контур окна в target
    void saveSnapshot(ID3D11Texture2D* windowTex);

    // Мышь и клавиатура
    void onMouse(UINT msg, float x, float y, WPARAM keys);
    bool onKey(UINT msg, WPARAM wp);
    int trafficAt(float x, float y) const;
    bool inDragArea(float x, float y) const;
    // Край окна под точкой: сочетание kEdge* (угол — два), 0 — нет. У окна постоянной ширины — только верх и низ
    enum : int { kEdgeLeft = 1, kEdgeTop = 2, kEdgeRight = 4, kEdgeBottom = 8 };
    int resizeEdgeAt(float x, float y) const;
    void titleDoubleClick();                    // двойное нажатие на панель инструментов
    bool loadState(RECT& r, MonitorInfo& m) const; // место и размер из Spec.statePath (px того монитора)
    // Поле поиска (px окна): в боковой панели или справа на панели инструментов
    RectF searchRect() const;
    // Панель инструментов: раскладка справа налево (группы и элементы, px окна)
    struct LaidTool {
        RectF group;
        std::vector<RectF> items;
    };
    std::vector<LaidTool> layoutTools() const;
    float toolItemWidth(const ToolItem& it) const;
    struct ToolRef {
        int group = -1, item = -1, seg = -1;
        bool operator==(const ToolRef&) const = default;
        bool valid() const { return group >= 0; }
    };
    ToolRef toolAt(float x, float y) const;
    void drawGlassCapsule(ID2D1DeviceContext* d2d, RectF r);  // капсула-стекло панели инструментов («‹ ›», группы, поиск)
    void drawTools(ID2D1DeviceContext* d2d);
    void drawToolbarSearch(ID2D1DeviceContext* d2d);
    std::vector<ToolGroup> toolGroups_;
    ToolRef hoverTool_, pressTool_;
    Spring searchOpen_{0};      // поле поиска справа раскрыто (0 — круглая кнопка, 1 — поле)
    // П10 (Spec.snapFrame): зелёная кнопка — «кнопка развернуть» для Windows (HTMAXBUTTON): над ней сообщения мыши
    // приходят как WM_NC*, а не клиентские
    bool trackingNcLeave_ = false;
    LRESULT snapMessage(UINT msg, WPARAM wp, LPARAM lp, bool& handled);

    Spec spec_;
    Env env_;
    HWND hwnd_ = nullptr, shadow_ = nullptr;
    Surface surface_, shadowSurface_;
    MonitorInfo monitor_;
    float scale_ = 1;
    RECT rect_{};                // окно на экране (без тени)
    float width_ = 0, height_ = 0;
    float shadowMargin_ = 0;
    Backdrop* backdrop_ = nullptr;
    std::map<Backdrop*, int> regions_;
    bool dirty_ = false, shadowDirty_ = true;
    uint64_t presented_ = 0;      // сколько кадров окна отдано композитору (замер: нарисован ли кадр)
    uint64_t baseFrames_ = 0;     // из них — с перерисовкой основы (самопроверка слоёв)
    float scrollSeen_ = -1;       // прокрутка, с которой нарисован последний кадр: сменилась — кадр (tick)
    // Замер (bench): сюда складывается время частей setRect и render, мс (слоты kProf*); nullptr — не замеряем. gpuProf_ —
    // метки видеокарты по тем же слотам
    static constexpr int kProfSlots = GpuFrameTimer::kSlots;
    enum : int {
        kProfWindowPos = 0, kProfSurfaceResize = 1, kProfShadowResize = 2, kProfLayout = 3, kProfBackdrop = 4,
        kProfShadow = 5, kProfGlass = 6, kProfLayers = 7, kProfChrome = 8, kProfPresent = 9, kProfShadowD2D = 10,
        kProfShadowPresent = 11, kProfWindowColor = 12, kProfCommit = 13, kProfStrips = 14, kProfBand = 15,
        // части рисования строк у наследника (Finder) и рамки — только для отчёта
        kProfRowLayouts = 16, kProfRowText = 17, kProfRowShapes = 18, kProfRowIcons = 19, kProfToolbar = 20, kProfSidebar = 21,
        kProfEdge = 22, kProfSub = 23, kProfBandContent = 24, kProfBandMask = 25, kProfBandEffect = 26, kProfBandDeliver = 27
    };
    double* prof_ = nullptr;
    GpuFrameTimer* gpuProf_ = nullptr;
    // Часть кадра от создания до конца области — в слот замера (без замера — ничего)
    struct ProfScope {
        const AppWindow* w;
        int slot;
        LARGE_INTEGER t{};
        ProfScope(const AppWindow* win, int s) : w(win), slot(s) {
            if (w->prof_) QueryPerformanceCounter(&t);
        }
        ~ProfScope() {
            if (w->prof_) w->profAdd(slot, t);
        }
    };
    void gpuMark(int slot) {
        if (gpuProf_) gpuProf_->mark(slot);
    }
    // Перетаскивание окна и его края: мышь присылает движения чаще кадров (до 1000 в секунду) — новое место окна
    // запоминается и применяется раз в кадр, прямо перед его рисованием (окно и картинка меняются вместе)
    RECT pendingRect_{};
    bool pendingRectSet_ = false;
    void reserveForResize(bool on);
    void profAdd(int slot, LARGE_INTEGER since) const;
    bool active_ = true, shadowActive_ = true;
    double clock_ = 0;

    // Боковая панель: прокрутка списка (сам список — у наследника), поле поиска
    float sideContentH_ = 0;     // высота списка (задаёт наследник при раскладке)
    SmoothScroll sideScroll_;
    std::wstring query_;
    TextEdit searchEdit_;        // поле поиска (курсор, выделение); query_ — то, что уже ищется
    bool searchFocused_ = false;
    // Мигание курсора ввода — будильником окна, пока поиск или поле в фокусе и окно активно (без кадров в простое)
    CaretBlink blink_;
    static constexpr UINT_PTR kCaretTimer = 2;
    void updateBlink();
    // Свернуть окно в Dock. «Джинн» — у оболочки: сначала onBeforeMinimize (картинка окна на его месте), сворачиваем по
    // ответу WM_APP_GENIE_READY (или через kMinimizeWaitMs, если оболочка молчит)
    void minimize();
    void minimizeNow();
    bool minimizeWaiting_ = false;
    static constexpr UINT_PTR kMinimizeTimer = 3;
    static constexpr UINT kMinimizeWaitMs = 200;
    // Будильник листа с отсчётом (Sheet::tick): кадр несколько раз в секунду, пока лист открыт (AppWindow::tick)
    static constexpr UINT_PTR kSheetTimer = 4;
    static constexpr UINT kSheetTickMs = 200;
    bool sheetTimer_ = false;

    // Содержимое: высота (задаёт наследник при раскладке) и прокрутка
    float contentH_ = 0;
    float heroLine_ = -1;        // линия под неподвижной шапкой (y окна); −1 — шапки нет
    SmoothScroll scroll_;

    // Ввод
    Drag drag_ = Drag::None;
    bool textDragSearch_ = false; // Drag::Text: выделяют в поиске (иначе — в поле наследника)
    POINT dragStart_{};
    RECT dragRect_{};
    int dragEdge_ = 0;            // Drag::Resize: какие края тянут (kEdge*)
    bool ignoreRealMouse_ = false;
    bool forceInactive_ = false, forceActive_ = false;
    bool sideFocus_ = true;  // фокус в списке боковой панели (выделение синее), а не в содержимом (серое)
    float dragGrab_ = 0;
    int pressNav_ = 0, hoverNav_ = 0;     // −1 назад, 1 вперёд
    int pressTraffic_ = -1;
    bool trafficHover_ = false;
    int pressSheetButton_ = -1, hoverSheetButton_ = -1;
    bool trackingLeave_ = false;
    float mouseX_ = -1, mouseY_ = -1;     // курсор над окном (−1 — ушёл)
    ScrollbarState sideBar_, contentBar_;
    bool zoomed_ = false;
    RECT unzoomed_{};

    std::vector<std::unique_ptr<SheetState>> sheets_;

    // Слои для эффекта края (содержимое и список боковой панели рисуются в них, верх — размыт)
    ComPtr<ID2D1Bitmap1> contentLayer_, sideLayer_;
    // Цветовое управление (theme.colorProfiles), как у macOS. Стекло считается в sRGB и сразу пересчитывается в профиль
    // монитора — в самом шейдере (DisplayTransform; профиль сложнее матрицы — эффектом по кадру, Surface::
    // setColorManagement, до содержимого). [M] Так стекло Mac: кромка боковой панели ярче стекла
    // в одно и то же число раз именно в sRGB, а пересчёт в профиль монитора пользователя (узкий охват) делает фиолетовые и
    // жёлтые оттенки насыщеннее — подобранное прямо в цветах монитора стекло этого не повторяло. То, что рисует D2D, —
    // в свой слой, через тот же пересчёт и поверх (ColorLayer): полупрозрачное (подписи, заливки, кромка окна) ложится
    // на стекло уже в цветах монитора, как его и подбирали
    std::wstring cmDevice_;
    bool cmKnown_ = false;
    DisplayTransform displayTx_;
    bool displayTxOn_ = false;
    ColorLayer colorLayer_;
    void ensureColorManagement();
    // Цвет фона окна этого кадра (sRGB, с оттенком обоев) — для того, что рисует D2D «под цвет фона»
    Color windowColor_{0.161f, 0.161f, 0.161f, 1};
    // Средний цвет фона под окном (от него — оттенок фона окна). [M] Чтение с ожиданием GPU в каждом кадре стоило кадру
    // 0.3–1 мс простоя процессора (замер --bench, 03.12.2026). Теперь копия участка mip ставится в очередь GPU, только
    // когда сменились подложка или место и размер окна (кольцо из трёх копий, render/Readback.h), и читается без ожидания
    // кадром-двумя позже; в кадре — готовое значение. С ожиданием — только самый первый кадр окна и снимок (--snapshot:
    // снимки до и после совпадают попиксельно)
    struct WindowAverage {
        GpuReadback rb[3];
        RECT copied[3]{};    // участок каждой копии
        uint64_t seq[3]{};   // порядок копий (новее — больше)
        uint64_t nextSeq = 1, valueSeq = 0;
        int next = 0;
        float rgb[3]{};
        bool have = false;   // значение есть
        bool dirty = true;   // фон сменился после последней копии
        RECT asked{};        // участок последней копии
    };
    WindowAverage avg_;
    // Самопроверка слоёв: средний цвет — с ожиданием GPU (обе картинки сравнения — с одним и тем же цветом; копия без
    // ожидания, пришедшая между ними, меняла оттенок всего окна на 1–3 из 255 — проверка ревью 03.12.2026)
    bool avgSync_ = false;
    bool windowAverage(const RECT& on, float rgb[3], bool sync);
    bool windowAveragePending() const;
    void forgetWindowAverage();
    ComPtr<ID2D1Effect> blur_, crop_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    std::map<std::string, Spring> anims_;
    std::map<std::wstring, ComPtr<ID2D1Bitmap>> images_;
    std::map<std::wstring, ComPtr<ID2D1Bitmap>> pngs_;
    std::set<std::wstring> imagesPending_;
    std::set<std::wstring> stockAvatars_;      // картинки учётной записи «по умолчанию» — рисуем монограмму
    ComPtr<ID2D1PathGeometry> squircle_;
    // [M] Открытие и закрытие, как у окон программ (motion.windowTransition, refs-2): окно своё, спрятать и показать картинку не нужно —
    // масштаб и прозрачность задаёт композитор, и окну, и его тени. Начало — с первым нарисованным кадром: он самый долгий
    enum class Appear { None, Waiting, Opening, Closing };
    Appear appearing_ = Appear::None;
    Spring appear_{0};
    double appearAge_ = 0;
    bool reopening_ = false;    // открытие повернуло закрытие вспять (showWindow): прозрачность тоже возвращается, с той же k
    int appearRenders_ = 0;     // сколько кадров нарисовано, пока окно ждёт появления
    ULONGLONG appearSince_ = 0; // когда окно начало ждать
    void setAppearance(float scale, float opacity);
    void startAppear(Appear what);
    void closeNow();
    Spring edgeShown_{0};        // эффект края (содержимое ушло под панель инструментов)
    Spring sideEdge_{0};

    std::wstring snapshotPath_;
    std::function<void()> snapshotDone_;
    bool destroyed_ = false;

    // ───── слои (Spec.layeredContent) ─────
    // Основа — поверхность окна (surface_): стекло и всё, что над ним, кроме прокручиваемого. Над ней — визуалы
    // DirectComposition: полотно (строки с запасом по высоте, прокрутка — сдвиг визуала, дорисовываются только открывшиеся
    // полосы) в контейнере с обрезкой и две полосы, которые рисуются каждый кадр прокрутки: справа (полоса прокрутки и
    // концы строк под ней) и снизу (угол окна и кромка — строки там обрезаны формой окна). Всё — на общем устройстве, Commit
    // — один за кадр
    struct Layers {
        bool on = false;                       // визуалы слоёв — под визуалом окна
        ComPtr<IDCompositionVisual> clip;      // контейнер полотна (обрезка — его прямоугольник)
        LayerSurface tile, right, bottom;
        ComPtr<ID3D11Texture2D> tileTmp;       // перенос нарисованного при смене запаса полотна
        ComPtr<ID2D1Bitmap1> scratchA, scratchB; // промежуточные: содержимое полосы (и полосы полотна); B — размером с окно
        RectF tileRect, rightRect, bottomRect; // где они в окне, px (целые)
        UINT tileH = 0;                        // высота полотна (видимое × 2)
        float tileTop = 0;                     // y документа первой строки пикселей полотна
        float validTop = 0, validBottom = 0;   // нарисованная часть полотна (y документа)
        float shownScroll = -1;
        uint64_t strips = 0, redraws = 0, recenters = 0, frames = 0, patches = 0; // самопроверка и замер
        uint64_t version = 0;                  // scrolledVersion и состояние окна, с которыми нарисовано полотно
        bool tileNew = false;                  // полотно создано заново (layersPrepare) — нарисовать всё видимое
        float dirtyTop = 0, dirtyBottom = 0;   // часть полотна, которую нарисовать заново (invalidateScrolled), y документа
        bool bareBase = false;                 // выведенная основа — без прокручиваемого (его показывают слои)
        ULONGLONG failedAt = 0;                // слои не создались — до kLayersRetryMs после этого полная перерисовка
    } layers_;
    // [≈] Слои не создались (видеопамять, сбой драйвера) — новая попытка не раньше, чем через это время: каждый кадр без
    // них — полная перерисовка, как у окна без слоёв
    static constexpr ULONGLONG kLayersRetryMs = 1000;
    bool layerBase_ = false;
    bool scrollDirty_ = false;     // сменилась только прокрутка
    bool forceFull_ = false;       // самопроверка: полная перерисовка (сравнение со слоями)
    bool noPace_ = false;          // самопроверка: кадр сейчас, без темпа монитора (testRenderNow — «кадр часов»)
    bool resizing_ = false;        // тянут край (reserveForResize): всё меняется каждый кадр — полная перерисовка
    bool layeredWanted() const;
    void layersGeometry(RectF& tile, RectF& right, RectF& bottom) const;
    // Поверхности и визуалы слоёв этого размера — до того, как основа выводится без прокручиваемого (не вышло — кадр
    // полностью, слои выключены на kLayersRetryMs)
    bool layersPrepare();
    void renderLayers(bool baseNew);
    void hideLayers();
    bool layersScratch(UINT w, UINT h);
    void renderTileStrip(float docTop, float docBottom);
    void renderBand(LayerSurface& L, const RectF& rect);

public:
    // Самопроверка слоёв: картинка слоями (основа, полотно, полосы — сложенные так же, как пиксели складывает D2D) против
    // полной перерисовки в том же положении. pixels — сколько пикселей окна правее колонки боковой панели различается (−1 —
    // слоёв нет), maxDiff — наибольшая разница канала; sidePixels, sideMax — то же в колонке боковой панели (слоёв там нет,
    // её стекло видит фон, который меняется сам). dump — путь без расширения: туда обе картинки и разница (PNG), если
    // различаются
    struct LayerCompare {
        int pixels = -1, maxDiff = 0, sidePixels = 0, sideMax = 0;
        RECT box{};
        uint64_t strips = 0, redraws = 0, recenters = 0;
    };
    LayerCompare testCompareLayers(const std::wstring& dump = L"");
    bool testLayersOn() const { return layers_.on; }
    uint64_t testLayerStrips() const { return layers_.strips; }
    uint64_t testLayerPatches() const { return layers_.patches; }
    uint64_t testBaseFrames() const { return baseFrames_; }
    // Переход «слои → полная перерисовка» в такте, когда основа ещё не готова (темп монитора): основа со слоями выведена
    // только что, и сразу нужна полная (как начало перетаскивания края). На экране всегда либо слои над основой без
    // прокручиваемого, либо основа с ним — кадра без строк нет
    struct LayerSwitch {
        bool layersBefore = false;    // слои были
        bool paced = false;           // кадр сразу после — не вышел (темп)
        bool layersPaced = false, barePaced = false; // после него: слои, основа без прокручиваемого
        bool layersAfter = true, bareAfter = true;   // после следующего такта
    };
    LayerSwitch testLayersOffSwitch();
    // Слоёв нет и не будет (forceFull_ — как лист), прокрутка «на месте» (jumpTo в то же значение + invalidateScroll: ползунок
    // тянут вбок или за край), такт и кадр: слои не возвращаются поверх основы со строками, кадр — полный (ревью 03.12.2026,
    // проба P1)
    struct SameScroll {
        bool layersAfterFull = true;               // слои после полного кадра
        bool layersAfter = true, bareAfter = true; // после кадра прокрутки «на месте»
        uint64_t baseFramesAdded = 0;              // кадров основы за него
    };
    SameScroll testSameScrollWithoutLayers();
    // Нарисовать накопившееся сейчас (как кадр часов, без темпа монитора) и сдвинуть прокрутку без перерисовки основы (как
    // колесо)
    void testRenderNow() {
        noPace_ = true;
        if (needsRender()) render();
        noPace_ = false;
    }
    void testScrollLayer(float yPt) {
        scroll_.jumpTo(std::clamp(pt(yPt), 0.0f, std::max(0.0f, scroll_.max())));
        invalidateScroll();
    }
    float testTileTop() const { return layers_.tileTop; }
};

} // namespace tahoe
