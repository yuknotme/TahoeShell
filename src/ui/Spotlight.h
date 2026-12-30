#pragma once
#include "design/Design.h"
#include "platform/ClipboardHistory.h"
#include "platform/IconLoader.h"
#include "platform/FileTags.h"
#include "platform/RecentItems.h"
#include "platform/ResultJobs.h"
#include "platform/SearchService.h"
#include "ui/GlassPopup.h"
#include "ui/MenuModel.h"
#include "ui/SmoothScroll.h"
#include "ui/TextEdit.h"

namespace tahoe {

// Недавнее для режимов Spotlight — собирается в фоновом потоке и приходит сообщением WM_APP_BROWSE: программы
// (журнал запусков Windows) и документы (папка «Недавние»), у документов — программа, которая их открывает
struct SpotlightRecent {
    uint64_t generation = 0;
    RecentLists lists;
    std::vector<std::wstring> docApps;    // по документу: «Фотографии», «Блокнот» — плашки-фильтры «Файлов»
    std::vector<std::wstring> docFolders; // по документу: папка, как её называет Проводник («Загрузки») — подпись в списке
    std::vector<std::wstring> docAppIcons; // по документу: значок его программы (источник IconLoader) — на углу превью
};

// Spotlight Tahoe: стеклянная капсула поиска по центру экрана; с первой буквой раскрывается в панель
// результатов (приложения, действия, настройки, файлы, калькулятор — всё вместе, по релевантности).
// Повели мышью (где угодно) — из правого края строки «каплей» выплывают четыре круглые кнопки режимов (как у Mac):
// «Приложения», «Файлы», «Действия», «Буфер обмена» (Ctrl+1…4 — ⌘1…⌘4); начали печатать — уходят обратно в строку.
// Режим — панель со своим полем-фильтром: сетка программ (844 × 577, плашки-категории), недавние документы с превью и
// плашками-программами, действия разделами, журнал буфера обмена.
// Размеры и пружины — замеры по записи экрана Mac пользователя, WWDC25 и снимкам MacStories (theme.json → spotlight,
// motion.json → spotlight).
class Spotlight : public GlassPopup {
public:
    enum class Mode { Search, Apps, Files, Actions, Clipboard };

    Spotlight() {
        takesFocus = true;
        windowTitle = L"Spotlight";
        // Окно пересчитывается в профиль монитора целиком, вместе со стеклом: текст «светится» сложением со стеклом
        // (plus-lighter, как у Mac), а стекло, подобранное по записи Mac в sRGB, идёт той же цепочкой, что у macOS
        colorManaged = true;
        vibrantDisplay = true;
    }
    // notify — окно, которому фоновые потоки шлют WM_APP_BROWSE (недавнее для режимов)
    void setServices(SearchService* search, IconLoader* icons, ClipboardHistory* clipboard, HWND notify) {
        search_ = search;
        icons_ = icons;
        clipboard_ = clipboard;
        notify_ = notify;
    }
    // Действия «действие:имя» (заблокировать, выключить, настройки TahoeShell, «control:<элемент>» …) выполняет App
    std::function<void(const std::string& action)> onAction;
    // Состояние переключателя действия «control:…» (Пункт управления): 1 — вкл., 0 — выкл., −1 — не переключатель
    std::function<int(const std::wstring& target)> actionState;
    // Меню «···» панели режима: App открывает его своим MenuController у точки экрана
    std::function<void(std::vector<MenuItem> items, POINT anchor, const MonitorInfo& monitor)> onMenu;
    // Запомнить выбор вида (значки / список) в user.json
    std::function<void(const std::string& path, Json value)> setUser;

    void toggle(const MonitorInfo& monitor, Backdrop* backdrop);
    void showMode(Mode m) { setMode(m); } // открытому Spotlight — режим (активный угол «Приложения»)
    // Мышь сдвинулась (хук мыши — по всему экрану, и над самим Spotlight): кнопки режимов выплывают, как у Mac
    void pointerMoved() { pointerActivity(false); }
    // Быстрые клавиши действий из настроек (theme.spotlight.quickKeys) — и в поиск
    void setQuickKeys(const std::vector<std::pair<std::wstring, std::wstring>>& keys);
    void filesReady(uint64_t generation);
    std::function<spot::Snapshot()> context;
    std::function<bool(const spot::Plan&,const spot::Snapshot&)> perform;
    std::function<void(const std::wstring&)> onShelf,onPreview;
    std::function<void(std::wstring)> feedback;
    void startTools(const std::wstring& storage);
    void toolsReady();
    void clearPrivate();
    void syncTools();
    bool toolsBusy() const {return saving_ || stateJobs_.busy() || !confirm_.empty();}
    void stopTools();
    void recentReady(std::unique_ptr<SpotlightRecent> recent);
    void readRecentReply() { recentReady(recentJobs_.take()); }
    void clipboardReady();
    bool onIconReady(uint64_t id, IconImage& img);

