#pragma once
#include "design/Design.h"
#include "core/Config.h"
#include "core/Spring.h"
#include "platform/AppBar.h"
#include "platform/IconLoader.h"
#include "platform/Monitors.h"
#include "platform/WindowTracker.h"
#include "render/Backdrop.h"
#include "render/ColorProfile.h"
#include "render/GlassRenderer.h"
#include "render/Surface.h"
#include "ui/DockStore.h"
#include "ui/DragGhost.h"
#include "ui/GenieEffect.h"
#include "ui/MenuModel.h"

#include <deque>
#include <map>

namespace tahoe {

class MenuController;

struct DockItem {
    PinnedEntry::Kind kind = PinnedEntry::Kind::App;
    bool pinned = false;
    PinnedEntry entry;                 // для закреплённых — как в dock.json; для запущенных — собрано из окна
    std::wstring runKey;               // ключ приложения (AppIdentity::key) для незакреплённых
    std::vector<HWND> windows;         // окна приложения в z-порядке (верхнее первое)
    // Свёрнутое окно (Kind::Window): снимок окна и значок его приложения в углу
    HWND window = nullptr;
    IconImage thumb;
    ComPtr<ID2D1Bitmap1> badge;
    float placeholderAspect = 0;       // кадра окна нет (свёрнуто мимо Dock): карточка с такой шириной к высоте
    // Кадр окна, с которым оно ушло в Dock (на GPU, как у «Джинна»): из него — обратный «Джинн», когда окно разворачивают
    // из Dock. crop — окно в пикселях кадра
    ComPtr<ID3D11Texture2D> genieFrame;
    RECT genieCrop{};
    RECT genieRect{}; // где окно стояло на экране, когда свернулось, — туда оно и развернётся
    ULONGLONG genieAt = 0; // когда свернули — лишние кадры (больше kGenieFramesKept) отдаём с самых старых
    double age = 0;                    // секунд с появления

    // Иконка
    uint64_t iconRequest = 0;
    IconImage image;
    bool appleIcon = false;            // значок Apple (выгрузка с Mac): холст сетки Apple, сквиркл — 824/1024
    ComPtr<ID2D1Bitmap1> tile;         // готовая плитка (подложка/маска + иконка), размер = увеличенная иконка
    ComPtr<ID2D1Bitmap1> switcherTile; // она же для переключателя программ (sRGB), сторона switcherTileN px
    float switcherTileN = 0;

    // Анимации
    Spring slot{0};                    // доля ширины слота 0..1 (появление/исчезновение)
    Spring dot{0};                     // индикатор запущенного
    Spring press{0};                   // затемнение при нажатии
    Spring restX{0};                   // центр слота вдоль Dock в «покое» (без увеличения), px — соседи разъезжаются плавно
    bool placed = false;
    bool recentSep = false;            // разделитель раздела недавних (не сохраняется)
    bool wasRunning = false;           // было запущено при прошлом разборе окон (закрылось — в недавние)
    bool dragging = false;             // иконку сейчас тащат
    bool landing = false;              // отпущенная над Dock иконка летит на своё место (рисует DragGhost)
    bool removing = false;

    enum class Bounce { None, Launch, Attention } bounce = Bounce::None;
    double bounceTime = 0;
    double bounceEnd = -1;             // момент приземления после запроса остановки (< 0 — не запрошено)

    // Раскладка текущего кадра (пиксели поверхности)
    RectF iconRect;                    // картинка иконки (с полями сетки)
    RectF visibleRect;                 // видимый сквиркл — для попадания, подписи, точки
    float slotLeft = 0, slotRight = 0; // слот вдоль Dock (u, см. Dock::toWindow)
    float centerU = 0, size = 0;       // середина видимого сквиркла вдоль Dock и его размер
    float farV = 0;                    // дальний от края экрана край сквиркла (v; с подскоком)
    bool hovered = false;

