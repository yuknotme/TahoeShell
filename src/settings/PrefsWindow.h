#pragma once
#include "core/Config.h"
#include "core/CloseMotion.h"
#include "core/Spring.h"
#include "design/Design.h"
#include "platform/Monitors.h"
#include "render/Backdrop.h"
#include "render/ColorProfile.h"
#include "render/GlassRenderer.h"
#include "render/Surface.h"
#include "settings/PrefsModel.h"
#include "ui/MenuController.h"
#include "ui/Slider.h"
#include "ui/SmoothScroll.h"
#include "ui/TextEdit.h"

#include <map>
#include <set>

namespace tahoe::prefs {

class PrefsWindow;

// Рисование строки и элементов управления: всё в px окна (pt × масштаб)
struct DrawCtx {
    ID2D1DeviceContext* d2d = nullptr;
    PrefsWindow* win = nullptr;
    RectF rect;          // строка (или своя область) в координатах слоя
    float scale = 1;
    bool hover = false, pressed = false, enabled = true;
    int index = -1;      // плитка: номер варианта; selected — выбранная
    bool selected = false;
};

// Окно «Системных настроек»: настоящее окно Windows (Alt+Tab, Dock, сворачивание) — содержимое через DirectComposition
// с прозрачными углами, тень — отдельное окно-спутник. Внутри: колонка окна и плавающая стеклянная боковая панель
// (стекло видит обои и окна под окном), панель инструментов «‹ ›» и заголовок, прокручиваемые группы строк с эффектом
// края под панелью инструментов, листы и предупреждения. Размеры — theme.json → prefs, цвета — prefs.light/dark
class PrefsWindow {
public:
    struct Env {
        Device* dev = nullptr;
        Config* cfg = nullptr;
        GlassRenderer* glass = nullptr;
        MenuController* menus = nullptr;
        std::function<void()> requestFrame;
        std::function<Backdrop*(HMONITOR)> backdropFor; // фон монитора, на котором окно
        std::function<void()> dpiChanged;
        // Нажали на кнопку, которая откроет меню: стеклу меню понадобится снимок самого окна — начать его заранее
        std::function<void()> menuSoon;
    };
    // Раздел боковой панели
    struct SideItem {
        enum class Style { Item, Account, Suggestion } style = Style::Item;
        std::string id;          // страница, которую открывает раздел
        std::wstring title, subtitle;
        Icon icon;
        int group = 0;           // разрыв между группами
        std::wstring badge;      // красный кружок с числом (предложение)
    };
    // Найденная настройка (поиск)
    struct SearchHit {
        std::string page;        // страница
        std::string row;         // строка на ней (подсветить и прокрутить к ней)
        std::wstring title;      // что нашли
        std::wstring where;      // в каком разделе
    };

    // Источники содержимого — задаёт приложение
    std::function<std::vector<SideItem>()> sideItems;
    std::function<Page(const std::string& pageId)> buildPage;
    std::function<std::string(const std::string& pageId)> sideOf;   // какой раздел подсветить для страницы
    std::function<std::vector<SearchHit>(const std::wstring&)> search;
    bool animateShowClose = true;  // окно появляется и уходит с анимацией (проверки и снимки — нет)
    std::function<void()> onClosed;                                 // окно закрыли — приложение завершается
    std::function<bool()> onBeforeMinimize; // окно сейчас свернут: оболочка готовит «Джинн» (true — ждать WM_APP_GENIE_READY)
    std::function<void(const std::string& pageId)> onPageShown;     // открыли страницу (службы этой панели — в работу)

