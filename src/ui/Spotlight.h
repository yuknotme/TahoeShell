#pragma once
#include "design/Design.h"
#include "platform/ClipboardHistory.h"
#include "platform/IconLoader.h"
#include "platform/RecentItems.h"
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
};

// Spotlight Tahoe: стеклянная капсула поиска по центру экрана; с первой буквой раскрывается в панель
// результатов (приложения, действия, настройки, файлы, калькулятор — всё вместе, по релевантности).
// Курсор над строкой — справа из неё выплывают четыре круглые кнопки режимов (как у Mac): «Программы», «Файлы»,
// «Действия», «Буфер обмена» (Ctrl+1…4 — ⌘1…⌘4). Режим — панель 640 × 546 со своим полем-фильтром: сетка программ,
// недавние документы с превью и плашками-программами, действия разделами, журнал буфера обмена.
// Размеры и пружины — замеры по записи экрана WWDC25 и снимкам MacStories (theme.json → spotlight, motion.json → spotlight).
class Spotlight : public GlassPopup {
public:
    enum class Mode { Search, Apps, Files, Actions, Clipboard };

    Spotlight() {
        takesFocus = true;
        windowTitle = L"Spotlight";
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
    // Быстрые клавиши действий из настроек (theme.spotlight.quickKeys) — и в поиск
    void setQuickKeys(const std::vector<std::pair<std::wstring, std::wstring>>& keys);
    void filesReady(uint64_t generation);
    void recentReady(std::unique_ptr<SpotlightRecent> recent);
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
    float buttonsShown() const { return (float)buttons_.value(); }
    int hoveredButton() const { return hoverButton_; }
    int browseCount() const { return (int)cells_.size(); }
    int browseSelection() const { return bsel_; }
    std::wstring browseTitle(int i) const { return i >= 0 && i < (int)cells_.size() ? cells_[i].item.title : L""; }
    int browseSections() const { return (int)sections_.size(); }
    int chipCount() const { return (int)chips_.size(); }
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

private:
    struct Icon {
        uint64_t request = 0;
        ComPtr<ID2D1Bitmap> bitmap;
        bool framed = false; // превью файла (картинка без прозрачных углов) — с тонкой рамкой и тенью, как у Finder
    };
    // Элемент панели режима: программа, документ, действие или запись буфера обмена
    struct Cell {
        SearchItem item;
        int clip = -1;      // запись журнала буфера (индекс в clips_)
        std::wstring right; // справа серым: «Вкл.» / «Выкл.» у переключателей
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
    };

    // ── строка поиска (Spotlight.cpp) ──
    void setQuery(std::wstring q);
    void edited(TextEdit::Result r); // поле поиска изменилось (или сдвинулся курсор)
    void rebuild();
    bool wanted(const SearchItem& it) const; // результат этого вида включён в настройках Spotlight
    void launch(int index);
    void reveal(int index); // показать в Проводнике (⌘↩)
    void open(const SearchItem& it); // открыть программу, файл, действие, раздел настроек
    bool keyDown(WPARAM vk, int mods); // клавиши (mods — TextEdit::kShift | kCtrl)
    RectF panelRect(float appear) const; // строка или панель (px, координаты содержимого)
    float targetHeightPt() const;
    int rowAt(POINT p) const;
    ID2D1Bitmap* iconFor(const SearchItem& it, float sizePt, bool* framed = nullptr);
    ID2D1Bitmap* bitmapFor(const std::wstring& src, int px, bool* framed = nullptr);
    void drawField(ID2D1DeviceContext* d2d, const RectF& r, float a); // значок, поле ввода, подсказка
    // Строка текста по базовой линии (возвращает ширину); raw — имена файлов и набранное, без перевода (core/Lang.h)
    float textAt(ID2D1DeviceContext* d2d, const std::wstring& s, float sizePt, DWRITE_FONT_WEIGHT w, float x, float baseline, float maxW,
                 D2D1_COLOR_F c, TextAlign align = TextAlign::Leading, bool raw = false);
    // То же, но середина заглавных букв — на высоте centerY
    float textMid(ID2D1DeviceContext* d2d, const std::wstring& s, float sizePt, DWRITE_FONT_WEIGHT w, float x, float centerY, float maxW,
                  D2D1_COLOR_F c, TextAlign align = TextAlign::Leading, bool raw = false);

    // ── кнопки режимов ──
    float buttonsTarget() const;
    void setHoverBar(bool on);
    void holdHover(); // содержимое сменилось: пока курсор стоит, где стоял, наведение ничего не выбирает
    RectF buttonRect(int i, float appear, float* opacity = nullptr) const;
    int buttonAt(POINT p) const;
    static std::wstring modeTitle(Mode m);
    void drawModeGlyph(ID2D1DeviceContext* d2d, Mode m, D2D1_POINT_2F c, float em, D2D1_COLOR_F color);

    // ── панели режимов (SpotlightBrowse.cpp) ──
    void setMode(Mode m);
    void startRecent();                    // недавнее — в фоновом потоке
    void rebuildBrowse(bool keepScroll = false); // элементы режима по фильтру и плашке
    void layoutBrowse();                   // места элементов и разделов
    bool gridLayout() const;               // сетка значков (иначе — список строк)
    float browseTop(const RectF& panel) const;  // верх прокручиваемой области (под строкой и плашками), px
    void drawBrowse(ID2D1DeviceContext* d2d, const RectF& r, float a);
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
    uint64_t fileGen_ = 0;
    int sel_ = 0;
    Spring height_{0}, width_{0}; // pt
    CaretBlink blink_;            // мигание курсора ввода (будильник окна, без кадров в простое)
    static constexpr UINT_PTR kCaretTimer = 1;
    float maxW_ = 0, maxH_ = 0;   // pt — размер окна под самую большую панель
    std::unordered_map<std::wstring, Icon> iconCache_;

    // Кнопки режимов: доля «выплывания» из строки; курсор над строкой; кнопка под курсором и нажатая
    Spring buttons_{0};
    bool hoverBar_ = false;
    POINT stillCursor_{LONG_MIN, LONG_MIN}; // где стоял курсор, когда сменилось содержимое (экран)
    int hoverButton_ = -1, pressButton_ = -1;

    // Режим и его панель
    Mode mode_ = Mode::Search;
    std::wstring filter_;         // набранное в поле режима — фильтр
    bool appsList_ = false, filesList_ = false; // вид «Программ» и «Файлов»: список вместо значков (меню «···»)
    std::vector<Cell> cells_;
    std::vector<Section> sections_;
    std::vector<Chip> chips_;
    int chip_ = -1;               // выбранная плашка-фильтр (−1 — все)
    int bsel_ = -1;               // выбранный элемент
    bool pressMenu_ = false, hoverMenu_ = false, pressEnable_ = false;
    int pressCell_ = -1, copyHover_ = -1, copyPressed_ = -1;
    int copied_ = -1;             // только что скопированная запись: на кнопке — галочка
    float contentH_ = 0;          // высота содержимого прокручиваемой области, px
    SmoothScroll scroll_;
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
