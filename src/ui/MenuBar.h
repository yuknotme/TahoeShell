#pragma once
#include "core/Config.h"
#include "core/Spring.h"
#include "design/Design.h"
#include "platform/AppBar.h"
#include "platform/Monitors.h"
#include "platform/TrayHost.h"
#include "render/Backdrop.h"
#include "render/ColorProfile.h"
#include "render/GlassRenderer.h"
#include "render/Readback.h"
#include "render/Surface.h"
#include "ui/Controls.h"
#include "ui/MenuModel.h"
#include "ui/TrayIconImage.h"

namespace tahoe {

class MenuController;

// Строка меню одного монитора. Как в Tahoe: по умолчанию без фона, текст прямо поверх обоев,
// цвет текста (белый/чёрный) подстраивается под яркость того, что под строкой.
class MenuBar {
public:
    struct Env {
        Device* dev = nullptr;
        Config* cfg = nullptr;
        GlassRenderer* glass = nullptr;
        MenuController* menus = nullptr;
        TrayHost* tray = nullptr;       // значки других приложений (может быть nullptr)
        std::function<void(MenuBar*)> onControlCenter;  // клик по значку Пункта управления
        std::function<void()> onSpotlight;              // клик по лупе
        std::function<void(MenuBar*)> onKeyboardLayout; // раскладки окна с фокусом
        // Значок трея закреплён в строке (остальные — в окне трея за шевроном); нет — показываются все
        std::function<bool(const TrayIcon&)> isTrayPinned;
        std::function<void(MenuBar*)> onTrayMore;       // клик по шеврону — окно трея
        std::function<void(const TrayIcon&)> onTrayUnpin; // Ctrl+клик (⌘ на Mac) по закреплённому значку — убрать под шеврон
        // Нажатие на значок трея — перед тем как оно уйдёт программе (её меню покажется нашим, App::trayPress); icon —
        // экранный прямоугольник значка. Отпускание — после того как ушло
        std::function<void(MenuBar*, const TrayIcon&, bool right, RECT icon)> onTrayPress;
        std::function<void(const TrayIcon&, bool right)> onTrayRelease;
        // Элементы управления в строке меню (theme.menuBar.controls): символ — по состоянию элемента
        const Controls* controls = nullptr;
        std::function<void(MenuBar*, ControlId, RECT)> onControl;       // клик (экранный прямоугольник значка)
        std::function<void(MenuBar*, ControlId, POINT)> onControlMenu;  // правый клик: меню «Убрать из строки меню»
        HWND appWindow = nullptr;
        std::function<void()> requestFrame;
        // Точка экрана принадлежит окну, нарисованному поверх строки («Остров»): строка пропускает мышь к нему
        // (WM_NCHITTEST → HTTRANSPARENT), даже если сама оказалась над ним в z-порядке
        std::function<bool(POINT)> passThrough;
        // Строка заново встала «поверх всех» (положение, настройки, тема): то, что должно лежать над ней, поднимается снова
        std::function<void()> raised;
    };

    enum class Status { Tray, TrayMore, Spotlight, ControlCenter, Clock, Control, Keyboard };
    void setKeyboardLayout(const std::wstring& label);
    void setPrivacy(bool mic, bool camera);
    const std::wstring& keyboardLayout() const { return keyboardLayout_; }
    bool hasStatus(Status kind) const;