    bool running() const { return !windows.empty(); }
    bool divider() const { return kind == PinnedEntry::Kind::Separator && entry.divider; } // свой разделитель пользователя
    const std::wstring& name() const { return entry.name; }
};

// Dock: два окна (визуальное «прозрачное для мыши» + невидимое окно ввода по форме Dock).
class Dock {
public:
    struct Env {
        Device* dev = nullptr;
        Config* cfg = nullptr;
        GlassRenderer* glass = nullptr;
        IconLoader* icons = nullptr;
        WindowTracker* tracker = nullptr;
        Backdrop* backdrop = nullptr;   // захват монитора Dock (общий)
        MenuController* menus = nullptr; // стеклянные меню (контекстное меню иконки)
        // Стопка: папка, название, точка у иконки, порядок файлов (PinnedEntry::sort)
        std::function<void(const std::wstring& folder, const std::wstring& title, POINT anchor, const std::string& sort)> openStack;
        std::function<void(const std::vector<HWND>& windows)> showAllWindows; // «Показать все окна» (App Exposé)
        // Окна программы при наведении (theme.dock.windowPreviews): панель окон над значком (anchor — как у стопки), курсор над
        // значком, для которого она открыта (или ушёл с него), закрыть, открыта ли
        std::function<void(const std::vector<HWND>& windows, const std::wstring& name, const IconImage& icon, POINT anchor)> showPreviews;
        std::function<void(bool overIcon)> previewHover;
        std::function<void(const std::vector<HWND>& windows)> previewWarm; // курсор ждёт на значке — картинки окон готовить заранее
        std::function<void()> hidePreviews;
        std::function<bool()> previewsOpen;
        std::function<RECT()> previewRect; // где панель окон на экране (куда едет её стекло); закрыта — пусто
        std::function<void(const std::string& path, Json value)> setUser; // сохранить личную настройку (user.json)
        // Снимок окна, которое сворачивается (окно уже помечено свёрнутым, но его последний кадр ещё есть):
        // windowRect — полный прямоугольник до сворачивания, visible — видимая часть, part — какую её часть взять
        std::function<bool(HWND, const RECT& windowRect, const RECT& visible, const RECT& part, IconImage& out)> captureWindow;
        // Кадр на GPU, crop — часть окна part в пикселях кадра. Только refreshStandBy может передать свободную текстуру в out.
        std::function<bool(HWND, const RECT& windowRect, const RECT& visible, const RECT& part, ComPtr<ID3D11Texture2D>& out, RECT& crop)>
            captureFrame;
        std::function<uint64_t(HWND)> captureFrames; // сколько кадров захвата окна уже пришло (0 — захвата нет)
        // Окно нарисовало что-то после since (GetTickCount64): 1 — свежий кадр захвата, 2 — свежий, но сплошной цвет, 0 — ещё
        // нет, -1 — захвата нет и не будет (не узнать)
        std::function<int(HWND, ULONGLONG since)> freshContent;
        // Сетка kRevealGridCols×kRevealGridRows средних цветов части part окна в его последнем кадре (textureGrid)
        std::function<bool(HWND, const RECT& part, std::vector<uint8_t>& grid)> windowGrid;
        std::function<bool(HWND)> frameBlank; // последний кадр захвата окна — сплошной цвет
        std::function<void()> openSettings;                                 // «Настройки Dock…»
        std::function<void(HWND)> quitting; // программу этого окна завершают: окна исчезают сразу, без анимации закрытия
        HWND appWindow = nullptr;
        std::function<void()> requestFrame;
        std::function<void()> pinnedChanged; // список закреплённых сохранён (другие Dock перечитывают его — reloadPinned)
    };

    static constexpr int kRevealGridCols = 32, kRevealGridRows = 24;
    bool create(const Env& env, const MonitorInfo& monitor);
    // У какого края экрана Dock («Расположение Dock на экране»: внизу, слева, справа)
    DockEdge edge() const { return edge_; }
    void destroy();
    void applyConfig();
    void themeChanged(double seconds) { if (surface_.beginThemeFade(seconds)) invalidate(); }
    bool tickTheme(double dt) { return surface_.tickThemeFade(dt); }
    void liveChanged() { markDirty(); } // размер поменяли в памяти (ползунок настроек тянут) — перерисовать
    // Только после пересоздания фонов (App::checkMonitors): области на прежних фонах забываются
    void setMonitor(const MonitorInfo& monitor, Backdrop* backdrop);
    void reloadPinned(); // dock.json сменил другой Dock (на другом мониторе): закреплённые заново, миниатюры окон — как были
    // Окно — этого Dock: его миниатюра, картинка «Джинна» (в пути, наготове, в значке)
    bool ownsWindow(HWND hwnd) const;
    // Переезд на другой монитор (курсор задержался у его края): Dock выезжает там от края, как у Mac
    void moveTo(const MonitorInfo& monitor, Backdrop* backdrop);
    void setFullscreenHidden(bool hidden);
    // Рабочая область сменилась (Проводник применил резерв позже переезда Dock): Dock слева или справа — снова посередине
    // её высоты
    void workAreaChanged();
    // «Погружение» (theme.immersive): активное окно развёрнуто — Dock уступает ему экран: уезжает за край и выезжает,
    // если курсор упрётся в край экрана (как автоскрытие), а окно перестало быть развёрнутым — возвращается
    void setDodge(bool on);
    bool dodging() const { return dodge_; }
    // Край экрана у Dock для хука мыши (InputHooks::setDockEdges): пока Dock спрятан — полоса в 2 px вдоль него, иначе пусто
    RECT edgeZone() const;
    void edgeTouch(bool on); // хук: курсор упёрся в край у Dock (или ушёл)
    const MonitorInfo& monitor() const { return monitor_; }

