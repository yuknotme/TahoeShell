#pragma once
#include "core/Config.h"
#include "core/Spring.h"
#include "platform/ScreenFreeze.h"
#include "render/Device.h"
#include "render/Surface.h"

namespace tahoe {

// «Снимок экрана» в острове (docs/architecture.md → «Снимок экрана в острове»): замёрзший экран поверх всего — окно на
// монитор, под островом (его панель режимов — над нами). Режимы как у Mac (⌘⇧5): область — потянуть, и она остаётся на
// экране с ручками: за края и углы — растянуть, за середину — сдвинуть, мимо — выделить заново; снимает кнопка «Снять» в
// острове или Return (быстрый режим — Win+Shift+4, как ⌘⇧4: отпустили — снимок). Прошлая область запоминается, как у Mac.
// Окно — навести и нажать (подкраска акцентом, как у Mac), экран — нажать. Вокруг выбранного экран чуть темнее
// [≈ «Ножницы» Windows]: так видно, что он замёрз; размер области — подписью у её угла. Окна не активируются — клавиши
// (Esc, Return, Пробел) приходят из хука клавиатуры (App), фокус остаётся у программы пользователя
class CaptureOverlay {
public:
    enum class Mode { Area, Window, Screen };
    struct Env {
        Device* dev = nullptr;
        Config* cfg = nullptr;
        std::function<void()> requestFrame;
        std::function<void()> raiseAbove; // окна, которые должны быть над нами (остров)
        // Нижнее из окон над нами (окно картинки острова): встаём сразу под него одной командой. Сначала «поверх всех», потом
        // остров наверх — между двумя командами композитор успевал вывести кадр, где замёрзший экран (на нём острова нет:
        // исключён из захвата) накрывал остров, — остров на кадр пропадал и «мигал цветом» обоев (видео пользователя 02.11)
        std::function<HWND()> under;
    };
    struct Pick {
        RECT rect{};          // что снять (экран, физические точки)
        HWND window = nullptr; // режим «окно»: какое
        float corner = 0;     // радиус углов окна, px (0 — прямые: развёрнутое, без рамки)
    };
    std::function<void(const Pick&)> onPick;
    std::function<void(Mode)> onModeChanged; // Пробел: область ↔ окно
    std::function<void(bool)> onReady;       // снять можно кнопкой «Снять» (область выделена) — или уже нельзя
    std::function<void(const std::wstring& hex)> onColor; // C при лупе: цвет точки под курсором («#RRGGBB»)
    bool spaceToggles = true;                // Пробел — область ↔ окно (в режимах записи — нет)

    void init(Env env) { env_ = std::move(env); }
    void destroy();
    // Замёрзшие кадры мониторов → окна поверх всего (показываются после первого кадра). «Окна» для режима «окно» — окна
    // программ в z-порядке на этот миг (окон оболочки среди них нет). quick — область снимается, как только её отпустили
    // (Win+Shift+4); иначе прошлая область — снова на экране, если монитор тот же
    void open(std::vector<FrozenScreen> frames, Mode mode, bool quick = false);
    void close();
    bool isOpen() const { return open_; }
    void setMode(Mode m);
    Mode mode() const { return mode_; }
    // Return — снять (область, окно или экран под курсором), Пробел — область ↔ окно, C — цвет под лупой (Esc — у App)
    void key(UINT vk);
    RECT lastArea() const { return last_; } // прошлая снятая область (Ctrl+Shift+Print Screen — снять её же сразу)
    void shoot();      // кнопка «Снять»: выделенная область (окно, экран — под курсором)
    bool canShoot() const { return open_ && mode_ == Mode::Area && hasSel_ && drag_ == Drag::None; }
    RECT selected() const { return sel_; } // выделенная область (экран)
    bool tick(double dt);
    void render();
    bool needsRender() const;
    // Точки замёрзшего экрана в прямоугольнике rect (экран): BGRA, вне мониторов — прозрачное. corner > 0 — углы прозрачные
    // (цвет под ними остаётся: вставка без прозрачности — как обычная вырезка)
    bool crop(const RECT& rect, float corner, std::vector<uint8_t>& bgra, UINT& w, UINT& h) const;
    std::vector<HWND> windows() const;
    void raise(); // строка меню или Dock встали наверх заново — мы над ними, остров над нами

