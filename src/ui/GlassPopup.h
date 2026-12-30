#pragma once
#include "core/Config.h"
#include "core/Spring.h"
#include "platform/Monitors.h"
#include "render/Backdrop.h"
#include "render/ColorProfile.h"
#include "render/GlassRenderer.h"
#include "render/Surface.h"

#include <map>

namespace tahoe {

// Основа всплывающих стеклянных окон (Пункт управления, индикатор громкости, стопки, настройки).
// Два окна, как у Dock: визуальное (прозрачно для мыши, рисует стекло и тень) и окно ввода,
// форма которого — интерактивные фигуры. Клик мимо закрывает (глобальный хук мыши — только пока открыто).
class GlassPopup {
public:
    struct Env {
        Device* dev = nullptr;
        Config* cfg = nullptr;
        GlassRenderer* glass = nullptr;
        std::function<void()> requestFrame;
        std::function<bool(GlassPopup&, HMONITOR, std::optional<POINT>)> relocate;
    };
    virtual ~GlassPopup() = default;

    void init(const Env& env);
    void destroy();

    // content — экранный прямоугольник содержимого (без поля под тень)
    void show(const RECT& content, const MonitorInfo& monitor, Backdrop* backdrop);
    void hide(bool animated = true);
    bool isOpen() const { return open_; }
    // Повторное нажатие на значок, открывший окно: если внутри есть «подстраница» (подробная панель и т. п.),
    // вернуться на шаг назад и ответить true — тогда окно не закрывается [M] macOS Tahoe
    virtual bool navigateBack() { return false; }
    bool visible() const { return open_ || appear_.value() > 0.002; }
    const RECT& contentRect() const { return content_; }
    const RECT& windowRect() const { return window_; } // окно целиком: содержимое и поле под тень
    float scale() const { return scale_; }

    bool tick(double dt);
    bool needsRender() const { return dirty_; }
    void render();
    void invalidate();
    void themeChanged(double seconds) { if (isOpen() && surface_.beginThemeFade(seconds)) invalidate(); }
    // Рабочий стол под окном сменился (стекло видит его) — по умолчанию перерисовать
    virtual void backdropChanged() { invalidate(); }
    void requestSnapshot(std::wstring path, std::function<void()> done);
    void forgetBackdrops() { // фоны уже могут быть удалены — их не трогаем
        regions_.clear();
        backdrop_ = nullptr;
        hide(false);
    }
    // То же, но окно остаётся открытым (окна «Свойства», «Быстрый просмотр», «Параметры вида» — не всплывающие): фон
    // ему — заново, когда мониторы пересоздадут (show с новым). Иначе окно держало адрес удалённого фона, и новый фон,
    // получивший тот же адрес, читался по чужому номеру области — падение (так падали «Системные настройки» 27.10.2026)
    void dropBackdrops() {
        regions_.clear();
        backdrop_ = nullptr;
    }
    // Самопроверка: событие мыши в координатах содержимого (pt)
    void testMouse(UINT msg, float xPt, float yPt);
    bool testMode() const { return testMode_; } // самопроверка: ввод синтетический, систему не трогать
    bool testEvent() const { return testEvent_; } // это событие мыши — от самопроверки (testMouse), а не от пользователя
    float testAppear() const { return (float)appear_.value(); } // появление: 0 — нет окна, 1 — готово

