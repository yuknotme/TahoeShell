#pragma once
#include "finder/FinderTheme.h"
#include "finder/FileTask.h"
#include "finder/FinderDrop.h"
#include "finder/BrowserLayout.h"
#include "finder/FolderModel.h"
#include "finder/Places.h"
#include "finder/RowTextPool.h"
#include "finder/ThumbService.h"
#include "platform/StaThread.h"
#include "ui/AppWindow.h"

#include <map>
#include <set>

namespace tahoe::finder {

// Что окну Finder даёт приложение (finder/FinderApp): числа, значки, поток оболочки
class FinderWindow;
struct FileSelection {
    DWORD sequence=0;
    bool cut=false;
    std::vector<files::Source> items;
};
struct FinderEnv {
    const FinderTheme* theme = nullptr;
    ThumbService* thumbs = nullptr;
    StaThread* shell = nullptr;   // открыть файл, разобрать ярлык — вызовы оболочки ждут другие процессы, не поток окон
    bool test = false;            // самопроверка и снимки: свои классы окна, файлы не открываются (только отмечаются)
    // Классы окна и тени, AUMID экземпляра (finder/FinderLink.h → Names; --instance — свои); пусто — Finder пользователя
    const wchar_t* windowClass = nullptr;
    const wchar_t* shadowClass = nullptr;
    const wchar_t* appId = nullptr;
    std::wstring sandbox;
    std::vector<Place> sandboxPlaces;
    std::wstring storage;
    std::function<bool(const std::vector<std::wstring>&)> testBin;
    std::function<FinderWindow*(POINT,const std::wstring&)> destination;
    std::function<void(std::wstring)> newWindow;
    std::function<void(bool)> updated;
    std::shared_ptr<FileSelection> transfer=std::make_shared<FileSelection>();
    // Only test fixtures supply sandbox and sandboxPlaces.
};

// Окно Finder с независимыми вкладками и четырьмя представлениями. См. docs/v289.md.
class FinderWindow : public AppWindow {
    friend struct FinderTestPeer;
public:
    FinderWindow(const FinderEnv& fe, std::wstring statePath);
    ~FinderWindow() override;

    std::function<void()> onFolderChanged;       // окно перешло в другую папку — приложение запишет открытые окна
    std::function<void()> onFolderShown;         // папка перехода прочитана (защита от падений по кругу — FinderAppImpl.h)
    void navigate(const std::wstring& folder);   // в этом окне (с записью в историю)
    // Показать окно, когда папка прочитана (строки — с первого кадра, без пустого списка), но не позже finder.keepOldMs
    void showWhenReady();
    void goBack() override;
    void goForward() override;
    void goUp();
    void refresh();                              // перечитать папку (F5; изменения в ней — сами)
    void openSelection();                        // как двойной щелчок: папка — здесь, файл — его программой
    const std::wstring& folder() const { return folder_; }
    const std::wstring& title() const { return title_; }
    void reloadPlaces() { loadPlacesAsync(placesJobs_,placesInbox_.begin(hwnd_,WM_FINDER_PLACES)); }
    void setCallbacks(std::function<void(std::wstring)> window,std::function<void(bool)> update) {
        fe_.newWindow=std::move(window);fe_.updated=std::move(update);
    }
    bool busy() const {return work_.active() || nativeDrag_ || textFieldFocused();}
    void windowLimitReached();
    void metadataChanged(bool folder) {readFavorites();refreshSidebar();if(folder) refresh();}
    void themeChanged();                         // числа перечитаны: раскладка и тексты заново