    void onWindowsChanged();
    void onFlash(HWND hwnd);
    bool attention(HWND hwnd);
    void onForeground(HWND hwnd);
    // Куда встаёт значок новой запущенной незакреплённой программы: перед первым своим разделителем, иначе — в конец
    // раздела программ (с «Недавними» — в их раздел)
    int runningInsertIndex() const;
    // Программа в списке «Не показывать в Dock» (theme.dock.hiddenApps): ни значка, ни миниатюр окон
    bool hiddenFromDock(const AppIdentity& app) const;
    // Dock (и окно «Джинна» под ним) — снова наверху слоя «поверх всех», если его кто-то опустил под обычные окна
    // (platform/Launcher → keepTopmost). Перед «Джинном» и при смене активного окна; true — пришлось возвращать
    bool keepOnTop();
    bool onIconReady(uint64_t id, IconImage& image); // true — иконка Dock
    // Окно сворачивается или разворачивается (см. WindowTracker::onMinRect): миниатюра окна в Dock
    // и прямоугольник, куда Windows анимирует окно
    bool onMinRect(HWND hwnd, RECT& out);
    // Окно свёрнуто мимо Dock (до запуска оболочки, программой из скрытого состояния, пока Dock был спрятан): у Mac
    // каждое свёрнутое окно — миниатюра в Dock. Кадра нет — карточка окна со значком программы. true — добавлена
    bool adoptMinimized(HWND hwnd, const AppIdentity& app);
    // Окно вот-вот свернут (кнопка «Свернуть», Win+↓, наше «Скрыть»): его картинка — на его месте, анимация Windows
    // выключена, «Джинн» свой (GenieEffect::prepare). Не свернули за timeoutMs — всё как было. false — «Джинна» не будет
    // (выключен, окна уходят в значок программы, нет кадра окна) — анимирует Windows
    bool prepareMinimize(HWND window, DWORD timeoutMs);
    void extendMinimizePrepare(DWORD timeoutMs) { genie_.extendPrepared(timeoutMs); } // отпустили кнопку
    bool expireMinimizePrepare(); // true — ещё ждём сворачивания
    // Окно начало сворачиваться (WindowTracker::onMinimizeStart). true — без предупреждения: его картинка встала на место
    // уже после (кнопка, которую программа рисует сама)
    bool onMinimizeStart(HWND hwnd);
    // Активное окно (App, при каждой его смене): анимации Windows у него выключаются заранее, как бы его потом ни свернули
    // (GenieEffect::arm) — «призрака» нет ни у какой программы. nullptr — активного окна нет
    void armMinimize(HWND window);
    // «Скрыть» (⌘H у Mac) [M]: окна программы исчезают сразу, без анимации и без миниатюр в Dock; точка «запущено» у
    // значка остаётся. Вернуть — щелчок по значку, переход в программу (переключатель, Alt+Tab) — все её окна сразу.
    // Windows: окна свёрнуты (так их не потерять, даже если оболочка упадёт), анимация Windows у них на это время выключена
    void hideWindows(const std::vector<HWND>& windows);
    bool showHidden(const std::vector<HWND>& appWindows, HWND activate = nullptr); // true — были скрытые
    void showAllHidden();
    // Свой разделитель: после значка (index) или в конце закреплённых (−1) — меню Dock и значка
    void addDivider(int after);
    bool isHidden(HWND hwnd) const { return std::find(hidden_.begin(), hidden_.end(), hwnd) != hidden_.end(); }
    void armedMoved(); // окна сдвинулись или изменили размер: место активного окна — для «Джинна» после сворачивания
    void windowFramesArrived(); // пришли кадры захвата окон (App): картинку активного окна — обновить наготове
    void preparedMoved(); // окна сдвинулись: окно в ожидании «Джинна» развернули или сдвинули — ожидание отменить
    // Активное окно сейчас развернёт, вернёт размер или прилепит к краю Windows — анимации Windows у него включить на ms
    // (GenieEffect::suspendArm); повторный вызов задаёт новый срок
    void suspendArm(HWND window, DWORD ms);
    bool armSuspended() const { return genie_.armSuspended(); }
    HWND minimizeWaiting() const { return genie_.prepared(); } // чья картинка уже ждёт на месте окна (prepareMinimize)
    // «Джинн» занят другим окном: идёт или картинка другого окна ждёт на его месте
    bool genieBusy(HWND w) const { return genie_.active() || (genie_.prepared() && genie_.prepared() != w); }
    // Анимации Windows у окна уже выключены: активное окно (armMinimize) или его картинка ждёт на месте
    bool transitionsOff(HWND w) const { return w && (genie_.armed() == w || genie_.prepared() == w); }
    bool genieActive() const { return genie_.active(); }
    void releaseFrameCache();
    // Нажали у правого верхнего угла активного окна, не по кнопкам Windows (HTCLIENT): может быть кнопка «Свернуть»,
    // которую программа рисует сама. Картинка окна — под ним (GenieEffect::underlay), и её не перерисовывать до
    // сворачивания (Steam закрашивает окно чёрным, едва нажали его «Свернуть»). endUnderlay — не свернули (App, после
    // отпускания)
    void underlayPress(HWND window);
    void endUnderlay();
    void setLabNoUnderlay(bool on) { labNoUnderlay_ = on; } // --genie-lab: без подкладки (для сравнения)
    int64_t genieReverseRevealAt() const { return genie_.reverseRevealAt(); } // --genie-lab
    int64_t genieReverseHiddenAt() const { return genie_.reverseHiddenAt(); }
    // Проверка (--genie-lab): чем отвечать Windows на HSHELL_GETMINRECT неподготовленного окна — 0 его место, 1 пустой
    // прямоугольник в его середине, 2 ничем
    void setLabMinRect(int mode) { labMinRect_ = mode; }
    void setLabNoArm(bool on) { labNoArm_ = on; } // --genie-lab: анимации Windows активному окну не выключать
    // Свёрнутое окно разворачивают (щелчок по миниатюре, переключатель, значок программы): обратный «Джинн» из его
    // миниатюры, окно развернётся в конце. false — кадра окна нет (или «Джинн» занят): разворачивает Windows
    bool restoreWithGenie(HWND window);
    // Имя приложения так, как его показывает Dock (для Menu Bar); пусто — если в Dock его нет
    std::wstring appNameFor(const AppIdentity& app);
    // Переключатель программ (Alt+Tab): запущенные программы — окна и значок, как в Dock, но с видимым сквирклом
    // squirclePx; Finder — всегда (без окон — рабочий стол). Плитки — в sRGB: окно переключателя пересчитывает цвет само
    struct SwitcherApp {
        std::wstring name;
        std::vector<HWND> windows;
        ComPtr<ID2D1Bitmap1> tile;
        bool finder = false;
    };
    size_t switcherCount() const;
    std::vector<SwitcherApp> switcherApps(float squirclePx);
    bool testHasItem(const std::wstring& name) const {   // самопроверка: есть ли в Dock значок с таким именем
        for (const auto& it : items_)
            if (!it->removing && it->name() == name) return true;
        return false;
    }