    bool create(const Env& env, const MonitorInfo& monitor, Backdrop* backdrop);
    // Экранный прямоугольник значка справа (для привязки Пункта управления и индикатора громкости)
    RECT statusScreenRect(Status kind) const;
    // Активный значок: светлая капсула, значок тёмный (открыт Пункт управления / индикатор)
    void setStatusActive(Status kind, bool active);
    // Элемент управления, чьё меню открыто (капсула под значком, как у Пункта управления); None — ничей
    void setControlActive(ControlId id);
    // Значок трея, чьё меню открыто (капсула, как у открытого меню строки); 0 — ничей
    void setTrayActive(uint64_t uid);
    void destroy();
    void applyConfig();
    void themeChanged(double seconds) { if (surface_.beginThemeFade(seconds)) markDirty(); }
    bool tickTheme(double dt) { return surface_.tickThemeFade(dt); }
    void setTitles(std::vector<MenuTitle> titles);
    void setFullscreenHidden(bool hidden);
    // Место посередине строки под вырез «Острова», px: заголовки и значки его обтекают, как вырез MacBook; 0 — места не нужно
    void setCenterGap(float px);
    float centerGap() const { return centerGap_; }
    // Автоскрытие (theme.menuBar.autohide): активен ли рабочий стол (режим "desktop"), курсор у верхнего края этого
    // монитора (хук мыши), нужно ли сейчас прятать строку (тогда App включает хук верхнего края)
    void setDesktopActive(bool on);
    // «Погружение» (theme.immersive): под строкой развёрнутое окно — строка продолжает его верх (цвет — плавно, пружиной
    // motion menuBar.immersive), текст — белый или чёрный по этому цвету
    void setImmersive(HWND source);
    HWND immersiveWindow() const { return stripWindow_; }
    bool immersive() const { return immersiveOn_; }
    float immersiveAmount() const { return (float)immersive_.value(); }
    bool testStripColor(float rgb[3]) const; // самопроверка: средний цвет полосы под строкой (0..1); false — нет данных
    RECT testStripRect() const;              // и где она на экране
    HWND testAppBarWindow() const { return appBar_.window(); } // окно резерва места у Проводника
    void edgeHover(bool on);
    bool autohideWanted() const;
    bool barShown() const { return hide_.value() < 0.01 && hide_.target() < 0.5; }
    void trayChanged();
    void statsChanged();      // новые показания «Системы» — текст элемента в строке меню
    void controlsChanged();   // состояние элементов в строке меню сменилось (Wi-Fi, звук…) — перерисовать
    RECT controlScreenRect(ControlId id) const;

    // Для MenuController
    int titleAt(POINT screen) const;
    int titleCount() const { return (int)titles_.size(); }
    // Заголовок index на экране: не поместившимся раскладка не досталась (x = 0, w = 0) — стрелки их пропускают
    bool titleVisible(int index) const { return index >= 0 && index < (int)slots_.size() && slots_[index].layout; }
    const std::wstring& testClockText() const { return clockText_; } // самопроверка: часы на языке интерфейса
    RECT titleScreenRect(int index) const;
    LONG screenBottom() const { return monitor_.rect.top + (LONG)height_; }
    std::vector<MenuItem> buildMenu(int index);
    // Пункты меню index, которые придут из другого потока (MenuTitle::buildAsync); пусто — нет таких
    std::function<void(std::function<void(std::vector<MenuItem>)>)> asyncMenu(int index) const {
        return index >= 0 && index < (int)titles_.size() ? titles_[index].buildAsync : nullptr;
    }
    // Название меню index, как оно в строке (поиск «Справки» показывает, из какого меню пункт)
    std::wstring titleText(int index) const { return index >= 0 && index < (int)titles_.size() ? titles_[index].title : std::wstring(); }
    bool titleIsLogo(int index) const { return index >= 0 && index < (int)titles_.size() && titles_[index].logo; }
    void setOpenIndex(int index);
    const MonitorInfo& monitor() const { return monitor_; }
    Backdrop* backdrop() const { return backdrop_; }
    float scale() const { return scale_; }
    HWND window() const { return hwnd_; }

    bool tick(double dt);
    bool needsRender() const { return dirty_; }
    void render();
    void requestSnapshot(std::wstring path, std::function<void()> done);

private:
    friend struct MenuBarTestPeer; // тест пикселей статуса без регистрации панели задач
    struct Slot {
        float x = 0, w = 0;               // поле заголовка (с отступами), пиксели окна
        ComPtr<IDWriteTextLayout> layout;
    };
    struct StatusSlot {
        Status kind;
        uint64_t trayUid = 0;             // TrayIcon::uid (номер в TrayHost меняется при добавлении и удалении)
        ControlId control = ControlId::None;
        float x = 0, w = 0;
        ComPtr<IDWriteTextLayout> layout;
    };

    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT onMessage(UINT msg, WPARAM wp, LPARAM lp);
    void createWindow();
    void positionWindow();
    void layout();
    void updateClock();
    void scheduleClock();
    // Яркость фона под строкой — для цвета текста: замер ставится в очередь GPU, ответ — в одном из следующих кадров
    // (render/Readback.h); пока он в пути, новый не ставится — фон сменился ещё раз — замерить снова, когда придёт
    void measureBackground();
    void pollLuma();
    void applyLuma(double luma);
    LONG stripHeight() const; // высота полосы под строкой, из которой берётся цвет окна («Погружение»), px
    void freezeStrip();       // последний кадр полосы — в свою текстуру: строка гаснет с ним
    void markDirty();
    void onStatusClick(const StatusSlot& slot, bool right);
    // Значок трея: нажатие и отпускание уходят приложению по отдельности, второе нажатие вскоре — двойной клик
    void trayDown(const StatusSlot& slot, bool right, POINT screen);
    void trayUp(bool right);
    POINT trayAnchor(const StatusSlot& slot) const;
    ID2D1Bitmap* trayBitmap(const TrayIcon& icon, TrayIconStyle style);
    float pt(float v) const { return v * scale_; }
    void drawStatusIcon(ID2D1DeviceContext* d2d, const StatusSlot& s, ID2D1Brush* brush);