    // Снимок и самопроверка
    bool settled() const;                        // папка прочитана, строки разложены, боковая панель и значки готовы
    // Папка этого перехода прочитана (защита от падений по кругу: окно «проработало» с папкой — FinderAppImpl.h)
    bool folderShown() const;
    size_t testRows() const { return view_ ? view_->order.size() : 0; }
    std::wstring testRowName(size_t i) const;    // имя (ключ) строки i
    std::wstring testRowDisplay(size_t i) const;
    std::wstring testRowColumn(size_t i, int column) const; // текст столбца: 1 — дата, 2 — размер, 3 — тип
    std::vector<std::wstring> testSelected() const; // выделенные — в порядке строк
    std::wstring testCursor() const { return cursor_; }
    RectF testRowRect(size_t i) const;           // pt окна (с прокруткой)
    RectF testHeaderRect(int column) const;      // шапка столбца, pt окна
    RectF testPlaceRect(size_t i) const;         // пункт боковой панели, pt окна
    size_t testPlaces() const { return places_.size(); }
    size_t testCachedRows() const { return rowCache_.size(); } // раскладки текста — только у видимых строк
    size_t testColumnLayouts() const { return texts_.columns(); } // раскладки подписей столбцов (дата, размер, тип)
    void testTrimColumns() { trimColumnLayouts(); }
    size_t testUsedColumnLayouts() const;           // сколько разных подписей столбцов держат строки
    // Пришёл значок строки row (её значок типа — как если бы его прислали снова): заново — только её полоса полотна
    void testIconArrived(size_t row);
    const Place* testPlace(size_t i) const { return i < places_.size() ? &places_[i] : nullptr; }
    SortKey testSortKey() const { return sortKey_; }
    bool testSortAscending() const { return sortAsc_; }
    const std::wstring& testLastOpened() const { return lastOpened_; }
    size_t testBackDepth() const { return back_.size(); }
    size_t testForwardDepth() const { return forward_.size(); }
    bool testWatching() const { return watcher_.watching(); }
    void testXButton(bool forward);              // боковая кнопка мыши (X1 — назад, X2 — вперёд)
    // Щелчок и клавиша с Ctrl / Shift «понарошку» (настоящую клавиатуру самопроверка не трогает)
    void testClickRow(size_t row, bool ctrl, bool shift, bool dbl = false);
    void testKeyMods(UINT msg, WPARAM wp, bool ctrl, bool shift);
    uint64_t testListings() const { return listings_; }
    std::string testDescribe() const;            // строка о папке и строках — в журнал

protected:
    const PrefsTheme& frameTheme() const override { return fe_.theme->frame; }
    const PrefsColors& frameColors() const override { return env_.cfg->isDark() ? fe_.theme->frame.dark : fe_.theme->frame.light; }
    void onCreated() override;
    void layoutContent() override;
    void frameScaleChanged(float old) override;
    void drawContent(ID2D1DeviceContext* d2d) override;
    void drawSidebarList(ID2D1DeviceContext* d2d) override;
    void drawToolbarContent(ID2D1DeviceContext* d2d, RectF nav) override;
    bool canGoBack() const override { return !back_.empty(); }
    bool canGoForward() const override { return !forward_.empty(); }
    void onQueryChanged() override;
    bool contentMessage(UINT msg, WPARAM wp, LPARAM lp, LRESULT& result) override;
    bool pressContent(UINT msg, float x, float y) override;
    void releaseContent(float x, float y) override;
    void cancelContentPress() override;
    bool keyFirst(UINT msg, WPARAM wp) override;
    bool keyContent(UINT msg, WPARAM wp) override;
    std::string describeContent() const override { return testDescribe(); }
    RectF scrollArea() const override { return view_ ? rowsClip() : RectF{}; }
    uint64_t scrolledVersion() const override;
    void drawScrolled(ID2D1DeviceContext* d2d, const RectF& doc, float dy) override { drawRows(d2d, columns(), doc, dy); }

private:
    // Столбцы списка: 0 — имя, 1 — дата, 2 — размер, 3 — тип. Края — px содержимого (x от края боковой панели)
    struct Columns {
        float left = 0, right = 0;      // строки
        float x[5]{};                   // границы столбцов: x[c]..x[c+1]
        bool shown[4]{true, true, true, true};
    };
    struct RowText {                    // готовые раскладки строки
        ComPtr<IDWriteTextLayout> full; // имя целиком
        float natural = 0;              // его ширина
        std::vector<std::pair<uint16_t, float>> clusters; // кластеры имени: длина в UTF-16 и ширина (обрезка без раскладок)
        ComPtr<IDWriteTextLayout> cut;  // имя, обрезанное посередине (не поместилось)
        std::wstring cutText;           // каким вышло обрезанное (ширина сменилась, а текст тот же — раскладка та же)
        float cutWidth = -1;            // ширина столбца, под которую обрезано
        bool useCut = false;            // сейчас не помещается — рисуется обрезанное
        ComPtr<IDWriteTextLayout> cols[4]; // дата, размер, тип (1…3)
        float colWidth[4]{};
        float colInk[4][2]{};           // где их текст по x от начала раскладки (полосы слоёв рисуют только то, что в них)
    };
    const FinderTheme& FT() const { return *fe_.theme; }
    const FinderColors& FC() const { return fe_.theme->colors(env_.cfg->isDark()); }
    void setFolder(const std::wstring& folder, std::wstring select);
    void requestView();
    void onListing(std::shared_ptr<Listing> list);
    void onView(std::shared_ptr<const View> v);
    void onPlaces(std::vector<Place> places);
    void updateTitle();
    Columns columns() const;
    float rowsTop() const;              // верх первой строки без прокрутки, px окна
    float rowStep() const { return pt(FT().listRowHeight); }
    int rowAt(float y) const;           // строка под точкой (px окна), −1 — нет
    int headerAt(float x, float y) const; // столбец шапки под точкой, −1 — нет
    int placeAt(float x, float y) const;
    RectF placeRect(size_t i) const;    // px окна (с прокруткой боковой панели)
    float placeY(size_t i) const;       // верх пункта в списке боковой панели, px от верха панели (без прокрутки)
    int indexOf(const std::wstring& key) const; // строка с этим именем (ключом), −1 — нет
    const Item* itemAt(int row) const;
    static std::wstring keyOf(const std::wstring& name);
    // Выделение (ключи — имена в нижнем регистре: после перечитывания папки строки другие, имена — те же)
    void selectOnly(int row);
    void selectRange(int from, int to);
    void moveCursor(int row, bool extend);
    void ensureVisible(int row);
    void typeSelect(wchar_t c);
    void openItem(const Item& it);
    void sortBy(SortKey key);
    void startWatching();
    RowText& rowText(uint32_t item, const Columns& cols);
    // Раскладки строк first…last (и нескольких дальше по направлению прокрутки) — заранее, всеми потоками (RowTextPool)
    void prepareRows(int first, int last, const Columns& cols);
    // Пришла картинка значка (ThumbService: свой значок файла или значок типа) — заново только нарисованные строки с ней
    void iconArrived(const std::wstring& key);
    // Подписи столбцов у потоков раскладок — только те, что держат строки rowCache_
    void trimColumnLayouts();
    std::unordered_set<IDWriteTextLayout*> usedColumnLayouts() const;
    // Технические пределы — не размеры на экране и не время (им место в config), а сколько держать и сколько потоков:
    // Не более двух на окно и шести на весь процесс. Короткие списки обрабатывает само окно.
    // раскладок строк — не больше видимых × kRowCacheScreens; подписей столбцов — не больше их строк × kColumnsPerRow
    // (три столбца, вдвое с запасом) + kColumnsSlack; готовых фигур плашек — kRowShapesMax (высоты выделения разные)
    static constexpr int kTextThreadsMax = 2, kTextThreadsSpare = 2, kAheadRowsMin = 4;
    static constexpr size_t kRowCacheScreens = 6, kColumnsPerRow = 6, kColumnsSlack = 64, kRowShapesMax = 64;
    void textWidths(const Columns& cols, float w[4]) const; // ширина текста имени и столбцов 1…3
    // Строки, пересекающие doc (y документа = y окна + прокрутка; x — от края колонки, как у слоя содержимого); y цели = y
    // документа + dy. Что целиком вне doc по x (столбцы, значки, полосы) — не рисуется: полосы слоёв узкие
    void drawRows(ID2D1DeviceContext* d2d, const Columns& cols, const RectF& doc, float dy);
    void drawHeader(ID2D1DeviceContext* d2d, const Columns& cols);
    RectF rowsClip() const;             // где видны строки, px окна (x — от левого края окна)
    // Плашка строки (полоса, выделение) — готовая фигура с «непрерывными» углами (ID2D1GeometryRealization): строить и
    // разбивать её на треугольники в каждом кадре — дорого
    void fillRowShape(ID2D1DeviceContext* d2d, RectF r, Color c);
    std::wstring cutMiddle(const RowText& rt, const std::wstring& text, float width, float dots) const;
    IDWriteInlineObject* ellipsisFor(const Font& f);
    int iconPx() const { return (int)std::lround(pt(FT().listIcon)); }
    EnumOptions enumOptions() const;
    bool ctrlDown() const { return testMods_ >= 0 ? (testMods_ & 1) != 0 : !fe_.test && GetKeyState(VK_CONTROL) < 0; }
    bool shiftDown() const { return testMods_ >= 0 ? (testMods_ & 2) != 0 : !fe_.test && GetKeyState(VK_SHIFT) < 0; }