    // Кадр
    bool tick(double dt);          // true — анимация продолжается
    bool needsRender() const { return dirty_; }
    void invalidate() { markDirty(); }

    // Отладка: снимок «как видит пользователь» и имитация курсора над Dock (доля ширины экрана)
    void requestSnapshot(std::wstring path, std::function<void()> done);
    void simulateHover(float fraction);

    // Самопроверка: события как от мыши, но без настоящего курсора
    struct TestInfo {
        int hoverIndex = -1;
        std::wstring hoverName, tooltip;
        float tooltipOpacity = 0, magnify = 0, hide = 0;
        std::wstring dragging;
        RectF platter;
        std::vector<std::wstring> names;
        std::vector<RectF> icons;
        std::vector<bool> pinned;      // значок закреплён (сохраняется в dock.json)
        std::vector<bool> attention;   // подпрыгивает «внимание» (программа просит его)
        int windowItems = 0;           // миниатюр свёрнутых окон
        float iconSize = 0;            // текущий размер иконки, pt
        bool genie = false;            // идёт анимация «Джинн»
        bool geniePrepared = false;    // …и у окна анимации Windows выключены заранее (без «призрака»)
        bool genieStandIn = false;     // …окно свернули без предупреждения: картинка встала на место уже после
        bool genieStandBy = false;     // …и была нарисована заранее
        int64_t standInFrom = 0, standInTo = 0; // QPC: когда Dock узнал о таком сворачивании и когда картинка встала
        int64_t watchShownAt = 0;               // QPC: когда её показал сторож (GenieEffect::onWatchedMinimize)
        bool genieUnderlay = false;             // картинка активного окна лежит под ним (GenieEffect::underlay)
        bool genieToIcon = false;               // последний «Джинн» сворачивания — в значок программы (minimizeIntoAppIcon)
        RECT reverseTo{};                       // куда шёл последний обратный «Джинн» (место окна на экране)
        bool landing = false;          // отпущенная иконка ещё летит на место
        int backdropRegion = -1;       // область стекла Dock в Backdrop монитора
        int springIndex = -1;          // значок, над которым держат файл («пружина»)
        bool springFired = false;      // …и он уже сработал
    };
    TestInfo testInfo();
    bool testNarrowAxis();
    // fractionX — доля длины плашки вдоль Dock; msg — WM_MOUSEMOVE / WM_MOUSELEAVE / WM_RBUTTONUP / WM_LBUTTONDOWN …
    void testMouse(UINT msg, float fractionX, float dyPt = 0); // dyPt — дальше от края экрана, чем центр плашки, на столько pt
    void testMousePx(UINT msg, int x, int y); // точка окна Dock как есть: курсор стоит на одном пикселе
    void testEdge(bool touching);                               // курсор у кромки экрана (автоскрытие)
    // Файл из Проводника над значком index (середина сквиркла; drop — отпустили) и уход с Dock — без настоящей мыши
    DWORD testFileOver(int index, bool drop = false);
    void testFileLeave() { externalDragLeave(); }
    // Файл file между значками index и index + 1 (место для закрепления); drop — отпустили
    DWORD testFileBetween(int index, const std::wstring& file, bool drop);
    // Значок с этим окном: программа (thumbnail = false) или миниатюра свёрнутого окна (true); −1 — нет
    int testItemWithWindow(HWND window, bool thumbnail);
    void testBeginReveal();                                     // спрятанный Dock начинает выезжать (как по курсору у края)
    bool testEdgeCatches();                                     // курсор у края посередине Dock — над окном ввода (его форма)
    void setTestMode(bool on) { testMode_ = on; }
    // Самопроверка раздела недавних: свой список вместо сохранённого (только в памяти)
    void testSetRecents(std::vector<PinnedEntry> r) {
        recents_ = std::move(r);
        syncRecents();
        markDirty();
    }
    void render(const std::wstring& fpsText);

