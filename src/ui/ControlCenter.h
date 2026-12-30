#pragma once
#include "platform/AudioService.h"
#include "platform/BrightnessService.h"
#include "platform/ConnectivityService.h"
#include "platform/DeviceLists.h"
#include "platform/IconLoader.h"
#include "platform/MediaService.h"
#include "ui/ControlPainter.h"
#include "ui/Controls.h"
#include "ui/GlassPopup.h"
#include "ui/Slider.h"

namespace tahoe {

// Пункт управления Tahoe: сетка 4 колонки, каждый модуль — отдельное стекло прямо над обоями.
// Клик по значку плитки — включить/выключить; по подписи (или заголовку слайдера, кнопке выхода звука) —
// подробная панель, которая «вырастает» из модуля: сети Wi-Fi, устройства Bluetooth, выход звука,
// настройки дисплея, «Фокус», электропитание, пользователи. Где у Windows нет аналога — ближайшее действие Windows.
// Режим правки (галерея «Изменить элементы управления»): кружки «−», пустые ячейки, модули переставляются мышью,
// элементы из галереи кладутся перетаскиванием или через «+».
class ControlCenter : public GlassPopup {
public:
    using Id = ControlId;
    struct Services {
        AudioService* audio = nullptr;
        BrightnessService* brightness = nullptr;
        ConnectivityService* net = nullptr;
        MediaService* media = nullptr;
        DeviceLists* devices = nullptr;
        IconLoader* icons = nullptr;
    };
    std::function<void()> onEditControls;
    // Набор модулей изменили в режиме правки — сохранить (user.json, у самопроверки — в памяти)
    std::function<void(std::vector<ModuleSlot>)> onModulesChanged;

    void setServices(const Services& s) { svc_ = s; }
    bool onIconReady(uint64_t id,const IconImage& image);
    void setControls(Controls* c) { controls_ = c; }
    // anchorCenterTop — середина верхнего края (под значком Пункта управления), экранные координаты
    bool navigateBack() override; // значок в строке меню из подробной панели возвращает к сетке, а не закрывает
    void open(POINT anchorCenterTop, const MonitorInfo& monitor, Backdrop* backdrop);
    void mediaChanged();       // обложка/трек
    void devicesChanged();     // пришли списки сетей/устройств
    void layoutChanged();      // набор модулей в настройках сменился — разложить заново
    void audioSessionsChanged(); // программа начала / перестала звучать, её громкость сменили — «Громкость программ»
    void statsChanged();         // новые показания «Системы» (плитка и панель)
    SIZE sizePt() const;
    ID2D1Bitmap* artwork() const { return artwork_.Get(); }
    // [M] Элемент в строке меню с подробной панелью (Звук, Wi-Fi, Дисплей…) — у macOS это отдельное меню под значком, а не
    // Пункт управления: панель открывается сразу готовой, без сетки и без перехода из плитки. anchorCenterTop — середина
    // верхнего края, под значком (экран); у края экрана окно сдвигается внутрь. Щелчок мимо или снова по значку — закрыть
    void openMenu(Id id, POINT anchorCenterTop, const MonitorInfo& monitor, Backdrop* backdrop);
    bool menuMode() const { return menu_; }
    Id menuId() const { return isOpen() && menu_ ? detail_ : Id::None; }

    // ── Режим правки ──
    void beginEdit();
    void endEdit();
    bool editing() const { return editing_; }
    // Есть ли элемент в Пункте управления
    bool contains(Id id) const;
    // Положить элемент в первое свободное место (галерея → «+» → «Добавить в Пункт управления»)
    bool addControl(Id id, ControlSize size);
    // Перетаскивание элемента из галереи: курсор (экран) над Пунктом управления — подсветка места; drop — положить.
    // true — элемент лёг (или лёг бы) в Пункт управления
    bool dragFromGallery(Id id, ControlSize size, POINT screen, bool drop);
    void cancelGalleryDrag();
    // Затемнение экрана в режиме правки (0..1 — доля чёрного): растёт вместе с пустыми ячейками
    float editDim() const;
    float testSlots() const { return (float)slotsT_.value(); } // пустые ячейки: 0 — их нет, 1 — видны полностью
    // [M] rec16: правая кнопка на модуле — меню «Размер (Мелкий / Средний / Крупный) · Скопировать в строку меню ·
    // Удалить». Меню строит App (оно общее со строкой меню); screen — где курсор
    std::function<void(Id, ControlSize, POINT screen)> onModuleMenu;
    // Сменить размер модуля: он растёт вправо и вниз от своего места, модули, которые он накрыл, съезжают вниз
    void setModuleSize(Id id, ControlSize size);
    void removeControl(Id id);   // убрать из Пункта управления (в режиме правки и без него)
    ControlSize sizeOf(Id id) const;