    bool create(const Env& env, const MonitorInfo& monitor);
    void destroy();
    void showWindow();                         // показать (и активировать)
    void appearanceChanged(bool wasDark);
    void activate();                           // вывести вперёд (повторный запуск)
    void navigate(const std::string& pageId, bool remember = true, const std::string& rowId = {});
    void goBack();
    void goForward();
    void refresh();                            // перестроить страницу (состояние сменилось) с той же прокруткой
    // Система сообщила об изменении (громкость, яркость, устройства): пока тянут ползунок — только перерисовать (страница
    // перестроится, когда его отпустят), иначе — перестроить. Пересборка «Звука» на каждое движение ползунка рвала ход
    void refreshSoon();
    void refreshSidebar();
    // Мониторы сменились (расстановка, разрешение): подложки стекла пересоздаются — забыть старые до этого (их адрес может
    // достаться новой, и окно читало бы её несуществующую часть — падение), взять новые после
    void forgetBackdrops() {
        regions_.clear();
        backdrop_ = nullptr;
    }
    void displaysChanged();
    void showSheet(Sheet s);
    void closeSheet();
    bool sheetOpen() const { return !sheets_.empty(); }
    // Самопроверка полей ввода: какое поле в фокусе, что в поиске, где поле поиска (pt, координаты окна)
    const std::string& testFocusedRow() const { return focusRow_; }
    const std::wstring& testQuery() const { return query_; }
    RectF testSearchRect() const;
    void setQuery(std::wstring q);
    const std::string& page() const { return pageId_; }
    // Стеклянное меню выбора у точки экрана (свои строки — обои, плитки)
    void popupMenu(const std::vector<Option>& options, const std::string& current, std::function<void(const std::string&)> choose, POINT screen);
    float contentScroll() const { return scroll_.value(); }

    bool tick(double dt);
    bool needsRender() const { return dirty_ || shadowDirty_; }
    void render();
    void invalidate();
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

    // Самопроверка
    void testClick(float xPt, float yPt);                 // нажать и отпустить в точке окна (pt)
    void testMouse(UINT msg, float xPt, float yPt);
    void testKey(UINT msg, WPARAM wp);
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
    // Замер плавности (--bench): прокрутка страницы и изменение высоты окна без мыши — время шагов по частям
    std::string bench();
    bool testFind(const std::string& rowId, RectF& out);  // где строка (pt, координаты окна, с учётом прокрутки)
    bool testFindControl(const std::string& rowId, RectF& out); // где элемент строки (переключатель, кнопка выбора)
    bool testSliderTrack(const std::string& rowId, float& x0, float& x1, float& cy); // ход центра ручки ползунка (pt)
    void testReveal(const std::string& rowId) { scrollToRow(rowId); } // прокрутить к строке (она может быть ниже окна)
    // Где ссылка справа в заголовке раздела (pt, координаты окна); пусто — нет такой
    bool testTitleLink(const std::string& groupId, float& xPt, float& yPt, std::wstring& text);
    bool popupOpenFor(const std::string& rowId) const { return !rowId.empty() && rowId == popupRowId_; }
    double testAnim(const std::string& key) const {                    // где сейчас пружина элемента (-1 — нет такой)
        auto it = anims_.find(key);
        return it == anims_.end() ? -1.0 : it->second.value();
    }
    int sideCount() const { return (int)side_.size(); }
    const Page& currentPage() const { return pageData_; }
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