    static constexpr UINT_PTR kTimerSettle = 16, kTimerKeepOld = 17, kTimerShow = 18; // будильники наследника — с 16 (AppWindow)

    struct Tab {
        std::wstring folder,title,cursor,query,anchor;
        std::vector<std::wstring> back,forward;
        std::set<std::wstring> selected;
        ViewStyle mode=ViewStyle::List;
        float scroll=0;
        SortKey sort=SortKey::Name;
        bool ascending=true,hidden=false;
    };
    struct Neighbour {
        SerialJobs worker;
        ListingInbox files;
        ViewInbox sorted;
        std::shared_ptr<const View> view;
        std::wstring folder;
        float scroll=0;
        int wheel=0;
    };
    enum class Tool {Tab,Close,Add,Parent,Step,Actions,Mode,Clear,MoreTabs,Preview,Unpin,Work,Folder};
    struct Button {Tool type;RectF box;int index=-1;std::wstring path;};
    ViewStyle mode_=ViewStyle::List;
    std::vector<Tab> tabs_{Tab{}},closedTabs_;
    std::optional<Tab> restoring_;
    size_t activeTab_=0;
    std::vector<Button> buttons_;
    bool inspecting_=false,hidden_=false,address_=false,switching_=false;
    bool keyboardPreview_=false;
    int galleryWheel_=0;
    std::wstring filterBeforeAddress_,feedback_,textPath_,textPreview_;
    std::vector<std::wstring> visited_,favorites_;
    std::vector<Place> systemPlaces_;
    Neighbour before_,after_;
    SerialJobs textJobs_,editJobs_;
    Inbox<std::wstring> textInbox_;
    Inbox<std::pair<std::wstring,bool>> editInbox_;
    std::vector<MenuItem> testMenu_;
    static constexpr UINT_PTR kFeedback=19;
    static constexpr size_t maxTabs=24;
    BrowserLayout browserLayout() const;
    float offsetX() const {return pt(T().sidebarInset+T().sidebarWidth);}
    int currentRow() const;
    bool currentFolder() const;
    void setMode(ViewStyle mode);
    void showPreview(bool on);
    void remember(const std::wstring& path);
    void status(std::wstring message);
    void beginAddress();
    void endAddress(bool submit);
    void onSearchSubmit() override;
    void sendToExplorer(bool select,const std::wstring& path);
    bool runKey(UINT msg,WPARAM wp);
    bool browserMessage(UINT msg,WPARAM wp,LPARAM lp,LRESULT& result);
    bool browserPress(UINT msg,float x,float y);
    bool browserWheel(float x,float y,int delta);
    int browserRow(float x,float y) const;
    void setTab(size_t at);
    void newTab(std::wstring path={},bool restore=false);
    void closeTab(size_t at);
    void saveTab();
    void loadTab();
    void restoreTabSelection();
    void updateNeighbours();
    void loadNeighbour(Neighbour& n,std::wstring path,int side);
    void loadExcerpt(const Item* it);
    void readFavorites();
    void refreshSidebar();
    void toggleFavorite(const std::wstring& path);
    void applyTag(const Item& item,int index);
    void present(std::vector<MenuItem> items,float x,float y);
    void contextMenu(float x,float y,bool keyboard=false);
    void actionMenu(float x,float y);
    void drawBrowser(ID2D1DeviceContext* d);
    void drawNavigation(ID2D1DeviceContext* d,const BrowserLayout& layout);
    void drawGrid(ID2D1DeviceContext* d,const BrowserLayout& layout);
    void drawColumns(ID2D1DeviceContext* d,const BrowserLayout& layout);
    void drawGallery(ID2D1DeviceContext* d,const BrowserLayout& layout);
    void drawPreview(ID2D1DeviceContext* d,const Item& it,RectF box,RectF facts);
    void drawItemImage(ID2D1DeviceContext* d,const Item& it,RectF box,bool large=false);
    void label(ID2D1DeviceContext* d,const std::wstring& value,RectF box,float size,Color color,
               TextAlign align=TextAlign::Leading,bool strong=false,int lines=1,bool extension=false);
    void badges(ID2D1DeviceContext* d,unsigned tags,float x,float y,float radius);
    void drawPathBar(ID2D1DeviceContext* d,const BrowserLayout& l);
    float listTop() const;
    UINT menuFlags() const;
    UINT publishedFlags_=0;
    bool menuAction(UINT command);
    void selectionChanged();

