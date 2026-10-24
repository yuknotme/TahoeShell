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
    double age = 0;                    // секунд с появления

    // Иконка
    uint64_t iconRequest = 0;
    IconImage image;
    bool appleIcon = false;            // значок Apple (выгрузка с Mac): холст сетки Apple, сквиркл — 824/1024
    ComPtr<ID2D1Bitmap1> tile;         // готовая плитка (подложка/маска + иконка), размер = увеличенная иконка

    // Анимации
    Spring slot{0};                    // доля ширины слота 0..1 (появление/исчезновение)
    Spring dot{0};                     // индикатор запущенного
    Spring press{0};                   // затемнение при нажатии
    Spring restX{0};                   // центр слота в «покое» (без увеличения), px — соседи разъезжаются плавно
    bool placed = false;
    bool recentSep = false;            // разделитель раздела недавних (не сохраняется)
    bool wasRunning = false;           // было запущено при прошлом разборе окон (закрылось — в недавние)
    bool dragging = false;             // иконку сейчас тащат
    bool removing = false;

    enum class Bounce { None, Launch, Attention } bounce = Bounce::None;
    double bounceTime = 0;
    double bounceEnd = -1;             // момент приземления после запроса остановки (< 0 — не запрошено)

    // Раскладка текущего кадра (пиксели поверхности)
    RectF iconRect;                    // картинка иконки (с полями сетки)
    RectF visibleRect;                 // видимый сквиркл — для попадания, подписи, точки
    float slotLeft = 0, slotRight = 0;
    bool hovered = false;

    bool running() const { return !windows.empty(); }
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
        std::function<void(const std::wstring& folder, const std::wstring& title, POINT anchor)> openStack;
        std::function<void(const std::string& path, Json value)> setUser; // сохранить личную настройку (user.json)
        // Снимок окна, которое сворачивается (окно уже помечено свёрнутым, но его последний кадр ещё есть):
        // windowRect — полный прямоугольник до сворачивания, visible — видимая часть
        std::function<bool(HWND, const RECT& windowRect, const RECT& visible, IconImage& out)> captureWindow;
        // То же, но кадр на GPU (для «Джинна»): crop — видимая часть окна в пикселях кадра
        std::function<bool(HWND, const RECT& windowRect, const RECT& visible, ComPtr<ID3D11Texture2D>& out, RECT& crop)> captureFrame;
        std::function<void()> openSettings;                                 // «Настройки Dock…»
        HWND appWindow = nullptr;
        std::function<void()> requestFrame;
    };

    bool create(const Env& env, const MonitorInfo& monitor);
    void destroy();
    void applyConfig();
    void liveChanged() { markDirty(); } // размер поменяли в памяти (ползунок настроек тянут) — перерисовать
    void setMonitor(const MonitorInfo& monitor, Backdrop* backdrop);
    void setFullscreenHidden(bool hidden);

    void onWindowsChanged();
    void onFlash(HWND hwnd);
    void onForeground(HWND hwnd);
    bool onIconReady(uint64_t id, IconImage& image); // true — иконка Dock
    // Окно сворачивается или разворачивается (см. WindowTracker::onMinRect): миниатюра окна в Dock
    // и прямоугольник, куда Windows анимирует окно
    bool onMinRect(HWND hwnd, RECT& out);
    // Имя приложения так, как его показывает Dock (для Menu Bar); пусто — если в Dock его нет
    std::wstring appNameFor(const AppIdentity& app);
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
        int windowItems = 0;           // миниатюр свёрнутых окон
        float iconSize = 0;            // текущий размер иконки, pt
        bool genie = false;            // идёт анимация «Джинн»
    };
    TestInfo testInfo();
    // fractionX — доля ширины плашки; msg — WM_MOUSEMOVE / WM_MOUSELEAVE / WM_RBUTTONUP / WM_LBUTTONDOWN …
    void testMouse(UINT msg, float fractionX, float dyPt = 0); // dyPt — выше центра плашки на столько pt
    void testEdge(bool touching);                               // курсор у нижней кромки (автоскрытие)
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
    // Верх плашки на экране, пока Dock виден (меню не заходят на него — как visibleFrame у Mac); спрятан — −1
    LONG platterTop() const;
    HMONITOR monitorHandle() const { return monitor_.handle; }

private:
    static LRESULT CALLBACK hitProc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK visualProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT onHitMessage(UINT msg, WPARAM wp, LPARAM lp);
    void checkHover(); // курсор действительно над Dock? Иначе — снять увеличение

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
    void rebuildAllTiles();
    void layout();
    void updateHitRegion();
    void markDirty();
    int itemAt(float x, float y) const;
    float pt(float v) const { return v * scale_; }
    float windowHeightPt() const;

    void clickItem(int index);
    class DropTarget;
    DWORD externalDragOver(POINTL screen, const std::vector<std::wstring>& files, bool drop);
    void externalDragLeave();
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
    void precaptureWindow(HWND hwnd); // снимок окна до того, как мы сами его свернём
    std::unordered_map<HWND, IconImage> precaptured_;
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
    double bounceCycle(const DockItem& item) const;
    double bounceOffset(const DockItem& item) const;

    Env env_;
    MonitorInfo monitor_;
    float scale_ = 1.0f;
    HWND visual_ = nullptr, hit_ = nullptr;
    Surface surface_;
    // Значки — в цветах монитора, как у macOS: пересчёт один раз, когда строится плитка (миниатюры окон — нет:
    // само окно Windows показывает без пересчёта)
    ColorLayer colorLayer_;
    Backdrop* backdrop_ = nullptr;
    int backdropRegion_ = -1;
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
    POINT pressPt_{};
    DockItem* dragItem_ = nullptr;   // перетаскиваемая иконка
    POINT dragGrab_{};               // где за иконку «схватились»
    DragGhost ghost_;
    GenieEffect genie_;
    DropTarget* dropTarget_ = nullptr;
    bool tracking_ = false;
    bool fullscreenHidden_ = false;
    // Изменение размера за разделитель (как в macOS)
    bool resizing_ = false;
    float resizeStartSize_ = 0;
    LONG resizeStartY_ = 0;
    // Точки под иконками: тёмные на светлой плашке, светлые на тёмной (по яркости фона под плашкой)
    bool darkDots_ = false;
    bool lumaDirty_ = true;
    ULONGLONG lumaCheckedAt_ = 0;
    Spring magnify_{0};
    // Автоскрытие: 0 — Dock виден, 1 — спрятан за нижним краем
    Spring hide_{0};
    bool edgeHover_ = false;         // курсор у нижней кромки, пока Dock спрятан
    double edgeTime_ = 0, leaveTime_ = 0;
    bool autohide() const;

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