    // Для рисования строк (PrefsRows.cpp)
    const PrefsTheme& T() const { return env_.cfg->theme().prefs; }
    const PrefsColors& C() const { return env_.cfg->prefsColors(); }
    ID2D1SolidColorBrush* brush(Color c, float alpha = 1);
    Font font(float sizePt, DWRITE_FONT_WEIGHT w = DWRITE_FONT_WEIGHT_REGULAR, TextAlign a = TextAlign::Leading);
    ComPtr<IDWriteTextLayout> wrapped(const Font& f, const std::wstring& text, float width, float lineHeightPx);
    void fillRound(ID2D1DeviceContext* d2d, RectF r, float radius, Color c);
    // Размытая тень фигуры (как гауссово размытие): сдвиг вниз dy, σ — px, peak — непрозрачность глубоко под фигурой
    void drawSoftShadow(ID2D1DeviceContext* d2d, RectF r, float radius, float sigma, float peak, float dy);
    void drawIcon(ID2D1DeviceContext* d2d, const Icon& icon, RectF r, float alpha = 1);
    ID2D1Bitmap* imageFor(const std::wstring& path);   // картинки (значки приложений, аватар), кэш
    ID2D1Bitmap* pngBitmap(const std::wstring& path);  // PNG как есть, в родном размере (значки Apple), кэш
    void requestImage(const std::wstring& path);       // загрузить в фоне
    void imageArrived(const std::wstring& path, std::vector<uint8_t> bgra, int w, int h);
    Device* device() const { return env_.dev; }
    Config* config() const { return env_.cfg; }
    bool isActive() const { return active_; }
    // Фон окна (sRGB) — с оттенком обоев, как его рисует стекло: вырезы и заливки «под цвет фона»
    Color windowColor() const { return windowColor_; }
    double clock() const { return clock_; }
    void playSample(std::string name) { sample_=std::move(name); sampleAge_=0; invalidate(); }
    double sampleAge(std::string_view name) const { return sample_==name ? sampleAge_ : -1.; }
    // Анимации элементов по ключу строки (переключатели, флажки, наведение)
    Spring& anim(const std::string& key, double initial);
    // Значение пружины, которая идёт к target: новая — сразу в нём, при смене цели — плавно с параметрами p
    float animTo(const std::string& key, double target, const SpringParams& p);
    bool focusedRow(const std::string& id) const { return focusRow_ == id; }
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
    // Перетаскиваемый ползунок: ручка рисуется там, где её держат (k — 0…1), а не по записанному значению
    bool sliderDragK(const std::string& id, bool second, float& k) const {
        if ((drag_ != Drag::Slider && drag_ != Drag::Slider2) || id != sliderDragId_ || second != (drag_ == Drag::Slider2)) return false;
        k = sliderDrag_.shown(k);
        return true;
    }

private:
    friend class RowPainter;
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK shadowProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT onMessage(UINT msg, WPARAM wp, LPARAM lp);
    void setRect(RECT r, bool moveShadow = true);
    void updateBackdrop();
    void layoutSidebar();
    void layoutPage();
    void ensureLayers();
    void applyQuery();
    void openPopup(const Row& r, RectF control);
    void openFooterMenu(const FooterButton& fb);
    void armMenuPress();
    void revealSideItem();                      // выбранный раздел — в видимую часть боковой панели
    // Свои символы значков (tahoe.flower, tahoe.accessibility, tahoe.lockscreen, tahoe.ethernet): s — сторона значка
    void drawTahoeGlyph(ID2D1DeviceContext* d2d, const std::string& name, ID2D1Brush* b, float cx, float cy, float s);
    void scrollToRow(const std::string& rowId);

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
    void drawSidebar(ID2D1DeviceContext* d2d);
    void drawSidebarList(ID2D1DeviceContext* d2d);
    void drawToolbar(ID2D1DeviceContext* d2d);
    void drawContent(ID2D1DeviceContext* d2d);
    // Полосы прокрутки — по настройке «Показывать полосы прокрутки» [M]: «Всегда» (и «Автоматически» с мышью) — дорожка
    // и ползунок во всю ширину; «При прокручивании» — тонкий ползунок появляется при прокрутке и гаснет, под курсором
    // (и пока его тянут) — во всю ширину, с дорожкой
    struct ScrollbarState {
        Spring shown{0}, wide{0};
        float lastValue = -1;
        double lastActive = -1e9;
        bool hover = false;
    };
    bool overlayScrollbars() const;
    RectF sideScrollTrack() const;    // в координатах окна
    RectF contentScrollTrack() const; // в координатах окна
    bool stepScrollbar(ScrollbarState& st, float value, bool can, bool dragging, double dt);
    static constexpr UINT_PTR kScrollbarTimer = 1; // будильник угасания полосы (таймер своего окна)
    bool updateScrollbarHover();      // курсор над дорожкой изменился — true
    void drawScrollbar(ID2D1DeviceContext* d2d, RectF track, float scroll, float maxScroll, float view, const ScrollbarState& st);
    // Нажатие в дорожку мимо ползунка: «Пролистывание страниц» — на страницу к месту нажатия, «Переход к месту нажатия» —
    // ползунок под курсор (Alt — наоборот, как Option у Mac). true — нажатие было в дорожке
    bool pressScrollTrack(bool side, float x, float y);
    void drawSheets(ID2D1DeviceContext* d2d);
    float sheetShown() const;   // насколько показан лист (0…1): боковая панель под ним бледнеет [M] s8
    void drawEdgeFade(ID2D1DeviceContext* d2d, ID2D1Bitmap1* layer, RectF dst, float center, float scale, float tail, float sigma, float amount);
    void renderShadow();
    void drawShadow(ID2D1DeviceContext* d2d, ID2D1Image* target, D2D1_SIZE_U size); // тень и контур окна в target
    void saveSnapshot(ID3D11Texture2D* windowTex);