    enum class FileAction { NewFolder, Rename, Trash, Copy, Cut, Paste, Duplicate, Zip, Inspect, Extract,
                            Undo, Path, Properties, Transfer };
    struct FilePanel final : SheetBody {
        enum class Type { Name, Ask, Progress, Zip, Error } type=Type::Ask;
        files::Request request;
        std::wstring note,validation;
        TextEdit name;
        RectF body,edit,up,rows,track,thumb;
        std::shared_ptr<const files::Catalog> catalog;
        std::wstring branch;
        std::vector<size_t> visible;
        int selected=-1,first=0,page=1,wheel=0;
        float step=0;
        files::Progress progress;
        float fraction=0;
        bool pause=false;
        size_t active=0;
    };
    using PanelPtr=std::shared_ptr<FilePanel>;
    PanelPtr panelOpening_;
    FilePanel* panel() const;
    void openPanel(const PanelPtr& p,std::wstring title,std::wstring message,std::vector<Sheet::Button> buttons,float w);
    void prompt(files::Request r);
    void fileError(const std::wstring& message);
    void showProgress(bool force=false);
    void tickProgress();
    void showCatalog(std::shared_ptr<const files::Catalog> book);
    void catalogRows(FilePanel& p,std::wstring dir);
    void catalogStep(FilePanel& p,int row);
    void catalogEnter(FilePanel& p);
    void catalogUp(FilePanel& p);
    void paintCatalog(ID2D1DeviceContext* d,const FilePanel& p,float alpha);
    void layoutSheetBody(SheetState& s,float width,float pad,float& y) override;
    void drawSheetBody(ID2D1DeviceContext* d,const SheetState& s,float alpha) override;
    bool sheetButtonEnabled(const SheetState& s,size_t index) const override;
    bool acceptSheetButton(SheetState& s,size_t index) override;
    bool textFieldFocused() const override;
    bool sheetTextAt(const SheetState& s,float x,float y) const override;
    void sheetBodyMouseDown(SheetState& s,float x,float y) override;
    void textDragContent(float x) override;
    bool filePanelKey(UINT msg,WPARAM key);
    bool fileMessage(UINT msg,WPARAM wp,LPARAM lp,LRESULT& result);
    bool fileKey(WPARAM key,bool ctrl,bool shift);
    bool fileAction(FileAction action);
    std::vector<files::Source> sources() const;
    files::Request job(files::Kind kind) const;
    void submit(files::Request task,bool startPaused=false);
    void finishTask();
    void applyFileSelection();
    void fileMenu(std::vector<MenuItem>& menu,bool selection);
    void cleanHistory();
    bool canWriteFolder() const;
    static constexpr UINT_PTR kFileClock=23;
    static constexpr UINT kWorkFinished=WM_APP+0x345;
    files::Task work_;
    ULONGLONG startedAt_=0;
    bool minimizedWork_=false;
    std::wstring pickFolder_,lastWorkMessage_;
    std::vector<std::wstring> pickNames_;
    std::vector<std::shared_ptr<const files::Receipt>> history_;
    ComPtr<IDataObject> testClipboard_;
    files::Receiver drops_;
    ComPtr<IDataObject> testOutgoing_;
    std::wstring dropHint_;
    struct Pull {
        int tab=-1,target=-1;
        float startX=0,startY=0;
        bool moved=false;
        uint64_t version=0;
        std::wstring key;
    } pull_;
    bool nativeDrag_=false;
    void registerDrops();
    std::wstring dropAt(POINT screen) const;
    void highlightDrop(std::wstring path);
    void beginPull(int tab,float x,float y);
    void contentDragMove(float x,float y) override;
    void contentDragEnd(float x,float y) override;
    void contentCaptureLost() override;
    int tabAt(float x,float y) const;
    void moveTab(int tab,int target);
    bool splitTab(int tab,POINT screen,bool forceNew);
    void tabMenu(int tab,float x,float y);
    std::wstring testPathText_;
    DWORD clearCut_=0;
    bool copySelection(bool cut,bool asPath);
    void pasteSelection();
    void clearMoved();