    // Самопроверка
    void testType(const std::wstring& text);
    void testKey(WPARAM vk, int mods = 0) { keyDown(vk, mods); }
    const TextEdit& testEdit() const { return edit_; }
    int resultCount() const { return (int)results_.size(); }
    std::wstring resultTitle(int i) const { return i >= 0 && i < (int)results_.size() ? results_[i].title : L""; }
    Mode mode() const { return mode_; }
    void testSetMode(Mode m) { setMode(m); }
    void testSetList(bool list) { setListView(list); }
    float buttonsShown() const { // доля «вышедших» кнопок: самый отстающий круг (0 — все в строке)
        return (float)std::min({circle_[0].value(), circle_[1].value(), circle_[2].value(), circle_[3].value()});
    }
    void testPointerMoved() { pointerActivity(true); } // как движение мыши человека (настоящая мышь в самопроверке не в счёт)
    double liquidTime() const { return emergeT_ > 1e8 ? -1.0 : emergeT_; } // с от начала выхода кнопок (−1 — вышли)
    int liquidState() const { return (int)liquid_; } // 0 — кнопки в строке, 1 — вышли (выходят), 2 — уходят в панель
    bool resultsWaiting() const { return resultsWait_; } // результаты ждут, пока кнопки уйдут в строку
    RectF testPanel() const { return panelRect(1.0f); }   // форма стекла сейчас (px окна)
    int hoveredButton() const { return hoverButton_; }
    int browseCount() const { return (int)cells_.size(); }
    int browseSelection() const { return bsel_; }
    std::wstring browseTitle(int i) const { return i >= 0 && i < (int)cells_.size() ? cells_[i].item.title : L""; }
    int browseSections() const { return (int)sections_.size(); }
    int chipCount() const { return (int)chips_.size(); }
    std::wstring chipTitle(int i) const { return i >= 0 && i < (int)chips_.size() ? chips_[i].title : L""; }
    POINT testChipPoint(int i) const;
    int category() const { return category_; }
    bool recentArrived() const { return recent_ != nullptr; }
    bool clipboardArrived() const { return clipGen_ > 0; }
    std::wstring placeholderText() const; // что написано в пустом поле (подсказка или имя режима под курсором)
    // Быстрые клавиши строки «Действий»: щелчок по плашке, набор, ↩
    void testQuickKeys(int cell, const std::wstring& keys);
    std::wstring quickKeysOf(const std::wstring& target) const {
        auto it = quickKeys_.find(target);
        return it == quickKeys_.end() ? std::wstring() : it->second;
    }
    // Свои «недавние документы» и записи буфера: снимки самопроверки — без личных файлов и содержимого буфера
    void testSetRecent(std::unique_ptr<SpotlightRecent> r);
    void testSetClips(std::vector<ClipItem> clips, ClipboardHistory::Status status);
    // Точки (pt, координаты содержимого) — для щелчков самопроверки
    POINT testButtonPoint(int i) const;
    POINT testBarPoint() const;
    POINT testMenuButtonPoint() const;
    POINT testCellPoint(int i) const;

protected:
    void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) override;
    void drawContent(ID2D1DeviceContext* d2d, float appear) override;
    std::vector<RECT> hitRects() override;
    void onMouse(UINT msg, POINT local) override;
    LPCWSTR cursorAt(POINT local) override; // над строкой поиска — курсор ввода текста
    bool onKeyMsg(UINT msg, WPARAM wp) override;
    bool tickContent(double dt) override;
    void onTimer(UINT_PTR id) override;
    void onHide() override;

private:
    // Кнопки режимов: Out — выходят или вышли; In — уходят или ушли в строку; Absorb — уходят в панель режима
    enum class Liquid { In, Out, Absorb };
    struct Icon {
        uint64_t lastUse = 0;
        uint64_t request = 0;
        ComPtr<ID2D1Bitmap> bitmap;
        bool framed = false; // превью файла (картинка без прозрачных углов) — с тонкой рамкой и тенью, как у Finder
        int tile = -1;       // значок программы — плитка в сетке Apple (render/IconTile, IconTileKind); −1 — картинка как есть
        int px = 0;          // сторона плитки, px
    };
    // Элемент панели режима: программа, документ, действие или запись буфера обмена
    struct Cell {
        SearchItem item;
        int clip = -1;      // запись журнала буфера (индекс в clips_)
        std::wstring right; // справа серым: «Вкл.» / «Выкл.» у переключателей
        std::wstring badge, badgeName; // «Файлы»: значок программы документа (источник IconLoader) и её имя — на углу превью
        RectF rect;         // px, x — от левого края панели, y — от верха прокручиваемой области
    };
    struct Section {
        std::wstring title; // пусто — без заголовка
        int first = 0, count = 0; // элементы раздела в cells_
        float top = 0;      // px от верха прокручиваемой области: строка заголовка
        float line = -1;    // линия: у сетки — перед разделом, у списка — под заголовком; < 0 — нет
    };
    struct Chip {
        std::wstring title;
        RectF rect;         // px, координаты содержимого панели
        int category = -1;  // плашка-категория «Приложений» (appcategories::names); −1 — программа документов «Файлов»
    };