    // Мышь и клавиатура
    void onMouse(UINT msg, float x, float y, WPARAM keys);
    bool onKey(UINT msg, WPARAM wp);
    int sideItemAt(float x, float y) const;
    int trafficAt(float x, float y) const;
    bool inDragArea(float x, float y) const;
    int resizeEdgeAt(float x, float y) const;   // 1 — низ, −1 — верх, 0 — нет
    RectF titleLinkRect(size_t group) const;    // ссылка справа в заголовке раздела (координаты содержимого); пусто — нет
    int titleLinkAt(float x, float y) const;    // раздел, чья ссылка под точкой окна, или −1
    // Неподвижная шапка («Обои» [M] s4): первые pinned групп не прокручиваются, прокручиваемое уходит под линию
    int pinnedCount() const { return std::clamp(pageData_.pinned, 0, (int)pageData_.groups.size()); }
    float rowScroll(int group) const { return group < pinnedCount() ? 0.0f : scroll_.value(); }
    bool underHero(int group, float y) const { return heroLine_ >= 0 && group >= pinnedCount() && y < heroLine_ + 1; }

    struct SideRow {
        int item = -1;
        RectF rect;              // в координатах списка (без прокрутки)
    };
    struct LaidRow {
        int group = -1, row = -1;
        RectF rect;              // в координатах содержимого (без прокрутки)
        RectF control;           // главный элемент управления
        bool first = false, last = false;
    };
    // Нажатая, перетаскиваемая и наведённая строки помнятся номером в rows_. Страница перестроилась между нажатием и
    // отпусканием (пришло сканирование Wi-Fi, новое устройство) — номер указывал уже на другую строку, и отпускание
    // срабатывало у неё (подключение не к той сети). Теперь строка находится заново по ключу; не нашлась — нажатие отменено
    struct RowKey {
        Kind kind = Kind::Info;
        std::string id;
        std::wstring title;      // у строки без id — вместе с видом и прежним номером
        bool valid = false;
    };
    struct HeldRows {
        RowKey press, drag, hover;
    };
    RowKey rowKey(int laid) const;
    int findRow(const RowKey& k, int hint) const; // номер строки с этим ключом в нынешних rows_ (hint — прежний) или −1
    HeldRows heldRows() const { return {rowKey(pressRow_), rowKey(dragRow_), rowKey(hoverRow_)}; }
    void rehookRows(const HeldRows& held);        // после перестройки страницы: номера — заново, пропавшая строка — отмена
    struct LaidGroup {
        RectF rect;              // подложка
        RectF titleRect;         // заголовок раздела (и описание)
        RectF leading;           // своя картинка слева от группы (превью обоев)
    };

    friend struct PointerTestPeer;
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
    // Замер (bench): сюда складывается время частей setRect и render, мс; nullptr — не замеряем
    double* prof_ = nullptr;
    // Перетаскивание окна и его края: мышь присылает движения чаще кадров (до 1000 в секунду) — новое место окна
    // запоминается и применяется раз в кадр, прямо перед его рисованием (окно и картинка меняются вместе)
    RECT pendingRect_{};
    bool pendingRectSet_ = false;
    std::optional<RECT> dpiRect_;
    bool settingRect_ = false;
    void reserveForResize(bool on);
    void profAdd(int slot, LARGE_INTEGER since) const;
    bool active_ = true, shadowActive_ = true;
    double clock_ = 0;
    std::string sample_;
    double sampleAge_ = 0;

    // Боковая панель
    std::vector<SideItem> side_;
    std::vector<SideRow> sideRows_;
    float sideContentH_ = 0;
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
    // Будильник листа с отсчётом (Sheet::tick): кадр несколько раз в секунду, пока лист открыт (PrefsWindow::tick)
    static constexpr UINT_PTR kSheetTimer = 4;
    static constexpr UINT kSheetTickMs = 200;
    bool sheetTimer_ = false;
    std::vector<SearchHit> hits_;
    bool searching_ = false;     // идёт поиск: в боковой панели — найденные разделы, в содержимом — результаты

    // Страница
    std::string pageId_;
    Page pageData_;
    // Прежние страницы живут до следующего кадра: их кнопки могли перестроить страницу посреди своего же вызова
    // (запись настройки → refresh), и код кнопки ещё работает со своими данными
    std::vector<std::unique_ptr<Page>> retiredPages_;
    void retirePage() { retiredPages_.push_back(std::make_unique<Page>(std::move(pageData_))); }
    std::vector<LaidGroup> groups_;
    std::vector<LaidRow> rows_;
    float contentH_ = 0;
    float heroLine_ = -1;        // линия под неподвижной шапкой (y окна); −1 — шапки нет
    SmoothScroll scroll_;
    std::vector<std::pair<std::string, float>> back_, forward_; // история: страница и прокрутка
    std::string highlightRow_;   // найденная поиском строка — подсвечена
    double highlightT_ = 0;
    std::string focusRow_;       // поле ввода в фокусе (строка Kind::Field страницы или верхнего листа)
    TextEdit fieldEdit_;         // его правка
    const Row* focusedField() const;
    bool textAt(float x, float y) const; // над полем ввода (поиск или строка-поле) — курсор мыши I-beam, как у Mac
    void focusField(const Row& r, const Font& font, RectF textBox, float x, bool inSheet); // щелчок: фокус, курсор по месту
    void fieldEdited(TextEdit::Result res);
    void searchEdited(TextEdit::Result res);
    std::string popupRowId_;     // строка, чьё меню выбора сейчас открыто (кнопка выбора — нажатой)