    // Самопроверка
    void testOpenDetail(Id id);
    void testDetailSlider(UINT msg, float t); // самопроверка: мышь на ползунке подробной панели в доле t его длины
    // Самопроверка ползунков: ход центра ручки плитки (pt содержимого) и высота полосы; где ручка нарисована (0…1)
    // и сколько в ней стекла (0…1); то же у подробной панели
    bool testSliderTrack(Id id, float& x0, float& x1, float& y) const;
    float testSliderShown(Id id) const;
    float testSliderGlass(Id id) const;
    float testDetailSliderShown() const;
    float testDetailSliderGlass() const { return (float)detailKnobGlass_.value(); }
    // «Громкость программ»: мышь на ползунке первой программы в доле t (false — программ со звуком нет); где её ручка
    bool testAppSlider(UINT msg, float t);
    float testAppSliderShown() const;
    int testAppCount() const;
    bool detailOpen() const { return detail_ != Id::None; }
    // Свой набор модулей вместо theme.controlCenter.modules (без записи в user.json); nullopt — как в настройках
    void testSetModules(std::optional<std::vector<ModuleSlot>> modules);
    void testSetModules(const std::vector<std::string>& ids);
    int testModuleCount() const { return (int)placeModules(nullptr).size(); }
    float testHoverGlow() const {
        double v = 0;
        for (const auto& m : modules_) v = std::max(v, m.hover.value());
        return (float)v;
    }
    // Центр модуля (pt от левого верхнего угла содержимого); false — такого нет
    bool testModuleCenter(Id id, float& xPt, float& yPt) const;
    bool testRemoveBadge(Id id); // нажать «−» у модуля
    bool testModuleCell(Id id, int& col, int& row, ControlSize* size = nullptr) const; // место модуля в сетке
    void testRightClick(Id id);  // правая кнопка на модуле (меню)
    bool testSlotVisible(int col, int row) const; // видна ли пустая ячейка (режим правки)

protected:
    void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) override;
    void drawContent(ID2D1DeviceContext* d2d, float appear) override;
    std::vector<RECT> hitRects() override;
    void onMouse(UINT msg, POINT local) override;
    bool tickContent(double dt) override;

private:
    enum class Kind { Tile, Circle, Square, Slider, Button };
    struct Module {
        Id id;
        Kind kind;
        ControlSize size = ControlSize::Small;
        int col = 0, row = 0, w = 1, h = 1; // место в сетке (ячейки)
        RectF rect;         // px, координаты содержимого (без анимации)
        Spring press{0};    // нажатие: модуль чуть «вдавливается»
        Spring on{0};       // включённость: белый круг/цвет значка появляются плавно
        Spring hover{0};    // наведение: стекло ровно светлеет, проявляется «›»
        Spring knobGlass{0}; // ползунок зажат: таблетка → стеклянный прямоугольник (плитка не «вдавливается»)
        SliderDrag drag;     // ручка ползунка — общая логика ui/Slider.h (за ручку — без прыжка, пока держат — под курсором)
        // Подскок значка на конце ползунка [M]: side — какой конец (−1 слева, +1 справа), phase 1 — рост, 2 — возврат
        Spring endScale{0};
        int endPhase = 0, endSide = 0;
        float lastV = -1;
        bool hoverGoal = false;    // куда идёт наведение (с задержкой hoverDelay)
        double hoverWait = 0;
        // Режим правки: модуль едет на новое место (смещение от rect, px) и исчезает при удалении
        Spring dx{0}, dy{0}, gone{0};
        // Смена размера: разница с прежним размером (px, тает к 0); содержимое прежнего размера растворяется, нового —
        // проявляется (morph 0 → 1), форма стекла перетекает
        Spring dw{0}, dh{0}, morph{1};
        ControlSize prevSize = ControlSize::Small;
        Kind prevKind = Kind::Circle;
        bool removing = false;
    };
    // Строка подробной панели
    struct Row {
        enum class Type { Header, Section, Item, Separator, Footer, Slider, AppSlider, Meter } type;
        std::wstring title;
        std::string symbol;
        bool on = false;           // выбрано/включено (синий круг, галочка, переключатель)
        bool toggle = false;       // у заголовка — переключатель справа
        bool accessoryLock = false;
        bool raw = false;          // название — имя сети или устройства: как есть, без перевода
        std::function<void()> action;
        std::wstring value;        // у заголовка — значение справа («75 %»)
        // Строка «Громкости программ»: программа (ключ AudioService::App), её громкость и «без звука»
        std::wstring appKey, appExe;
        float level = 0;           // у «Громкости программ» — громкость, у показания «Системы» — доля полосы (< 0 — нет)
        bool muted = false;
        bool hot = false;          // показание «Системы»: температура высокая — оранжевым
        float y = 0, h = 0;        // pt от верха панели
    };
    // Раскладка модулей: место в сетке (колонка, ряд, ширина, высота в ячейках)
    struct Placement {
        Id id;
        Kind kind;
        ControlSize size;
        int col, row, w, h;
    };