    HWND visualWindow() const { return visual_; }
    HWND hitWindow() const { return hit_; }
    // Верх плашки на экране, пока Dock внизу и виден (меню не заходят на него — как visibleFrame у Mac); иначе −1
    LONG platterTop() const;
    // Плашка на экране, пока Dock виден (у любого края); спрятан — пусто
    RECT platterScreenRect() const;
    HMONITOR monitorHandle() const { return monitor_.handle; }
    // «Показать все окна»: свёрнутые окна в порядке их миниатюр и кадр, с которым окно свернулось (false — нет)
    std::vector<HWND> minimizedWindows() const;
    std::vector<HWND> appWindowsOf(HWND window) const; // все окна программы этого окна (пусто — не наша программа)
    bool minimizedPicture(HWND hwnd, ComPtr<ID3D11Texture2D>& tex, RECT& crop) const;

private:
    static LRESULT CALLBACK hitProc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK visualProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT onHitMessage(UINT msg, WPARAM wp, LPARAM lp);
    void checkHover(); // курсор действительно над Dock? Иначе — снять увеличение
    // Окна программы при наведении: курсор задержался на значке запущенной программы — панель её окон (WindowPreview)
    void updatePreview(bool menuOpen);
    void showPreviewFor(DockItem* item);
    void closePreview(); // нажали на Dock — панель закрыть и не открывать снова, пока курсор на том же значке
    bool previewShownFor(const DockItem* item) const;
    DockItem* previewCand_ = nullptr;     // значок под курсором, для которого ждём или показываем панель (только сравнение)
    DockItem* previewShown_ = nullptr;    // для какого значка панель открыта
    DockItem* previewSuppress_ = nullptr; // по нему нажали — до ухода курсора с него панели нет
    std::vector<HWND> previewWindows_;    // какие окна панель показывает (сменились — обновить её)
    // Курсор идёт к панели наискосок, над соседними значками [≈ подменю Mac]: панель не переключается, пока он приближается
    // к ней внутри треугольника от точки ухода со значка (aimsAt); замер — через aimHold переключается
    bool aimingAtPreview(POINT cursor);
    void recordTrail(POINT screen);       // след курсора над Dock (откуда он идёт)
    struct TrailPoint {
        ULONGLONG t;
        POINT p;
    };
    std::deque<TrailPoint> trail_;        // последние точки: всё моложе aimLookback и одна старше — вершина треугольника
    bool aimHolding_ = false;

    void createWindows();
    void positionWindows();
    void loadPinned();
    void savePinned();
    void requestIcon(DockItem& item);
    // Корзина полная/пустая — по уведомлениям оболочки (без опроса); состояние читается в фоне
    void watchTrash();
    void queryTrash();
    ULONG trashNotify_ = 0;
    int trashFull_ = -1;               // -1 — ещё не прочитано
    bool trashQuery_ = false, trashAgain_ = false;
    std::string iconAppearance_;       // стиль значков Apple и цвет папок, с которыми они загружены
    int appleIconsGen_ = -1;           // поколение выгрузки значков Apple (appleicons::generation)
    void buildTile(DockItem& item);
    ComPtr<ID2D1Bitmap1> makeTile(const DockItem& item, float N); // плитка N×N px в sRGB (без пересчёта в профиль монитора)
    static bool isFinder(const DockItem& it);
    // Список переходов программы (то, что панель задач Windows даёт правым щелчком) — в меню её значка
    void appendJumpList(const DockItem& item, std::vector<MenuItem>& menu);
    static constexpr int kJumpRecent = 10; // недавних документов в подменю
    std::wstring displayName(const DockItem& it) const; // имя для строки меню и переключателя (наши — на языке интерфейса)
    void rebuildAllTiles();
    void layout();
    void updateHitRegion();
    void markDirty();
    int itemAt(float x, float y) const;
    float pt(float v) const { return v * scale_; }
    float windowThicknessPt() const; // толщина окна Dock от края экрана: плашка, увеличение, подскок, подпись

