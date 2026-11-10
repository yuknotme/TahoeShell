#pragma once
#include "design/Design.h"
#include "ui/GlassPopup.h"
#include "ui/Slider.h"

#include <map>

namespace tahoe::setup {

// Что выбрали в ассистенте (SetupInstall пишет это в user.json и в систему)
struct Choices {
    std::string lang = "ru";           // ru | en
    std::string appearance = "auto";   // light | dark | auto
    std::string accent = "multicolor"; // ключ акцента (theme.accents)
    std::string dockEdge = "bottom";   // bottom | left | right
    std::string iconStyle = "auto";    // значки программ Windows: auto | plate | original
    float dockSize = 40;               // видимый размер значка Dock, pt
    bool magnify = true;
    bool autostart = true;
    bool clipboard = true;             // журнал буфера обмена Windows — для Spotlight
    bool appStore = true;              // значки программ из App Store
    bool sounds = true;
};

// Ход установки (SetupInstall — из фонового потока): шаги по порядку — шрифты, значки, настройки, запуск при входе
struct InstallState {
    bool fontsFound = true; // SF Pro — в Windows или в папке fonts программы (нет — текст шрифтом Windows)
    bool iconsFound = true; // значки Apple — своя выгрузка или AppleIcons в папке программы (нет — значки Windows)
    int done = 0;           // сколько шагов сделано
    bool finished = false;
    // Итог шагов «Настройки» и «Запуск при входе»: раньше ошибки шли только в журнал, а окно всё равно показывало
    // «Всё на месте» с зелёными галочками
    bool settingsOk = true;  // user.json записан
    bool autostartOk = true; // запуск при входе включён / выключен, как выбрали
};

// Ассистент первого запуска [≈ окна-ассистенты macOS 26]: одно окно Mac по центру экрана поверх рабочего стола —
// сплошной фон, «непрерывные» углы, тень, светофор; сверху шага — значок раздела «Системных настроек» Mac, заголовок и
// пояснение; внизу справа — «Назад» и «Продолжить» одной ширины (основная — цвета акцента, Enter). Элементы — как в
// «Системных настройках» (размеры и цвета theme.json → prefs: группы строк, переключатели, ползунок, сегменты, плитки,
// кружки акцента); ручки переключателей, ползунка и сегментов, пока их держат и пока они едут, — стекло. Шаги листаются
// пружиной, светлое и тёмное перетекают друг в друга. Свои числа — theme.json → setup, пружины — motion.json → setup
class SetupWindow : public GlassPopup {
public:
    enum Page { Hello, Language, Appearance, Dock, Extras, Install, Done, PageCount };

    SetupWindow() {
        windowMode = true;
        dismissOnOutsideClick = false;
    }
    std::function<void(const Choices&)> onInstall; // перешли на шаг «Установка»: начать
    std::function<void()> onFinish;                // «Начать» на последнем шаге
    std::function<void()> onCancel;                // окно закрыли (красная кнопка, Alt+F4) — без изменений

    // backdrop — только для снимков (окно поверх обоев на картинке); в настоящем запуске — без него
    void open(const MonitorInfo& monitor, const Choices& initial, bool windowsDark, Backdrop* backdrop = nullptr);
    void setInstall(const InstallState& s);
    const Choices& choices() const { return ch_; }