    // Самопроверка: мышь «как от человека» (экранные точки)
    void testMove(POINT at);
    void testDrag(POINT from, POINT to);
    void testClick(POINT at);
    LPCWSTR testCursor(POINT at) const { return cursorAt(at); }
    int testScreens() const { return (int)screens_.size(); }
    bool testShown() const;
    int testHotWindow() const { return hotWindow_; }
    int64_t testShownQpc() const { return shownQpc_; } // когда первое окно вышло на экран (QPC; 0 — ещё нет)
    // Цвет замёрзшего экрана в точке (BGRA; false — точки нет)
    bool testPixel(POINT screen, uint8_t bgra[4]) const;

private:
    struct Screen {
        FrozenScreen frame;
        HWND hwnd = nullptr;
        Surface surface;
        ComPtr<ID2D1Bitmap1> bitmap;
        float scale = 1;
        bool shown = false, dirty = true;
    };
    struct Win {
        HWND hwnd = nullptr;
        RECT rect{};
        float corner = 0;
    };
    // Что делает нажатие в режиме «область»: выделить заново, сдвинуть выделенное, растянуть его за края (grip_)
    enum class Drag { None, New, Move, Resize };
    enum : unsigned { kGripL = 1, kGripT = 2, kGripR = 4, kGripB = 8 };
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT onMessage(Screen& s, UINT msg, WPARAM wp, LPARAM lp);
    void collectWindows();
    int windowAt(POINT screen) const;
    int screenAt(POINT screen) const;
    unsigned gripAt(POINT screen) const;   // какие края выделения под точкой (0 — ни один)
    LPCWSTR cursorAt(POINT screen) const;  // перекрестье, стрелки края, «сдвинуть», рука
    void mouse(UINT msg, POINT screen);
    void dragTo(POINT screen);
    void pick(const Pick& p);
    void readyChanged(); // «Снять» стала доступна или нет — острову
    HWND insertAfter() const; // куда встать в z-порядке: под остров (нет его на экране — просто поверх всех)
    void invalidate();
    void drawScreen(Screen& s);
    void drawLoupe(Screen& s); // [≈ Kadr «Лупа у курсора»] увеличенные точки, цвет и координаты под курсором
    bool loupeOn() const;

    Env env_;
    std::vector<std::unique_ptr<Screen>> screens_;
    std::vector<Win> windows_; // верхнее первым
    Mode mode_ = Mode::Area;
    bool open_ = false, quick_ = false;
    bool pressed_ = false;
    Drag drag_ = Drag::None;
    bool dragMoved_ = false;   // новое выделение: мышь ушла от точки нажатия (до этого остаётся прежнее)
    unsigned grip_ = 0;        // Resize: какие края тянут
    POINT press_{};            // где нажали (экран)
    int pressScreen_ = -1;     // New: монитор, где начали
    RECT grabbed_{};           // выделение в миг нажатия (и было ли оно)
    bool grabbedHas_ = false;
    bool hasSel_ = false;
    RECT sel_{};               // выделенная область (экран)
    int selScreen_ = -1;
    RECT last_{};              // прошлая снятая область (между снимками, как у Mac)
    bool ready_ = false;       // последнее, что сказали острову (onReady)
    int hotWindow_ = -1, hotScreen_ = -1;
    POINT cursor_{LONG_MIN, LONG_MIN};
    Spring dim_{0};
    Spring handles_{0};        // ручки рамки: проявляются, когда область отпустили
    int frames_ = 0; // нарисовано кадров (журнал при закрытии)
    int64_t shownQpc_ = 0;
    ComPtr<ID2D1SolidColorBrush> brush_;
};

} // namespace tahoe
