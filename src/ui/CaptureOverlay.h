#pragma once
#include "core/Config.h"
#include "core/Spring.h"
#include "platform/ScreenFreeze.h"
#include "render/Device.h"
#include "render/Surface.h"
#include "ui/MarkupDoc.h"

namespace tahoe {

// «Снимок экрана» в острове (docs/architecture.md → «Снимок экрана в острове»): замёрзший экран поверх всего — окно на
// монитор, под островом (его панель режимов — над нами). Режимы как у Mac (⌘⇧5): область — потянуть, и она остаётся на
// экране с ручками: за края и углы — растянуть, за середину — сдвинуть, мимо — выделить заново; снимает кнопка «Снять» в
// острове или Return (быстрый режим — Win+Shift+4, как ⌘⇧4: отпустили — снимок). Прошлая область запоминается, как у Mac.
// Окно — навести и нажать (подкраска акцентом, как у Mac), экран — нажать. Вокруг выбранного экран чуть темнее
// [≈ «Ножницы» Windows]: так видно, что он замёрз; размер области — подписью у её угла. Окна не активируются — клавиши
// (Esc, Return, Пробел) приходят из хука клавиатуры (App), фокус остаётся у программы пользователя.
// «Вживую» (Mode::Live) [≈ Kadr; пользователь 04.11]: со старта подсвечено окно под курсором; нажатие — оно, по рабочему
// столу — весь монитор, потянуть — область (с ручками); на выделенном сразу рисуют (ui/MarkupDoc) — инструменты, цвет и
// действия в острове. Клавиатура — у замёрзшего экрана (он активен): клавиши инструментов, Ctrl+C/S/Z, набор текста
class CaptureOverlay {
public:
    enum class Mode { Area, Window, Screen, Live };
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
    std::function<void(const std::wstring& hex)> onColor; // C при лупе: цвет точки под курсором («#RRGGBB»)
    std::function<void()> onCancel;          // окно закрывают (Alt+F4) — отмена снимка целиком, как Esc у App (cancelCapture)
    bool spaceToggles = true;                // Пробел — область ↔ окно (в режимах записи — нет)

    void init(Env env) { env_ = std::move(env); }
    void destroy();
    // Замёрзшие кадры мониторов → окна поверх всего (показываются после первого кадра). «Окна» для режима «окно» — окна
    // программ в z-порядке на этот миг (окон оболочки среди них нет). quick — область снимается, как только её отпустили
    // (Win+Shift+4); иначе прошлая область — снова на экране, если монитор тот же
    void open(std::vector<FrozenScreen> frames, Mode mode, bool quick = false);
    // «Вживую»: выделения ещё нет — подсвечено окно под курсором; окна-мониторы активируются (клавиатура — им)
    void openLive(std::vector<FrozenScreen> frames);
    bool live() const { return open_ && mode_ == Mode::Live; }
    MarkupDoc& doc() { return doc_; }
    bool hasSelection() const { return hasSel_; }
    bool ensureSelection();                       // выделения нет — окно под курсором (по рабочему столу — монитор)
    bool exportSelection(std::vector<uint8_t>& bgra, UINT& w, UINT& h); // выделенное с разметкой (обычная альфа)
    RECT selectionRect() const { return sel_; }   // экран
    HWND selectionWindow() const { return selWindow_; }
    float selectionCorner() const { return selCorner_; }
    void setTool(MarkupDoc::Tool t);              // из острова (и клавиш): инструмент разметки
    bool escape();                                // Esc «вживую» — шаг [≈ Kadr]: текст, протяжка, фигура, инструмент (false — закрывать)
    bool selectMonitorUnderCursor();              // Ctrl+A [≈ Kadr]: монитор под курсором
    std::function<void()> onLiveChanged;          // выделение, инструмент, отмена — острову
    // Клавиши «вживую», которые не забрали разметка и инструменты (Return, Ctrl+C, Ctrl+S, Esc…): true — App забрал
    std::function<bool(UINT vk, bool ctrl, bool shift)> onLiveKey;
    std::function<bool()> onLivePress;            // нажатие по замёрзшему экрану: окошко острова закрывается, нажатие идёт дальше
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
    void focus(); // «вживую»: клавиатура — замёрзшему экрану (монитор под курсором)
    bool hasKeyboard() const; // впереди — окно замёрзшего экрана

    // Самопроверка: мышь «как от человека» (экранные точки)
    void testMove(POINT at);
    void testDrag(POINT from, POINT to);
    void testClick(POINT at);
    void testKey(UINT vk, bool ctrl, bool shift) { liveKeyDown(vk, ctrl, shift); } // «вживую»: клавиша, как с клавиатуры
    void testChar(wchar_t c) { liveChar(c, false); }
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
    void liveMouse(UINT msg, POINT screen);
    bool liveKey(UINT msg, WPARAM wp);
    bool liveKeyDown(UINT vk, bool ctrl, bool shift);
    void liveChar(wchar_t c, bool ctrl);
    void liveChanged();
    void select(const RECT& r, int screen, HWND window, float corner); // «вживую»: новое выделение (разметка — на его мониторе)
    D2D1_POINT_2F toDoc(POINT screen) const;
    RECT hoverTarget() const;  // что подсвечено без выделения: окно под курсором или монитор (пусто — ничего)
    D2D1_RECT_F docArea() const;
    void dragTo(POINT screen);
    void pick(const Pick& p);
    HWND insertAfter() const; // куда встать в z-порядке: под остров (нет его на экране — просто поверх всех)
    void invalidate();
    void drawScreen(Screen& s);
    void drawLive(Screen& s, int index); // «вживую»: подсветка окна или выделение, разметка, рамка, ручки, размер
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
    bool wantKeyboard_ = false; // «вживую» Windows клавиатуру ещё не отдала — забрать при движении мыши над нами
    bool keyboardTaken_ = false;
    RECT sel_{};               // выделенная область (экран)
    int selScreen_ = -1;
    RECT last_{};              // прошлая снятая область (между снимками, как у Mac)
    int hotWindow_ = -1, hotScreen_ = -1;
    POINT cursor_{LONG_MIN, LONG_MIN};
    Spring dim_{0};
    Spring handles_{0};        // ручки рамки: проявляются, когда область отпустили
    // «Вживую»
    MarkupDoc doc_;
    int docScreen_ = -1;       // монитор, чья картинка у разметки
    HWND selWindow_ = nullptr; // выделено окно — какое (область и экран — нет)
    float selCorner_ = 0;      // его скруглённые углы, px
    bool docPress_ = false;    // нажатие забрала разметка
    bool newClick_ = false;    // New «вживую»: мышь ещё не ушла от точки нажатия (отпустили — окно или монитор)
    int pressWindow_ = -1;     // окно под точкой нажатия
    bool selAuto_ = false;     // выделено щелчком (окно, монитор): внутри не двигается — протяжка рисует новую область [≈ Kadr]
    // Подсветка окна под курсором «плывёт» от окна к окну [≈ Kadr: пружина 0.16 / 1.0] — рамка в точках экрана
    Spring hoverL_{0}, hoverT_{0}, hoverR_{0}, hoverB_{0};
    bool hoverShown_ = false;
    int frames_ = 0; // нарисовано кадров (журнал при закрытии)
    int64_t shownQpc_ = 0;
    ComPtr<ID2D1SolidColorBrush> brush_;
};

} // namespace tahoe