    FinderEnv fe_;
    std::wstring folder_, title_;
    std::vector<std::wstring> back_, forward_;
    uint64_t generation_ = 0;          // обход: ответ чужого поколения выбрасывается
    uint64_t viewSerial_ = 0;
    uint64_t listings_ = 0;            // сколько обходов принято (самопроверка: живое обновление)
    bool refreshing_ = false;          // перечитываем ту же папку (выделение и прокрутка остаются)
    std::shared_ptr<const Listing> listing_;
    std::shared_ptr<const View> view_;
    SortKey sortKey_ = SortKey::Name;
    bool sortAsc_ = true;
    std::set<std::wstring> selected_;  // ключи выделенных
    uint64_t rowsVersion_ = 1;         // строки сменились (выделение, тема): полотно слоя — заново (scrolledVersion)
    std::wstring anchor_, cursor_;     // ключи: откуда тянется Shift и где «курсор» клавиатуры
    std::wstring pendingSelect_;       // выделить, когда папка прочитается (вернулись назад — папку, из которой пришли)
    int pressRow_ = -1;                // нажатие по уже выделенной строке среди нескольких — выбрать её одну при отпускании
    int pressHeader_ = -1;
    std::wstring typeBuf_;
    double typeAt_ = -1e9;
    SerialJobs localJobs_, remoteJobs_, viewJobs_, placesJobs_;
    ListingInbox folderInbox_;
    ViewInbox viewInbox_;
    PlacesInbox placesInbox_;
    Inbox<std::wstring> linkInbox_;
    void readFolder();
    FolderWatcher watcher_;
    WPARAM watchToken_ = 0;
    bool changesWaiting_=false;
    std::vector<Place> places_;
    bool placesLoaded_ = false;        // пришли с именами дисков
    bool resortScroll_ = false;        // порядок сменился (шапка): показать выделенное, а не держать верхнюю строку
    int testMods_ = -1;
    bool showPending_ = false;                // самопроверка: Ctrl (1) и Shift (2) вместо настоящей клавиатуры
    std::wstring lastOpened_;          // самопроверка: что «открыли» бы
    // Раскладки текста видимых строк: ключ — номер в снимке папки; сбрасываются при новом снимке, ширине столбцов, масштабе
    std::map<uint32_t, RowText> rowCache_;
    const Listing* cacheList_ = nullptr;
    uint64_t cacheLang_ = 0;
    float cacheScale_ = 0;
    float dotsWidth_ = 0, dotsScale_ = 0;            // ширина «…» у шрифта строк
    std::map<IDWriteTextFormat*, ComPtr<IDWriteInlineObject>> ellipsis_;
    RowTextPool texts_;
    float lastDrawScroll_ = 0;          // прокрутка прошлого кадра: куда едет список (упреждение раскладок)
    int scrollDir_ = 1;
    // Шапка столбцов: раскладки подписей (ключ — текст, начертание, ширина, высота)
    struct HeaderText {
        std::wstring text;
        int weight = 0, align = 0;
        float w = 0, h = 0, scale = 0;
        ComPtr<IDWriteTextLayout> layout;
    };
    HeaderText header_[4];
    // Готовые фигуры плашек строк: ключ — ширина и высота (px)
    std::map<std::pair<float, float>, ComPtr<ID2D1GeometryRealization>> rowShapes_;
    float rowShapesScale_ = 0, rowShapesRadius_ = -1;
};

} // namespace tahoe::finder