    // Ввод
    // Custom — своя строка взяла нажатие (Row::mouse вернул true на WM_LBUTTONDOWN): ей же движение и отпускание
    enum class Drag { None, Window, Resize, Slider, Slider2, ScrollContent, ScrollSide, Text, Custom };
    Drag drag_ = Drag::None;
    bool textDragSearch_ = false, textDragSheet_ = false; // Drag::Text: выделяют в поиске / в поле листа
    POINT dragStart_{};
    RECT dragRect_{};
    int dragEdge_ = 0;
    int dragRow_ = -1;
    bool ignoreRealMouse_ = false;
    bool forceInactive_ = false, forceActive_ = false;
    bool sideFocus_ = true;  // фокус в списке боковой панели (выделение синее), а не в содержимом (серое)
    std::string sliderDragId_;   // ползунок, который держат: его ручка — под курсором
    SliderDrag sliderDrag_;      // общая логика ползунков (ui/Slider.h): за ручку — без прыжка, пока держат — под курсором
    void sliderDragTo(const Row& r, RectF row, float x, bool second, bool final);
    float dragGrab_ = 0;
    int pressRow_ = -1, hoverRow_ = -1, pressPart_ = -1, hoverPart_ = -1;
    int pressSide_ = -1, hoverSide_ = -1;
    int pressNav_ = 0, hoverNav_ = 0;     // −1 назад, 1 вперёд
    int pressTraffic_ = -1;
    bool trafficHover_ = false;
    int pressFooter_ = -1, hoverFooter_ = -1;
    int pressTitleLink_ = -1;             // нажата ссылка в заголовке раздела («Показать все»)
    int pressSheetButton_ = -1, hoverSheetButton_ = -1;
    bool trackingLeave_ = false;
    float mouseX_ = -1, mouseY_ = -1;     // курсор над окном (−1 — ушёл)
    ScrollbarState sideBar_, contentBar_;
    bool zoomed_ = false;
    RECT unzoomed_{};

    // Листы
    struct SheetState {
        Sheet sheet;
        Spring appear{0};
        bool closing = false;
        std::vector<LaidGroup> groups;
        std::vector<LaidRow> rows;
        RectF rect;
        std::vector<RectF> buttons;
    };
    std::vector<std::unique_ptr<SheetState>> sheets_;
    void layoutSheet(SheetState& s);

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
    ComPtr<ID2D1Effect> blur_, crop_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    std::map<std::string, Spring> anims_;
    std::map<std::wstring, ComPtr<ID2D1Bitmap>> images_;
    std::map<std::wstring, ComPtr<ID2D1Bitmap>> pngs_;
    std::set<std::wstring> imagesPending_;
    std::set<std::wstring> stockAvatars_;      // картинки учётной записи «по умолчанию» — рисуем монограмму
public:
    bool imagesPending() const { return !imagesPending_.empty(); } // снимок ждёт картинки
private:
    ComPtr<ID2D1PathGeometry> squircle_;
    // [M] Открытие и закрытие, как у окон программ (motion.windowTransition, refs-2): окно своё, спрятать и показать картинку не нужно —
    // масштаб и прозрачность задаёт композитор, и окну, и его тени. Начало — с первым нарисованным кадром: он самый долгий
    enum class Appear { None, Waiting, Opening, Closing };
    Appear appearing_ = Appear::None;
    Spring appear_{0};
    double appearAge_ = 0;
    bool reopening_ = false;
    CloseMotion closeMotion_;
    motion::OpenPath openMotion_;
    WindowPose pose_, reopenFrom_;
    int appearRenders_ = 0;     // сколько кадров нарисовано, пока окно ждёт появления
    ULONGLONG appearSince_ = 0; // когда окно начало ждать
    void setAppearance(float scale, float opacity, float offsetY = 0, float scaleY = -1);
    void startAppear(Appear what);
    void closeNow();
    Spring titleShown_{0};       // заголовок в панели инструментов (появляется, когда шапка уехала)
    Spring edgeShown_{0};        // эффект края (содержимое ушло под панель инструментов)
    Spring sideEdge_{0};