    // Закрывать по клику мимо (окно-исключение — например, значок в строке меню, который сам переключает)
    bool dismissOnOutsideClick = true;
    // Обычное окно (настройки): не поверх всех, активируется, видно в Dock; задать до первого show()
    bool windowMode = false;
    // Окну с фокусом (windowMode, takesFocus) — выходить вперёд при show(); false — показаться, не забирая фокус
    // (снимки и самопроверка: пользователь в это время работает в своём окне)
    bool activateOnShow = true;
    // Поверх всех, но с клавиатурным фокусом (Spotlight): закрывается при уходе фокуса; задать до первого show()
    bool takesFocus = false;
    // Окну с фокусом — закрываться, когда фокус уходит (Spotlight). Галерея элементов управления остаётся:
    // её закрывают «Готово», Esc и щелчок мимо, а не уведомление или программа, перехватившая фокус
    bool hideOnDeactivate = true;
    // Пересчитывать в профиль монитора всё окно вместе со стеклом (Пункт управления: его стекло подбирали в sRGB, сравнивая
    // после того же пересчёта, а текст ложится на стекло «осветлением» — в отдельном слое так нельзя). Фон под стеклом
    // тогда сначала — обратно в sRGB (inverseBackdrop). Без этого пересчитывается только содержимое — стекло остальных
    // окон подобрано прямо в цветах монитора (render/ColorProfile.h). Задать до первого show()
    bool colorManaged = false;
    // Вместе с colorManaged (Spotlight): стекло — сразу в цветах монитора (в шейдере, DisplayTransform; профиль сложнее
    // матрицы — эффектом по кадру до содержимого), содержимое — своим слоем через пересчёт поверх стекла, а «светящееся»
    // (прибавка серого к стеклу, addTarget) — прямо в цветах монитора. [M] Так у Mac: подпись над стеклом — стекло +123
    // во всех трёх каналах цвета монитора; прибавка в sRGB после пересчёта красному давала меньше (текст бирюзовее)
    bool vibrantDisplay = false;
    // Пружины появления/исчезновения; nullptr — как у Пункта управления
    const SpringParams* openSpring = nullptr;
    const SpringParams* closeSpring = nullptr;
    // Не 0 — появление и уход показывает композитор (Surface::setAppearance): окно вырастает из этого масштаба и проявляется,
    // а кадр один и тот же. Для больших окон: стекло всех плиток не перерисовывается на каждый шаг анимации, и она идёт ровно.
    // В drawGlass и drawContent тогда всегда appear = 1. Задать до show()
    float composedScale = 0;
    std::wstring windowTitle = L"TahoeShell";
    bool windowTitleRaw = false; // заголовок уже на языке интерфейса (собран через lang::trf) — не переводить ещё раз
    void moveBy(int dx, int dy, std::optional<POINT> cursor = std::nullopt);
    void relocate(const MonitorInfo& monitor, Backdrop* backdrop, std::optional<POINT> cursor = std::nullopt);
    HWND inputWindow() const { return hit_; }
    HWND visualWindow() const { return visual_; }
    RECT ignoreClickRect{};
    // Клик в этой точке экрана не закрывает окно (Пункт управления в режиме правки и галерея — одно целое)
    std::function<bool(POINT)> keepOpenAt;
    // Поднять окна наверх среди «поверх всех» (над затемнением экрана в режиме правки)
    void raise();
    std::function<void()> onHidden;
    // Окно (windowMode) вышло на экран со своим первым кадром — его картинку теперь можно снимать (App: захват для «Джинна»
    // и миниатюры, WindowCaptures::retry); аргумент — окно ввода
    static std::function<void(HWND)> onPictureShown;
    // Нажатие кнопки мыши где угодно на экране (из потока хуков): закрывает окна, по которым промахнулись
    static void onGlobalMouse(WPARAM msg, POINT pt);
    // Время отрисовки кадров (процессор: стекло, содержимое, показ) — для самопроверки плавности
    struct RenderStats {
        int frames = 0;
        double sumMs = 0, maxMs = 0;
        double glassMs = 0, contentMs = 0, layerMs = 0, presentMs = 0; // суммы по частям кадра
    };
    const RenderStats& renderStats() const { return stats_; }
    void resetRenderStats() { stats_ = {}; }

protected:
    // Всё ниже — в координатах содержимого, в пикселях (pt(…) переводит из pt)
    virtual void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) = 0;
    // Прямо по стеклу, до содержимого и без пересчёта цвета: сложение со стеклом («осветление» выбранного) работает
    // только здесь — содержимое с пересчётом рисуется отдельным слоем и ложится поверх обычным наложением
    virtual bool hasOverGlass() const { return false; }
    virtual void drawOverGlass(ID2D1DeviceContext* d2d, float appear) {}
    virtual void drawContent(ID2D1DeviceContext* d2d, float appear) = 0;
    virtual std::vector<RECT> hitRects() = 0;
    // Мышь в координатах содержимого; WM_MOUSELEAVE — курсор ушёл с окна (подсветка наведения гаснет)
    virtual void onMouse(UINT msg, POINT local) {}
    // Курсор мыши над точкой (IDC_IBEAM над полем ввода …); nullptr — обычная стрелка
    virtual LPCWSTR cursorAt(POINT local) { return nullptr; }
    // Клавиатура (WM_KEYDOWN / WM_SYSKEYDOWN / WM_CHAR); true — обработано
    virtual bool onKeyMsg(UINT msg, WPARAM wp) { return false; }
    // Будильник окна ввода (SetTimer на inputWindow(): мигание курсора ввода …)
    virtual void onTimer(UINT_PTR id) {}
    virtual bool tickContent(double dt) { return false; }
    // Окно стало активным / неактивным (обычное окно — настройки: светофор серый, когда окно не в фокусе)
    virtual void onActivated(bool active) {}
    // Окно закрывается (hide: щелчок мимо, уход фокуса, Esc) — до анимации исчезновения
    virtual void onHide() {}
    virtual void onRelocated(Backdrop*) {}
    // Мышь отняли посреди нажатия (Win, Alt+Tab, окно UAC, чужое меню): WM_LBUTTONUP уже не придёт — наследник
    // заканчивает перетаскивание как при отпускании, но без «щелчка». Зовётся и после обычного отпускания
    // (ReleaseCapture тоже шлёт WM_CAPTURECHANGED) — сброс уже сброшенного должен быть безвреден
    virtual void onCaptureLost() {}
    // Во время drawContent при vibrantDisplay: поверхность в цветах монитора (туда — прибавка «светящегося») и цель
    // обычного содержимого (слой с пересчётом); без vibrantDisplay addTarget — nullptr
    ID2D1Bitmap1* addTarget() const { return addTarget_; }
    ID2D1Image* contentTarget() const { return contentTarget_; }