    // Самопроверка и снимки
    void setTestMode() {
        testMode_ = true;       // ввод — только синтетический
        activateOnShow = false; // фокус у пользователя не забирается
    }
    int page() const { return page_; }
    void testGo(int page);         // сразу на шаг (без анимации)
    void testActivate(const std::string& id) { activate(id); }
    void testSettle();             // все пружины — в покой (кадр «как после анимации»)
    void testDark(bool dark);      // оформление окна без выбора (снимки обоих)
    float darkness() const { return (float)dark_.value(); }
    bool settled() const { return pageT_.resting(); }
    bool hasHit(const std::string& id) const;
    bool hitRect(const std::string& id, RectF& out) const; // где элемент (px окна)
    float testAnim(const std::string& id) const {           // пружина элемента («dock.edge.left#s», «sw.sounds#g»…); нет — −1
        auto it = anims_.find(id);
        return it == anims_.end() ? -1.0f : (float)it->second.value();
    }

protected:
    void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) override;
    void drawContent(ID2D1DeviceContext* d2d, float appear) override;
    std::vector<RECT> hitRects() override;
    void onMouse(UINT msg, POINT local) override;
    bool onKeyMsg(UINT msg, WPARAM wp) override;
    bool tickContent(double dt) override;
    void onHide() override;
    void onActivated(bool active) override;

private:
    struct Hit {
        RectF r;
        std::string id;
    };
    // Числа окна — theme.json → setup (по умолчанию — те же, что в конфиге); элементы — theme.json → prefs
    float T(const char* key, float def) const;
    SpringParams M(const char* key, SpringParams def) const;
    double Mnum(const char* key, double def) const;
    const PrefsTheme& P() const { return env_.cfg->theme().prefs; }

    void layout();
    void next();
    void back();
    void goTo(int page);
    void activate(const std::string& id);
    bool hasBack(int page) const { return page > Language && page < Install; }
    bool hasNext(int page) const { return page != Install || installFailed(); }
    // Установка закончилась (все шаги отмечены), но что-то не удалось: ассистент сам дальше не идёт — неудавшийся шаг
    // виден, пока не нажмут «Продолжить»
    bool installFailed() const { return inst_.finished && shownDone_ >= inst_.done && (!inst_.settingsOk || !inst_.autostartOk); }
    std::wstring nextTitle(int page) const;
    void setDockSize(float t); // доля ползунка → размер значков
    std::string hitAt(float x, float y) const;

    // Цвета — смесью светлого и тёмного по пружине темы
    Color C(Color PrefsColors::*f) const; // цвет «Системных настроек» (prefs.light / prefs.dark)
    Color pal(Color Palette::*f) const;   // смысловой цвет (colors.light / colors.dark)
    Color accentColor() const;            // цвет акцента (переход — пружиной)
    ID2D1SolidColorBrush* brush(Color c, float a);
    ID2D1StrokeStyle* roundStroke();      // скруглённые концы линий (галочка, индикатор ожидания)
    // Заливка с «непрерывным» углом Tahoe (капсула — обычной дугой), как PrefsWindow::fillRound
    void fillRound(ID2D1DeviceContext* d2d, RectF r, float radius, Color c, float a);
    void text(ID2D1DeviceContext* d2d, const std::wstring& s, float sizePt, DWRITE_FONT_WEIGHT w, RectF box, Color c, float a,
              TextAlign align = TextAlign::Leading, bool raw = false);
    // Пружина элемента по имени: цель — по нынешнему состоянию, значение — сейчас
    float anim(const std::string& id, double target, const SpringParams& p);
    void hit(RectF r, const std::string& id) { hits_.push_back({r, id}); }
    ID2D1Bitmap* png(const std::wstring& path);