    void buildLayout();
    void resize();             // размер окна по сетке (режим правки добавляет пустые ряды)
    RectF animated(const RectF& r, float appear) const;
    float radiusOf(const Module& m) const;
    float radiusFor(Kind kind, ControlSize size, const RectF& r) const;
    int moduleAt(POINT p) const;
    void setHover(int idx, POINT p);
    GlassGlow glowFor(const Module& m) const;
    void activate(Module& m, POINT p);
    void setSlider(Module& m, POINT p, bool press); // нажатие или перетаскивание ползунка плитки
    void sliderSpan(const Module& m, float& x0, float& x1) const;
    float systemValue(Id id) const;           // громкость или яркость сейчас (0…1)
    void applySlider(Id id, float v);         // записать системе (в самопроверке — нет)
    void syncOn(bool snap);
    void decodeArtwork();
    void drawModules(ControlPainter& P, float a, float gridA);
    void drawEditChrome(ID2D1DeviceContext* d2d, float a);
    // С анимациями появления, нажатия и перестановки; lifted — модуль «в руке» (под курсором)
    RectF moduleRect(const Module& m, float a, bool lifted = false) const;
    std::vector<ModuleSlot> currentSlots() const;
    std::vector<Placement> placeModules(int* rows) const;
    std::vector<Placement> placeSlots(const std::vector<ModuleSlot>& slots, int* rows) const;
    // Нынешняя раскладка с явными местами (в режиме правки — рабочая, без него — как сейчас разложено)
    std::vector<ModuleSlot> explicitSlots() const;
    // [M] rec16: элемент кладут на (col, row) — модули, которые он накрыл, съезжают вниз в своих колонках цепочкой;
    // остальные стоят, дыры остаются. base — раскладка, где элемента нет или он ещё на старом месте
    std::vector<ModuleSlot> layoutWith(const std::vector<Placement>& base, Id id, ControlSize size, int col, int row) const;
    static Kind kindFor(Id id, ControlSize size);

    // Подробные панели
    void openDetail(Id id);
    void closeDetail();
    void buildRows();
    RectF detailRect() const;       // конечная форма подробной панели, px
    RectF detailShape(float t) const; // текущая форма (из модуля в панель)
    void drawDetail(ControlPainter& P, float a, float t);
    void detailMouse(UINT msg, POINT p);
    float detailHeightPt() const;
    // Предел высоты подробной панели: до низа рабочей области экрана (Пункт управления растёт под панель, как в macOS)
    float detailMaxPt() const;

    // Режим правки
    struct Cell {
        int col = -1, row = -1;
        bool valid = false;
    };
    int gridRows() const;             // рядов сетки сейчас (с пустыми в режиме правки)
    RectF cellRect(int col, int row, int w, int h) const;
    // Куда ляжет модуль w×h, если его левый верхний угол в точке (px содержимого): ближайшая ячейка сетки
    Cell dropCell(float x, float y, int w, int h) const;
    bool cellsFree(int col, int row, int w, int h, Id ignore) const;
    void commitLayout();              // набор модулей сменился — сообщить и разложить с анимацией
    void removeModule(int idx);
    int badgeAt(POINT p) const;
    RectF badgeRect(const Module& m) const;
    int moduleIndex(Id id) const;
    // Предпросмотр перетаскивания: элемент id размера size ляжет на target (соседи уже съехали); invalid — отменить
    void previewDrop(Id id, ControlSize size, Cell target);
    // Пустые ячейки: освободившиеся после удаления модуля появляются не сразу [M] rec16 (~1 с)
    struct SlotCell {
        double hold = 0;
        Spring a{1};
    };
    SlotCell* slotCell(int col, int row);
    const SlotCell* slotCell(int col, int row) const;
    void holdSlots(int col, int row, int w, int h);

    Services svc_;
    Controls* controls_ = nullptr;
    std::vector<Module> modules_;
    float width_ = 0, height_ = 0;
    POINT anchor_{};
    bool lightText_ = true;      // белый текст (над тёмным фоном)
    int pressed_ = -1;
    Id dragSlider_ = Id::None;
    bool dragging_ = false;
    ComPtr<ID2D1Bitmap> artwork_;
    uint64_t artworkSerial_ = 0;