    // Стеклянная фигура в координатах содержимого; clip — обрезка прямоугольником (координаты содержимого, px);
    // blobs — круги, слитые с ней «жидко» (одна форма с общим краем, линзой и тенью)
    void glassShape(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, const GlassStyle& style, RectF r,
                    float radius, float opacity, float lensScale = 1.0f, const GlassGlow* glow = nullptr, const RectF* clip = nullptr,
                    const GlassBlobs* blobs = nullptr);
    // Слой одного размытия (без линзы, тинта, кромки и тени), край растворяется внутрь на feather px —
    // фон за Пунктом управления Tahoe [M]; координаты содержимого
    void blurLayer(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, RectF r, float radius, float blurPt,
                   float feather, float opacity);
    float cornerExponent_ = 0; // > 0 — свой показатель угла фигур вместо theme.cornerExponent
    // Обрезка формой для glassShape (координаты содержимого, px): mode 1 — стекло только внутри, −1 — только снаружи, 0 — нет
    struct ShapeClip {
        RectF r;
        float radius = 0, exponent = 2, feather = 0.5f;
        int mode = 0;
    };
    ShapeClip shapeClip_;
    float pt(float v) const { return v * scale_; }
    float margin() const { return margin_; }
    // Новый прямоугольник содержимого у открытого окна (тот же монитор и фон) — окно растёт без повторного появления
    void reshow(const RECT& content) { show(content, monitor_, backdrop_); }
    // Монитор и масштаб до show — чтобы разложить содержимое в pt этого монитора и узнать размер окна заранее
    void prepareFor(const MonitorInfo& monitor) {
        monitor_ = monitor;
        scale_ = env_.cfg->scaleFor(monitor.scale);
    }
    void updateHitRegion();
    void markDirty() { invalidate(); }
    float backdropLuminance() const; // средняя яркость фона под окном, < 0 — неизвестно
    // Насколько тень выходит за окно (pt) — поле поверхности под неё; по умолчанию — по теням стекла Пункта управления и меню
    virtual float shadowExtentPt() const;
    bool backdropAverage(float rgb[3]) const; // средний цвет фона под содержимым окна (sRGB, среднее в линейном свете)

    Env env_;
    MonitorInfo monitor_;
    ComPtr<ID2D1SolidColorBrush> brush_;
    Spring appear_{0};

    bool testMode_ = false;
    bool testEvent_ = false;
private:
    friend struct SpotlightTestPeer;
    friend struct QuickLookTestPeer;
    friend struct SurfaceTestPeer;
    static constexpr UINT_PTR trimTimer=0x77a0;
    void releaseLayers();
    void trimLater();
    void trimHidden();
    static LRESULT CALLBACK visualProc(HWND, UINT, WPARAM, LPARAM);
    static LRESULT CALLBACK hitProc(HWND, UINT, WPARAM, LPARAM);
    static void updateWatch(); // нужны ли хуку нажатия кнопок
    void ensureWindows();
    void showComposedAppear(); // composedScale: масштаб и прозрачность по appear_ — композитору
    static constexpr double kComposedWait = 0.2;

    HWND visual_ = nullptr, hit_ = nullptr;
    bool systemMove_ = false;
    Surface surface_;
    std::wstring cmDevice_;   // для какого монитора настроен пересчёт цвета всего окна (colorManaged)
    // Окно пересчитывается целиком — фон под стеклом сначала обратно в sRGB: Windows обои не пересчитывает, они на экране
    // уже в цветах монитора, и без этого пересчитывались бы дважды (синие обои под стеклом уходили в фиолетовый)
    ComPtr<ID2D1Effect> cmInverse_;
    ComPtr<ID3D11Texture2D> bgFlat_, bgOut_, bgMip_;   // копия фона, его пересчёт и он же с цепочкой mip для стекла
    ComPtr<ID2D1Bitmap1> bgFlatBitmap_, bgOutBitmap_;
    ComPtr<ID3D11ShaderResourceView> bgMipSrv_;
    BackdropView inverseBackdrop(ID3D11Texture2D* region, BackdropView bg);
    ColorLayer contentColor_; // пересчёт цвета содержимого (без стекла) — у остальных окон и при vibrantDisplay
    DisplayTransform displayTx_; // vibrantDisplay: стекло — в цвета монитора в шейдере
    bool displayTxOn_ = false;
    ID2D1Bitmap1* addTarget_ = nullptr;
    ID2D1Image* contentTarget_ = nullptr;
    Backdrop* backdrop_ = nullptr;
    std::map<Backdrop*, int> regions_;
    float scale_ = 1, margin_ = 0;
    RECT window_{}, content_{};
    bool open_ = false;
    bool dirty_ = false;
    bool showPending_ = false; // показ ждёт первого кадра (см. show)
    bool trackingLeave_ = false;
    int composedStage_ = 2;       // composedScale: 0 — ждём первый кадр, 1 — он готов, 2 — появление идёт
    double composedWait_ = 0;     // сколько уже ждём первый кадр
    float composedShown_ = -1;    // что уже отдано композитору
    std::vector<RECT> lastRects_;
    std::wstring snapshotPath_;
    std::function<void()> snapshotDone_;
    RenderStats stats_;
};

} // namespace tahoe