    // Ориентация [M]: Dock внизу, слева или справа. Раскладка считается вдоль Dock (u — сверху вниз или слева
    // направо) и от края экрана внутрь (v) — одинаково для любого края; в координаты окна переводят эти функции
    DockEdge edge_ = DockEdge::Bottom;
    bool vertical() const { return edge_ != DockEdge::Bottom; }
    RectF toWindow(float u0, float u1, float v0, float v1) const;
    D2D1_POINT_2F toWindow(float u, float v) const;
    void fromWindow(float x, float y, float& u, float& v) const;
    float axisFrom_ = 0, axisTo_ = 0;  // где Dock может стоять вдоль края (px окна): ширина экрана или высота рабочей области
    // Все значки не влезают вдоль края — Dock целиком меньше, как у Mac (1 — как задано); размер значка в покое, pt
    float fit_ = 1;
    float iconPt() const { return env_.cfg->theme().dock.iconSize * fit_; }
    float platU0_ = 0, platU1_ = 0, platV0_ = 0, platV1_ = 0; // плашка в координатах Dock

    void clickItem(int index);
    class DropTarget;
    DWORD externalDragOver(POINTL screen, const std::vector<std::wstring>& files, bool drop);
    void externalDragLeave();
    // «Пружинящие» значки [M]: файл держат над значком — через springLoad.delay и мигание значок срабатывает (springAction)
    bool springable(const DockItem& it) const;
    void springAction(DockItem& it);
    bool springTick(double dt);                  // true — ждём или мигаем (нужны кадры)
    float springLit(const DockItem& it) const;   // 0 — значок в «погасшей» половине мигания, 1 — как обычно
    bool alive(const DockItem* it) const;        // такой значок ещё в Dock (не удалён, пока ждали)
    void registerDrop();
    void revokeDrop();
    bool removable(const DockItem& it) const;
    bool dragInside(POINT p) const;
    void startDrag(int index, POINT p);
    void updateDrag(POINT p);
    void endDrag(POINT p);
    void showContextMenu(int index, POINT screen);
    void showDockMenu(POINT screen);
    void finishResize();   // правый клик по разделителю или плашке: скрытие, увеличение, настройки
    int separatorAt(float x, float y) const;
    void buildWindowTile(DockItem& item);
    DockItem* findWindowItem(HWND hwnd);
    // Окна, скрытые «Скрыть» (свёрнуты без миниатюр) — общие у всех Dock: скрыли в одном, вернуть можно из любого
    const char* underlayWhy_ = nullptr; // подкладка под окном администратора: почему не легла (в журнал — при смене)
    static inline std::vector<HWND> hidden_;
    static inline std::vector<HWND> unhidden_; // только что вернулись из скрытых — анимации Windows у них ещё выключены
    void restoreHiddenAnimations();
    void buildDividerTile(DockItem& item); // картинка своего разделителя для перетаскивания
    RECT screenRectOf(const DockItem& it) const;
    void togglePin(int index);
    DockItem* findItemForApp(const AppIdentity& app);
    int separatorIndex() const;      // разделитель перед стопками и Корзиной
    int recentSepIndex() const;      // разделитель раздела недавних (−1 — его нет)
    int pinnedEnd() const;           // где кончаются закреплённые приложения
    // Раздел недавних [M]: показать или убрать по настройке, досоздать значки недавно закрытых
    void syncRecents();
    bool isRecent(const DockItem& it) const;     // в списке недавних (первые recentCount)
    void rememberRecent(const DockItem& it);     // приложение закрылось — первым в недавние
    std::vector<PinnedEntry> recents_;
    void startBounce(DockItem& item, DockItem::Bounce kind);
    void requestBounceStop(DockItem& item);
    bool attentionHop(double local, double& height, double& start, double& period) const;
    double bounceCycle(const DockItem& item) const;
    double bounceOffset(const DockItem& item) const;

    Env env_;
    MonitorInfo monitor_;
    float scale_ = 1.0f;
    HWND visual_ = nullptr, hit_ = nullptr;
    RECT windowRect_{}; // окна Dock на экране (= область фона стекла)
    Surface surface_;
    // Значки — в цветах монитора, как у macOS: пересчёт один раз, когда строится плитка (миниатюры окон — нет:
    // само окно Windows показывает без пересчёта)
    ColorLayer colorLayer_;
    Backdrop* backdrop_ = nullptr;
    int backdropRegion_ = -1;
    std::map<Backdrop*, int> backdropRegions_; // область стекла на каждом фоне, где Dock уже был
    void useBackdrop(Backdrop* backdrop);
    void changeMonitor(const MonitorInfo& monitor, Backdrop* backdrop);
    AppBar appBar_;
    DockStore store_;
    std::vector<std::unique_ptr<DockItem>> items_;
    ComPtr<IDWriteTextFormat> fpsFormat_;
    Font tipFont_;
    ComPtr<ID2D1SolidColorBrush> brush_;