    Id detail_ = Id::None, detailShown_ = Id::None; // открытая панель / та, что сейчас рисуется (в т.ч. при закрытии)
    RectF detailFrom_;
    bool menu_ = false; // открыт как меню элемента строки меню (openMenu): только панель, назад к сетке пути нет
    // Открыть: menu = None — Пункт управления, иначе меню этого элемента (openMenu)
    void openAt(POINT anchorCenterTop, const MonitorInfo& monitor, Backdrop* backdrop, Id menu);
    Spring detailT_{0};
    std::vector<Row> rows_;
    int rowPressed_ = -1;
    int hover_ = -1;                   // модуль под курсором
    int rowHover_ = -1;
    std::optional<std::vector<ModuleSlot>> testModules_;
    SliderDrag detailDrag_;            // ползунок подробной панели (общая логика ui/Slider.h)
    int detailDragRow_ = -1;           // какой из ползунков панели держат (общая громкость или программа)
    // Громкость программы, которую ещё не отдали системе: не чаще раза за кадр (мышь шлёт движения чаще, чем рисуем)
    std::wstring pendingAppKey_;
    float pendingAppV_ = -1;
    void flushAppVolume();
    // Значки программ «Громкости программ» (по ключу программы): картинка и её растр Direct2D
    friend struct SurfaceTestPeer;
    static constexpr size_t maxAppIcons=128;
    std::map<uint64_t,std::wstring> pendingIcons_;
    void onHide() override {pendingIcons_.clear();appIconBitmaps_.clear();}
    std::map<std::wstring, ComPtr<ID2D1Bitmap>> appIconBitmaps_;
    float appNameCol_ = 0;             // ширина колонки имён программ, pt (по самому длинному имени)
    float appTrackStartPt() const;     // где начинается ползунок программы, pt от поля панели
    ID2D1Bitmap* appIcon(const Row& r);
    void appRows(); // строки «Громкости программ» — заново (список программ сменился), без перестройки панели
    int detailSliderHover_ = -1;       // строка-ползунок под курсором в подробной панели (ручка показывается сразу)
    Spring detailKnobGlass_{0};        // зажатый ползунок подробной панели: таблетка → стекло
    Spring detailEndScale_{0};         // подскок значка на конце ползунка подробной панели
    int detailEndPhase_ = 0, detailEndSide_ = 0;
    float detailLastV_ = -1;
    // Подскок значка: вызывается при каждом новом значении ползунка (dragging — тянут ли сейчас)
    void endBounceOnValue(Spring& scale, int& phase, int& side, float& lastV, float v, bool dragging);
    bool endBounceTick(Spring& scale, int& phase, double dt);

    // Режим правки
    bool editing_ = false;
    std::optional<std::vector<ModuleSlot>> editSlots_; // рабочий набор модулей с местами (сохраняется после каждой правки)
    std::vector<Module> dying_;        // удалённые модули доигрывают исчезновение
    Spring editT_{0};                  // кружки «−»
    Spring slotsT_{0};                 // пустые ячейки и затемнение экрана
    double slotsWait_ = 0;
    int editRowsShown_ = 0;            // сколько рядов сетки уже показано (окно по ним: растёт с началом правки, а сжимается,
                                       // только когда пустые ячейки растаяли)
    float restHeight_ = 0;             // высота без пустых рядов, px
    float editButtonHidden() const;    // насколько спрятана «Изменить настройки»: 1 — совсем
    Id moveId_ = Id::None;             // модуль под нажатой кнопкой (пока не оторван — просто нажат)
    bool moveLifted_ = false;          // модуль «в руке»
    Id landing_ = Id::None;            // отпущенный модуль летит на место и уменьшается до обычного размера
    POINT moveStart_{}, moveCur_{};    // px содержимого
    POINT grab_{};                     // курсор относительно левого верхнего угла модуля
    Spring lift_{0};
    Cell dropTarget_;                  // куда ляжет модуль (из Пункта управления или из галереи)
    int dropW_ = 1, dropH_ = 1;
    ControlSize dropSize_ = ControlSize::Small;
    Spring dropT_{0};                  // «лунка» на месте, куда ляжет модуль
    Id galleryDrag_ = Id::None;        // элемент из галереи над Пунктом управления
    ControlSize galleryDragSize_ = ControlSize::Small;
    // Предпросмотр: раскладка, если отпустить сейчас (соседи уже съехали вниз); dragBase_ — раскладка до перетаскивания
    std::optional<std::vector<ModuleSlot>> previewSlots_;
    std::vector<Placement> dragBase_;
    Id previewHidden_ = Id::None;      // элемент из галереи в предпросмотре: место занято, рисует его «призрак» App
    std::vector<SlotCell> slotCells_;  // ряд × колонка
    bool animateLayout_ = false;       // следующая раскладка — с анимацией и вне режима правки (размер, удаление)
};

} // namespace tahoe