    Env env_;
    MonitorInfo monitor_;
    Backdrop* backdrop_ = nullptr;
    int region_ = -1;
    // «Погружение»: полоса фона сразу под строкой (верх развёрнутого окна) — своя область фона, чтобы не путать яркость
    // самой строки; пустая, пока режим выключен
    int stripRegion_ = -1;
    bool immersiveOn_ = false;
    HWND stripWindow_ = nullptr;
    float stripPadLeft_ = 0, stripPadRight_ = 0;
    ULONGLONG insetsMeasuredAt_ = 0;
    Spring immersive_{0};        // 0 — строка как обычно, 1 — продолжает окно под собой
    // Строка уходит с окна (его свернули, вернули, закрыли): полоса под ней уже видит обои — гаснем с последним кадром окна
    ComPtr<ID3D11Texture2D> stripFrozen_;
    ComPtr<ID3D11ShaderResourceView> stripFrozenSrv_;
    float scale_ = 1, height_ = 24;
    HWND hwnd_ = nullptr;
    Surface surface_;
    ColorLayer colorLayer_;   // содержимое (значки трея, текст) — в цветах монитора, как у macOS
    AppBar appBar_;
    std::vector<MenuTitle> titles_;
    std::vector<Slot> slots_;
    std::vector<StatusSlot> status_;
    std::wstring clockText_;
    std::wstring keyboardLayout_;
    bool micActive_ = false, cameraActive_ = false;
    int openIndex_ = -1;
    bool ccActive_ = false;
    bool trayMoreActive_ = false;
    ControlId controlActive_ = ControlId::None;
    uint64_t trayActive_ = 0;
    bool isActive(Status kind) const { return (kind == Status::ControlCenter && ccActive_) || (kind == Status::TrayMore && trayMoreActive_); }
    bool isActive(const StatusSlot& s) const {
        return isActive(s.kind) || (s.kind == Status::Control && controlActive_ != ControlId::None && s.control == controlActive_) ||
               (s.kind == Status::Tray && trayActive_ && s.trayUid == trayActive_);
    }
    bool fullscreenHidden_ = false;   // на мониторе полноэкранная программа
    float centerGap_ = 0;
    // Автоскрытие: 0 — строка на месте, 1 — уехала вверх (окно спрятано)
    Spring hide_{0};
    bool desktopActive_ = false, edgeHover_ = false, hovering_ = false, trackingLeave_ = false;
    double edgeTime_ = 0, leaveTime_ = 0;
    float appliedOffset_ = 0;
    void applyHide();
    bool layoutDirty_ = true;
    bool dirty_ = true;

    // Цвет текста: 0 — белый, 1 — чёрный
    Spring textTone_{0};
    bool darkText_ = false;
    double lastLuma_ = -1;             // яркость фона при прошлом решении о цвете текста
    GpuReadback luma_;
    bool lumaAgain_ = false;
    ULONGLONG lumaMeasuredAt_ = 0;

    Font regular_, bold_;
    std::wstring statsText_, statsWidthKey_; // показания «Системы» в строке меню: нынешние / при раскладке
    float statsWidth(const struct SystemStatsSample& s); // ширина столбиков «Системы» по самым широким числам
    float capY_ = 0; // середина заглавных букв строки, px от верха
    ComPtr<ID2D1SolidColorBrush> brush_;
    ComPtr<ID2D1Bitmap1> content_;
    ComPtr<ID2D1Effect> shadow_;
    std::unordered_map<uint64_t, ComPtr<ID2D1Bitmap>> trayBitmaps_; // по serial << 3 | стиль
    std::unordered_map<uint64_t, TrayIconKind> trayKinds_;          // одноцветный ли значок, по serial
    uint64_t trayPressUid_ = 0;          // нажатый значок трея (кнопка ещё зажата)
    bool trayPressUnpin_ = false;        // Ctrl+нажатие — наше действие, приложению не отдаём
    uint64_t trayLastDownUid_ = 0;       // для двойного клика
    ULONGLONG trayLastDownAt_ = 0;
    POINT trayLastDownPt_{};
    std::wstring snapshotPath_;
    std::function<void()> snapshotDone_;
};

} // namespace tahoe