    // Взаимодействие
    bool hovering_ = false;
    float hoverX_ = 0, hoverY_ = 0;
    int hoverIndex_ = -1;
    int pressIndex_ = -1;
    // Нажатый значок: номер pressIndex_ сдвигается, когда значки вставляют или удаляют, пока кнопку держат, —
    // перед использованием номер пересчитывается по нему (syncPressIndex)
    DockItem* pressItem_ = nullptr;
    void syncPressIndex();
    POINT pressPt_{};
    DockItem* dragItem_ = nullptr;   // перетаскиваемая иконка
    DockItem* landingItem_ = nullptr; // отпущенная над Dock иконка, которая летит на место
    POINT dragGrab_{};               // где за иконку «схватились»
    // Перетаскивание незакреплённого (запущенного или недавнего) значка: где он стоял до него. Закрепляется он, только если
    // его на самом деле перенесли (dragPinnedIntent), — дрожание руки при щелчке возвращает его на место незакреплённым
    bool dragWasPinned_ = true;
    std::vector<HWND> pendingFlash_; // мигнули, когда их ещё не было в Dock (Dock::onFlash)
    DockItem* dragHomeNext_ = nullptr; // значок, что стоял сразу за ним (nullptr — был последним)
    float dragStartU_ = 0;
    float dragMaxShift_ = 0; // дальше всего от точки нажатия вдоль Dock, точки окна
    DragGhost ghost_;
    GenieEffect genie_;
    // [M] Фон стекла, пока идёт «Джинн»: копия области фона с воронкой поверх (у Mac сквозь стекло Dock видна размытая
    // часть уходящего под него окна, rec24) — mip заново, стекло размывает и её
    ComPtr<ID3D11Texture2D> genieBg_;
    ComPtr<ID3D11ShaderResourceView> genieBgSrv_;
    ComPtr<ID3D11RenderTargetView> genieBgRtv_;
    ID3D11ShaderResourceView* genieBackdrop(); // nullptr — «Джинна» нет или фона нет
    // Кадры свёрнутых окон для обратного «Джинна»: не больше стольких (кадр окна во весь экран — ~8 МБ видеопамяти)
    friend struct SurfaceTestPeer;
    friend struct PointerTestPeer;
    static constexpr size_t kGenieFramesKept=8;
    static constexpr uint64_t kGenieBytesKept=96ull<<20;
    void trimGenieFrames();
    void keepGenieFrame(DockItem& item);
    // Где стояли последние активные окна (armMinimize): свернувшееся окно своего места уже не скажет (GetWindowRect —
    // −32000), а rcNormalPosition у прилепленного к краю окна — прежнее место, до прилепления. Два: событие о новом
    // активном окне может прийти раньше, чем о сворачивании прежнего
    struct ArmedPlace {
        HWND hwnd = nullptr;
        RECT wr{}, vis{};
    };
    ArmedPlace armedPlaces_[2];
    bool armedPlace(HWND hwnd, RECT& wr, RECT& vis) const;
    ArmedPlace minimizeFrom_; // onMinimizeStart → onMinRect: где было окно (вместо preMinimizeRects)
    HWND minimizedArmed_ = nullptr; // свернулось активным (анимации Windows выключены), а EVENT_SYSTEM_MINIMIZESTART ещё впереди
    // Окно свернули без предупреждения, оно уже исчезает: его картинку — на его место сразу (GenieEffect::prepare)
    bool standIn(HWND window, const RECT& wr, const RECT& vis);
    bool thumbFromGenie(IconImage& out); // миниатюра — из картинки «Джинна» (ждал сворачивания)
    // Куда «Джинн» может дотянуться — весь монитор Dock. [M] Было — окна Dock: их размер меняется с каждой миниатюрой и
    // значком, и окно эффекта, заранее стоявшее на месте активного окна (stage), переставлялось в самый миг сворачивания,
    // а картинка наготове пропадала — мигание (самопроверка: миниатюра ещё уходила из Dock)
    RECT genieArea() const { return monitor_.rect; }
    bool lastStandIn_ = false; // последний «Джинн» — из такой картинки (самопроверка)
    bool lastStandBy_ = false; // …и картинка была нарисована заранее (GenieEffect::standBy)
    // Картинка активного окна наготове (GenieEffect::standBy): перерисовывается, когда окно перерисовалось, но не чаще
    // раза в kStandByMs — у окна с видео кадры идут постоянно, а картинке достаточно быть свежей на долю секунды:
    // при сворачивании сразу следом рисуется и самый свежий кадр
    static constexpr ULONGLONG kStandByMs = 100;
    uint64_t standByFrames_ = 0;
    ULONGLONG standByAt_ = 0;
    bool standByTimer_ = false;
    const char* standByWhy_ = nullptr; // последняя причина, по которой картинка не нарисовалась заранее (журнал)
    ULONGLONG armResumeAt_ = 0; // когда снова выключить анимации Windows у активного окна (suspendArm)
    HWND watchedWindow_ = nullptr; // чью картинку последней показал сторож сворачиваний (WM_APP_GENIE_WATCHED)
    // Окно развернули в конце обратного «Джинна» — с какого мига ждём, что оно нарисует своё содержимое
    HWND revealWindow_ = nullptr;
    ULONGLONG revealSince_ = 0;
    // Картинка, из которой окно разворачивается: сетка её цветов, насыщенность (доля клеток, отличных от соседей), где
    // окно встанет; какой кадр захвата окна уже сравнивали
    std::vector<uint8_t> revealGrid_;
    double revealDetail_ = 0;
    RECT revealPart_{};
    uint64_t revealChecked_ = 0;
    bool revealGood_ = false;    // последний сравнённый кадр — верный (как картинка или так же насыщен)
    ULONGLONG revealGoodAt_ = 0;
    void reveal();      // картинку — прочь (GenieEffect::setRevealReady)
    void revealQuiet(); // после верного кадра новых нет (kTimerReveal)
    // «Джинн» в значок программы (minimizeIntoAppIcon): миниатюры нет — кадр свёрнутого окна для обратного «Джинна» — здесь
    struct IconGenie {
        ComPtr<ID3D11Texture2D> frame;
        RECT crop{}, rect{};
        ULONGLONG at = 0;
    };
    std::unordered_map<HWND, IconGenie> iconGenies_;
    void keepIconGenie(HWND hwnd);
    bool lastGenieToIcon_ = false;
    RECT lastReverseTo_{};
    void checkReveal();
    void scheduleStandBy();
    void refreshStandBy();
    int64_t standInFrom_ = 0, standInTo_ = 0;
    int labMinRect_ = 0;
    bool labNoArm_ = false;
    bool labNoUnderlay_ = false;
    ULONGLONG holdStandByUntil_ = 0; // картинку наготове до этого срока не перерисовывать (underlayPress)
    DropTarget* dropTarget_ = nullptr;
    DockItem* springItem_ = nullptr; // значок, над которым держат файл (ждёт, мигает или уже сработал)
    double springTime_ = 0;          // сколько держат, с
    bool springFired_ = false;       // уже сработал — до ухода с него больше не срабатывает
    bool springOk_ = false;          // значку есть что делать (springable — один раз, когда файл пришёл на него)
    bool tracking_ = false;
    bool fullscreenHidden_ = false;
    // Изменение размера за разделитель (как в macOS)
    bool resizing_ = false;
    float resizeStartSize_ = 0;
    float resizeStartV_ = 0;          // где нажали (v — от края экрана)
    // Точки под иконками: тёмные на светлой плашке, светлые на тёмной (по яркости фона под плашкой)
    Spring magnify_{0};
    // Автоскрытие: 0 — Dock виден, 1 — спрятан за краем экрана
    Spring hide_{0};
    bool edgeHover_ = false;         // курсор у кромки экрана, пока Dock спрятан
    double edgeTime_ = 0, leaveTime_ = 0;
    bool autohide() const;           // «Автоматически скрывать/показывать Dock» (настройка)
    bool dodge_ = false;             // уступает развёрнутому окну («Погружение»)
    bool edgeHook_ = false;          // хук мыши: курсор у края экрана в зоне Dock (edgeTouch)
    // Резерв места (AppBar) сменился — развёрнутые окна по новой рабочей области (refitMaximized): монитор, на котором
    // Dock сейчас резервирует место, и рабочие области мониторов до смены
    HMONITOR reservedOn_ = nullptr;
    bool reserveKnown_ = false;
    std::vector<std::pair<HMONITOR, RECT>> refitFrom_;
    void refitMaximized();
    bool hiding() const { return autohide() || dodge_; } // прячется сейчас — по настройке или уступая окну
    // Раскладка как у показанного Dock (≥ 0 — подставить вместо hide_): куда полетит «Джинн», пока Dock выезжает
    float layoutHide_ = -1;
    // Место иконки на экране, когда Dock покажется: спрятанный Dock при этом выезжает (как у Mac — навстречу окну,
    // которое в него сворачивают или из него разворачивают)
    RECT revealedRectOf(DockItem& it);

    // Подпись
    Spring tipOpacity_{0};
    int tipIndex_ = -1;
    std::wstring tipText_;
    ComPtr<IDWriteTextLayout> tipLayout_;

    // Геометрия кадра
    RectF platter_;
    std::vector<RECT> lastHitRects_;
    bool dirty_ = true;
    std::wstring snapshotPath_;
    std::function<void()> snapshotDone_;
    bool testMode_ = false;
};

} // namespace tahoe