    // ── строка поиска (Spotlight.cpp) ──
    void setQuery(std::wstring q);
    void edited(TextEdit::Result r); // поле поиска изменилось (или сдвинулся курсор)
    void rebuild();
    void applyResultChip();              // results_ — по выбранной плашке-источнику (chip_), места строк, прокрутка
    std::wstring sourceOf(const SearchItem& it); // плашка-источник результата: «Приложения», «Системные настройки», программа файла…
    float resultsTop() const;            // px от верха панели: первая строка результатов (под плашками)
    float resultsVisible() const;        // px: высота видимой части списка в раскрытой панели
    void ensureResultVisible(int index);
    void drawChips(ID2D1DeviceContext* d2d, const RectF& r, float reveal);
    bool wanted(const SearchItem& it) const; // результат этого вида включён в настройках Spotlight
    void launch(int index);
    friend struct SpotlightTestPeer;
    friend struct CommandTestPeer;
    struct Suggestion {
        spot::Plan plan;
        std::wstring text;
        bool disabled=false;
        int percent=-1;
        bool confirm=false;
        spot::Snapshot snapshot;
    };
    struct LocalResult {
        enum Kind {Query,Loaded,Saved,Tagged,Inspected} kind=Query;
        spot::Found found;
        std::vector<spot::Recipe> recipes;
        std::wstring path;
        unsigned tags=0;
        bool success=false;
        uint64_t token=0;
    };
    std::wstring storage_;
    std::vector<spot::Recipe> recipes_;
    std::vector<SearchItem> mathHistory_;
    std::unordered_map<std::wstring,Suggestion> offers_;
    std::function<void(std::vector<MenuItem>)> tagMenu_;
    ResultJobs<LocalResult> localQueries_,stateJobs_;
    spot::QueryContext fixture_;
    std::shared_ptr<std::atomic<bool>> cancel_;
    uint64_t token_=0,menuToken_=0;
    bool loading_=false,saving_=false,protectedStorage_=false;
    std::wstring confirm_,pressedResult_;
    bool confirmButton_=false,previewPressed_=false,historyKey_=false;
    int dragLevel_=-1;
    void onCaptureLost() override;
    RectF levelTrack(const RectF& panel,int index) const;
    bool changeLevel(UINT msg,POINT p);
    bool dragLabels(const SearchItem& item,std::wstring& title,std::wstring& subtitle) const;
    RectF previewButton(const RectF& panel,int row) const;
    bool previewAt(POINT p,int row) const;
    void abortLocal();
    void commitRecipe(const spot::Plan& action);
    bool localQuery();
    void addSuggestion(std::wstring title,std::wstring subtitle,std::string symbol,Suggestion value);
    void command(spot::Plan action);
    void accept(const std::wstring& key,bool explicitConfirmation);
    void refreshQuery();
    void addFileTools(std::vector<MenuItem>& items,const SearchItem& item);
    void preview(const SearchItem& item);
    void tagItems(const std::wstring& path,unsigned mask);
    void requestTags(const std::wstring& path,int index);
    void trackMath(const SearchItem& item);
    RectF confirmButton(const RectF& panel,int row) const;
    float drawTools(ID2D1DeviceContext* d,const RectF& panel,size_t row,float cy,float right,float a);
    static std::pair<RECT,float> fitPanel(const MonitorInfo& monitor,float scale,float width,float height,float top);