    std::wstring snapshotPath_;
    std::function<void()> snapshotDone_;
    bool destroyed_ = false;
};

// Рисование и попадания строк страницы (PrefsRows.cpp)
class RowPainter {
public:
    explicit RowPainter(PrefsWindow& w) : w_(w) {}
    // Высота строки при ширине группы, px
    float height(const Row& r, float width);
    // Прямоугольник главного элемента управления (координаты строки)
    RectF control(const Row& r, RectF row);
    RectF fieldTextBox(RectF control); // где текст поля ввода внутри его рамки
    RectF checkUnderSlider(const Row& r, RectF row); // флажок под ползунком («Выключить звук»)
    void draw(ID2D1DeviceContext* d2d, const Row& r, RectF row, int hoverPart, int pressPart, bool rowHover);
    // Часть строки под курсором: 0 — элемент управления, 1..n — флажок/сегмент/плитка/вариант, 100 — ссылка, 101 — «ⓘ», −1 — мимо
    int hit(const Row& r, RectF row, float x, float y);
    // Значение ползунка по x (Slider), second — второй ползунок пары
    double sliderValue(const Row& r, RectF row, float x, bool second); // x — где центр ручки
    SliderTrack knobTrack(const Row& r, RectF row, bool second);       // ход центра ручки (общая логика ui/Slider.h)
    RectF sliderTrack(const Row& r, RectF row, bool second);

    // Общие элементы
    void drawSwitch(ID2D1DeviceContext* d2d, RectF c, float t, float tColor, bool pressed, bool enabled);
    void drawPopupButton(ID2D1DeviceContext* d2d, RectF c, const std::wstring& value, const Icon& icon, bool pressed, bool enabled,
                         bool hot = false);
    void drawButton(ID2D1DeviceContext* d2d, RectF c, const std::wstring& title, bool pressed, bool enabled, bool primary = false,
                    bool hover = false);
    void drawHelp(ID2D1DeviceContext* d2d, RectF c, bool pressed);
    void drawCheck(ID2D1DeviceContext* d2d, RectF c, float t, bool pressed, bool enabled);
    void drawRadio(ID2D1DeviceContext* d2d, RectF c, float t, bool pressed, bool enabled);
    // glass — 0…1: зажатая ручка становится стеклом (общая drawGlassKnob, как в Пункте управления)
    void drawSlider(ID2D1DeviceContext* d2d, RectF track, float t, int ticks, float glass, bool enabled, bool fill = true);
    void drawSpinner(ID2D1DeviceContext* d2d, float cx, float cy, float size);
    void drawChevron(ID2D1DeviceContext* d2d, float cx, float cy, Color c);
    float buttonWidth(const std::wstring& title);
    float footerButtonWidth(const FooterButton& b); // кнопка внизу страницы (кнопка-меню — не уже menuButtonMinWidth)
    float popupWidth(const Row& r);

private:
    // Плитки под подписью (Tiles + wide): левый край и ширина колонок — по ширине подписей, правая — у края строки
    std::vector<std::pair<float, float>> iconTileColumns(const Row& r, RectF row);
    float descHeight(const Row& r, float width);
    // Длинная подпись переносится, а не обрезается [M] s8 («Выключать дисплей в неактивном режиме при работе / от сети
    // питания»): сколько строк займёт подпись строки шириной width
    int titleLines(const Row& r, float width);
    float heightOneLine(const Row& r, float width);
    // Края текста строки — одни и те же для высоты (перенос подписи и описания) и для рисования: иначе подпись на границе
    // ширины при рисовании переносится, а места под вторую строку нет. textLeftIn — от левого края строки
    float textLeftIn(const Row& r);
    float textRightIn(const Row& r, RectF row);
    // Элемент строки с центром по высоте lineCy (control() выбирает её сам; по горизонтали от неё ничего не зависит)
    RectF controlAt(const Row& r, RectF row, float lineCy);
    void drawText(ID2D1DeviceContext* d2d, const Row& r, RectF textArea, float topY);
    PrefsWindow& w_;
};

} // namespace tahoe::prefs