    void drawChrome(ID2D1DeviceContext* d2d, float a);
    void drawPage(ID2D1DeviceContext* d2d, int page, float dx, float a);
    void drawHeader(ID2D1DeviceContext* d2d, int page, float cx, const std::wstring& title, const std::wstring& sub, float a);
    void drawHello(ID2D1DeviceContext* d2d, float cx, float a);
    void drawLanguage(ID2D1DeviceContext* d2d, float cx, float a);
    void drawAppearance(ID2D1DeviceContext* d2d, float cx, float a);
    void drawDock(ID2D1DeviceContext* d2d, float cx, float a);
    void drawExtras(ID2D1DeviceContext* d2d, float cx, float a);
    void drawInstall(ID2D1DeviceContext* d2d, float cx, float a);
    void drawDone(ID2D1DeviceContext* d2d, float cx, float a);
    void drawButtons(ID2D1DeviceContext* d2d, float a);
    // Элементы «Системных настроек»
    void drawGroup(ID2D1DeviceContext* d2d, RectF r, float a, std::initializer_list<float> separators = {});
    void drawButton(ID2D1DeviceContext* d2d, RectF r, const std::wstring& title, bool isDefault, const std::string& id, float a);
    void drawSwitch(ID2D1DeviceContext* d2d, RectF r, const std::string& id, bool on, float a);
    void drawSegmented(ID2D1DeviceContext* d2d, RectF r, const std::string& id, const std::vector<std::pair<std::string, std::wstring>>& opts,
                       const std::string& cur, float a);
    void drawTile(ID2D1DeviceContext* d2d, RectF r, const std::string& id, bool on, const std::wstring& name, float a,
                  const std::function<void(RectF)>& picture);
    void drawSwatches(ID2D1DeviceContext* d2d, RectF row, float a);
    void drawThumb(ID2D1DeviceContext* d2d, RectF r, int mode, float a);     // оформление: 0 — авто, 1 — светлое, 2 — тёмное
    void drawDockThumb(ID2D1DeviceContext* d2d, RectF r, int edge, float a); // 0 — слева, 1 — снизу, 2 — справа
    void drawCheckCircle(ID2D1DeviceContext* d2d, D2D1_POINT_2F c, float radius, float t, Color fill, float a, float stroke);
    void drawCheckMark(ID2D1DeviceContext* d2d, D2D1_POINT_2F c, float size, float t, Color col, float a, float width);
    void drawSpinner(ID2D1DeviceContext* d2d, D2D1_POINT_2F c, float size, float a);

    Choices ch_;
    InstallState inst_;
    int page_ = Hello;
    Spring pageT_{0};     // положение листа: дробное — посреди перехода
    Spring dark_{0};      // 0 — светлое, 1 — тёмное
    Spring accentT_{1};   // переход акцента: от accentFrom_ к accentTo_
    Color accentFrom_{0, 0.48f, 1, 1}, accentTo_{0, 0.48f, 1, 1};
    SpringParams openSpring_, closeSpring_; // появление и уход окна (motion.json → setup.open / close)
    bool windowsDark_ = false;
    bool active_ = true;   // окно в фокусе: светофор и основная кнопка — цветные
    double helloTime_ = 0; // с начала шага «Привет»
    double clock_ = 0;     // общее время (индикатор ожидания)
    // Установка: сделанные шаги отмечаются по одному (галочка за галочкой), даже если всё готово сразу
    int shownDone_ = 0;
    double stepTime_ = 0, finishedTime_ = 0;
    int settleFrames_ = 0; // testSettle: столько кадров пружины элементов встают сразу
    std::map<std::string, Spring> anims_;
    std::vector<Hit> hits_;
    std::string press_;    // что нажато (кнопка, переключатель, плитка…); отпустили над ним же — сработало
    bool pressInside_ = false; // курсор с зажатой кнопкой — над нажатым (увели — кнопка уже не нажата, как у Mac)
    // Светофор
    bool trafficHover_ = false;
    int trafficPress_ = -1;
    int trafficAt(float x, float y) const;
    // Окно тянут за пустое место
    bool moving_ = false;
    POINT moveStart_{};
    // Ползунок размера Dock
    SliderDrag sizeDrag_;
    SliderTrack sizeTrack_;
    bool draggingSize_ = false;
    // Раскладка (px, координаты окна)
    float width_ = 0, height_ = 0;
    RectF nextBtn_{}, backBtn_{};
    std::map<std::wstring, ComPtr<ID2D1Bitmap>> pngs_;
    ComPtr<ID2D1StrokeStyle> roundStroke_;
};

} // namespace tahoe::setup