    std::function<void(const std::wstring&)> locationHandler_;
    std::wstring contextPressed_;
    static std::wstring locationOf(const SearchItem& item);
    const SearchItem* contextItem(int index) const;
    void showItemMenu(int index, std::optional<POINT> anchor = {});
    void revealItem(SearchItem item);
    void reveal(int index); // показать в Проводнике (⌘↩)
    void open(const SearchItem& it); // открыть программу, файл, действие, раздел настроек
    bool keyDown(WPARAM vk, int mods); // клавиши (mods — TextEdit::kShift | kCtrl)
    RectF panelRect(float appear) const; // строка или панель (px, координаты содержимого)
    float targetHeightPt() const;
    float t_resultsContent() const;      // pt: высота всего списка результатов
    int rowAt(POINT p) const;
    // Значок элемента для рамки sizePt: программа — плиткой Apple (её видимый сквиркл — ровно sizePt; *box — во сколько
    // раз больше рамки рисовать саму плитку), остальное — картинкой как есть (*box = 1)
    ID2D1Bitmap* iconFor(const SearchItem& it, float sizePt, bool* framed = nullptr, float* box = nullptr);
    ID2D1Bitmap* bitmapFor(const std::wstring& src, int px, bool* framed = nullptr, int tile = -1);
    void drawField(ID2D1DeviceContext* d2d, const RectF& r, float a); // значок, поле ввода, подсказка
    void drawBody(ID2D1DeviceContext* d2d, float layout, float a);   // всё содержимое; layout — доля появления для мест
    // Строка текста по базовой линии (возвращает ширину); raw — имена файлов и набранное, без перевода (core/Lang.h);
    // trackingPt — свой трекинг вместо таблицы (поле Spotlight)
    static constexpr float kDefaultTracking = -1e9f;
    float textAt(ID2D1DeviceContext* d2d, const std::wstring& s, float sizePt, DWRITE_FONT_WEIGHT w, float x, float baseline, float maxW,
                 D2D1_COLOR_F c, TextAlign align = TextAlign::Leading, bool raw = false, float trackingPt = kDefaultTracking);
    // [M] Текст, символы и линии на стекле: в тёмном оформлении у Mac они «светятся» — серый прибавляется к стеклу
    // (plus-lighter), и над тёплым стеклом текст тёплый. ink() — цвет и способ для роли палитры (label, вторичный…)
    struct Ink {
        D2D1_COLOR_F color{};
        bool add = false; // прибавить к стеклу
    };
    Ink ink(Color c, float a) const;
    Ink inkGray(float gray, Color fallback, float a) const; // своя доля серого (плашки), в светлом — fallback
    // Прибавка «светящегося» — прямо в цветах монитора (поверхность поверх пересчитанного стекла), остальное — в слой
    // содержимого, который ляжет сверху через пересчёт (GlassPopup::vibrantDisplay). Обрезка у D2D — своя у каждой цели:
    // при смене цели снимается с прежней и ставится на новую (pushClip / popClip)
    void blend(ID2D1DeviceContext* d2d, bool add) const {
        if (ID2D1Bitmap1* t = addTarget(); t && add != addOn_) {
            for (size_t i = 0; i < clipStack_.size(); ++i) d2d->PopAxisAlignedClip();
            d2d->SetTarget(add ? static_cast<ID2D1Image*>(t) : contentTarget());
            D2D1_MATRIX_3X2_F now;
            d2d->GetTransform(&now);
            for (const ClipRect& c : clipStack_) {
                d2d->SetTransform(c.transform);
                d2d->PushAxisAlignedClip(c.rect, D2D1_ANTIALIAS_MODE_ALIASED);
            }
            d2d->SetTransform(now);
            addOn_ = add;
        }
        d2d->SetPrimitiveBlend(add ? D2D1_PRIMITIVE_BLEND_ADD : D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    }
    void pushClip(ID2D1DeviceContext* d2d, const D2D1_RECT_F& r) const {
        ClipRect c{r, {}};
        d2d->GetTransform(&c.transform);
        clipStack_.push_back(c);
        d2d->PushAxisAlignedClip(r, D2D1_ANTIALIAS_MODE_ALIASED);
    }
    void popClip(ID2D1DeviceContext* d2d) const {
        d2d->PopAxisAlignedClip();
        if (!clipStack_.empty()) clipStack_.pop_back();
    }
    struct ClipRect {
        D2D1_RECT_F rect;
        D2D1_MATRIX_3X2_F transform;
    };
    mutable std::vector<ClipRect> clipStack_;
    mutable bool addOn_ = false; // сейчас рисуем в поверхность (прибавкой)
    float textAt(ID2D1DeviceContext* d2d, const std::wstring& s, float sizePt, DWRITE_FONT_WEIGHT w, float x, float baseline, float maxW,
                 Ink k, TextAlign align = TextAlign::Leading, bool raw = false, float trackingPt = kDefaultTracking) {
        blend(d2d, k.add);
        const float width = textAt(d2d, s, sizePt, w, x, baseline, maxW, k.color, align, raw, trackingPt);
        blend(d2d, false);
        return width;
    }
    // То же, но середина заглавных букв — на высоте centerY
    float textMid(ID2D1DeviceContext* d2d, const std::wstring& s, float sizePt, DWRITE_FONT_WEIGHT w, float x, float centerY, float maxW,
                  D2D1_COLOR_F c, TextAlign align = TextAlign::Leading, bool raw = false);
    float textMid(ID2D1DeviceContext* d2d, const std::wstring& s, float sizePt, DWRITE_FONT_WEIGHT w, float x, float centerY, float maxW,
                  Ink k, TextAlign align = TextAlign::Leading, bool raw = false) {
        blend(d2d, k.add);
        const float width = textMid(d2d, s, sizePt, w, x, centerY, maxW, k.color, align, raw);
        blend(d2d, false);
        return width;
    }

    // ── кнопки режимов ──
    float buttonsTarget() const;
    bool resultsHeld() const;     // набрали при кнопках — результаты ждут, пока те уйдут в строку
    void updateButtons();            // кнопкам — выплыть или уйти в строку (по buttonsTarget)
    void emerge();                   // строка укорачивается, круги выходят из-под её края
    void retract(const SpringParams& circles, Liquid to); // круги — обратно в строку (или в панель режима)
    void pointerActivity(bool test); // мышь сдвинулась: через buttonsDelay кнопки выплывают
    void typed();                    // напечатали: кнопки уходят в строку, пока снова не поведут мышью
    void scheduleBack();             // через buttonsBackDelay кнопки уйдут в строку (если мышь не двинется)
    void holdHover(); // содержимое сменилось: пока курсор стоит, где стоял, наведение ничего не выбирает
    RectF buttonRect(int i) const;   // кнопка на месте (px, координаты содержимого)
    float groupLeft() const;         // где начинаются кнопки на месте: правый край строки, уступившей им место
    // Круги кнопок сейчас: на месте, «каплей» на пути из строки или стоят, пока их накрывает панель режима
    int liquidCircles(GlassShape::Blob out[4], float appear, float* glyph = nullptr) const; // glyph — видимость значков
    int buttonAt(POINT p) const;
    bool inButtonGroup(POINT p) const; // над кнопками или между ними (имя режима в поле не сбрасывается)
    static std::wstring modeTitle(Mode m);
    void drawModeGlyph(ID2D1DeviceContext* d2d, Mode m, D2D1_POINT_2F c, float em, Ink k);
    float panelWidthPt() const;      // ширина панели в покое (строка, результаты, режим), pt
    float browseHeightPt() const;    // высота панели режима, pt

    // ── панели режимов (SpotlightBrowse.cpp) ──
    void setMode(Mode m);
    void startRecent();                    // недавнее — в фоновом потоке
    void rebuildBrowse(bool keepScroll = false); // элементы режима по фильтру и плашке
    void layoutBrowse();                   // места элементов и разделов
    bool gridLayout() const;               // сетка значков (иначе — список строк)
    int gridColumnsNow() const;            // колонок в сетке режима («Приложения» — 7, «Файлы» — 5)
    float browseTop(const RectF& panel) const;  // верх прокручиваемой области (под строкой и плашками), px
    void drawBrowse(ID2D1DeviceContext* d2d, const RectF& r, float a);
    void drawBrowseRest(ID2D1DeviceContext* d2d, const RectF& r, float reveal, float top, float dy, bool grid); // разделы и элементы
    void drawCell(ID2D1DeviceContext* d2d, const Cell& c, int index, float dx, float dy, float a);
    void drawMessage(ID2D1DeviceContext* d2d, const RectF& r, float top, float a); // пусто / журнал выключен
    int cellAt(POINT p) const;
    int chipAt(POINT p) const;
    bool onMenuButton(POINT p) const;
    bool onCopyButton(POINT p, int cell) const;
    bool onEnableButton(POINT p) const;
    RectF enableButtonRect() const;
    void moveSelection(int dx, int dy);
    void ensureVisible(int index);
    void openCell(int index);
    void revealCell(int index);
    void showModeMenu();
    void computeChips();                   // плашки «Файлов»: программы недавних документов, во всю ширину строки
    void computeCategoryChips(const std::vector<SearchItem>& apps); // плашки «Приложений»: категории программ [M]
    float tokenWidth() const;              // метка категории в поле «Приложений» (0 — нет): ширина вместе с отступом за ней
    std::wstring appForFile(const std::wstring& path); // программа по умолчанию для файла (по расширению, с запоминанием)
    void setListView(bool list);
    bool browseMouse(UINT msg, POINT p);   // мышь в панели режима; true — обработано
    std::wstring clipSubtitle(const ClipItem& c) const;
    void takeClips(std::vector<ClipItem> items, ClipboardHistory::Status status); // журнал прочитан — в панель
    // «Добавить быстрые клавиши» справа в строке «Действий»: ширина плашки, её место (координаты содержимого), правка
    float quickWidth(int cell) const;
    RectF quickRect(int cell) const;
    void beginQuickEdit(int cell);
    void endQuickEdit(bool save);

    SearchService* search_ = nullptr;
    IconLoader* icons_ = nullptr;
    ClipboardHistory* clipboard_ = nullptr;
    HWND notify_ = nullptr;
    std::wstring query_;
    TextEdit edit_;               // поле поиска (курсор, выделение); query_ — то, что уже ищется
    bool selectingText_ = false;  // протягивают выделение в поле
    std::vector<SearchItem> quick_, files_, results_;
    std::vector<SearchItem> allResults_; // все результаты; results_ — они же по выбранной плашке-источнику
    uint64_t fileGen_ = 0;
    int sel_ = 0;
    Spring height_{0}, width_{0}; // pt
    CaretBlink blink_;            // мигание курсора ввода (будильник окна, без кадров в простое)
    static constexpr UINT_PTR kCaretTimer = 1,kPowerStatusTimer=4;
    float maxW_ = 0, maxH_ = 0;   // pt — размер окна под самую большую панель
    std::unordered_map<std::wstring, Icon> iconCache_;
    uint64_t iconClock_ = 0;
    void trimIcons(size_t limit, size_t bytes);
    // Чем показать результат (описание значка → путь картинки и вид плитки) — iconFor
    struct IconSrc {
        std::wstring src;
        int tile = -1;
    };
    std::unordered_map<std::wstring, IconSrc> iconSrc_;
    // Разметка строк текста (textAt): DirectWrite-разметка, смещение базовой линии от её верха и ширина
    struct TextLine {
        ComPtr<IDWriteTextLayout> layout;
        float baseline = 0, width = 0;
    };
    std::unordered_map<std::wstring, TextLine> textCache_;

    // Кнопки режимов [M] видео с Mac пользователя: повели мышью — строка укорачивается, из-под её края «каплей» выходят
    // четыре круга и по одному отрываются друг от друга; напечатали — уходят обратно. barShrink_ — строка уступила им
    // место (0 — во всю ширину, 1 — короче на четыре кнопки), circle_[i] — круг вышел (0 — у края строки, 1 — на месте)
    Liquid liquid_ = Liquid::In;  // Out — выходят или вышли; In — уходят или ушли в строку; Absorb — уходят в панель режима
    Spring barShrink_{0}, circle_[4];
    bool circleStarted_[4]{};     // круг тронулся (круги трогаются через buttonsCircles после строки)
    double emergeT_ = 1e9;        // с, с начала выхода кнопок (перемычки и значки — по нему)
    Spring openWidth_{0};         // появление: строка шире на эту долю и сужается к своей ширине
    bool resultsWait_ = false;    // результаты есть, но панель ещё не раскрыта (ждут кнопок)
    bool pointer_ = false;        // мышью водили после того, как печатали (или открыли Spotlight) — кнопки нужны
    bool buttonsTimer_ = false;   // повели мышью: кнопки тронутся через buttonsDelay
    bool backTimer_ = false;      // напечатали (или открыли с кнопками): кнопки уйдут через buttonsBackDelay
    bool collapseClose_ = false;  // закрыли из режима (Esc): панель сворачивается к строке и гаснет [M]
    static constexpr UINT_PTR kButtonsTimer = 2, kBackTimer = 3;
    POINT stillCursor_{LONG_MIN, LONG_MIN}; // где стоял курсор, когда сменилось содержимое (экран)
    int hoverButton_ = -1, pressButton_ = -1;
    int labelButton_ = -1;        // чьё имя в пустом поле: последняя кнопка под курсором, пока он над кнопками

    // Режим и его панель
    Mode mode_ = Mode::Search;
    std::wstring filter_;         // набранное в поле режима — фильтр
    bool appsList_ = false, filesList_ = false; // вид «Программ» и «Файлов»: список вместо значков (меню «···»)
    std::vector<Cell> cells_;
    std::vector<Section> sections_;
    std::vector<Chip> chips_;
    int chip_ = -1;               // выбранная плашка-фильтр (−1 — все)
    int category_ = -1;           // «Приложения»: выбранная категория — метка в поле, в сетке только её программы [M]
    int bsel_ = -1;               // выбранный элемент
    bool pressMenu_ = false, hoverMenu_ = false, pressEnable_ = false;
    int pressCell_ = -1, copyHover_ = -1, copyPressed_ = -1;
    std::wstring copiedId_, pendingCopy_, copyFailed_; // ID сохраняется при фильтрации списка
    bool hideAfterCopy_ = false;
    void discardClips();
    void copyClip(int index, bool closeWhenReady);
    float contentH_ = 0;          // высота содержимого прокручиваемой области, px
    SmoothScroll scroll_;
    ResultJobs<SpotlightRecent> recentJobs_{SerialJobs::Apartment::STA};
    std::unique_ptr<SpotlightRecent> recent_;
    uint64_t recentGen_ = 0;
    ULONGLONG recentAt_ = 0;      // когда недавнее собирали (не чаще раза в 15 с — Spotlight открывают часто)
    std::vector<ClipItem> clips_;
    ClipboardHistory::Status clipStatus_ = ClipboardHistory::Status::Unknown;
    int clipGen_ = 0;             // сколько раз журнал ответил с открытия Spotlight
    bool clipTest_ = false;       // самопроверка подставила свои записи — ответ настоящего журнала не принимается
    std::unordered_map<std::wstring, ComPtr<ID2D1Bitmap>> clipThumbs_; // превью картинок журнала по id записи
    std::vector<SearchItem> modeFiles_;   // найденные файлы в режиме «Файлы» (поиск по набранному)
    uint64_t modeFileGen_ = 0;
    bool modeFilesDone_ = false;          // поиск по набранному ответил (пусто — «Ничего не найдено»)
    std::unordered_map<std::wstring, int> actionStates_; // переключатели — на момент входа в «Действия»
    std::unordered_map<std::wstring, std::wstring> extApps_; // расширение → программа по умолчанию
    std::unordered_map<std::wstring, std::wstring> quickKeys_; // действие → быстрые клавиши (нижний регистр)
    int quickEditCell_ = -1;      // строка «Действий», чьи быстрые клавиши сейчас набирают
    int quickHover_ = -1;         // плашка под курсором
    TextEdit quickEdit_;          // поле быстрых клавиш
    ComPtr<IDWriteTextFormat> label2_; // подписи файлов: в две строки, по центру
    float label2Size_ = 0;
};

} // namespace tahoe
