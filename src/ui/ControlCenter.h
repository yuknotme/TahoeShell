#pragma once
#include "platform/AudioService.h"
#include "platform/BrightnessService.h"
#include "platform/ConnectivityService.h"
#include "platform/DeviceLists.h"
#include "platform/MediaService.h"
#include "ui/GlassPopup.h"

namespace tahoe {

// Пункт управления Tahoe: сетка 4 колонки, каждый модуль — отдельное стекло прямо над обоями.
// Клик по значку плитки — включить/выключить; по подписи (или заголовку слайдера, кнопке выхода звука) —
// подробная панель, которая «вырастает» из модуля: сети Wi-Fi, устройства Bluetooth, выход звука,
// настройки дисплея, «Фокус». Где у Windows нет аналога — ближайшее полезное действие Windows.
class ControlCenter : public GlassPopup {
public:
    struct Services {
        AudioService* audio = nullptr;
        BrightnessService* brightness = nullptr;
        ConnectivityService* net = nullptr;
        MediaService* media = nullptr;
        DeviceLists* devices = nullptr;
    };
    std::function<void()> onEditControls;

    void setServices(const Services& s) { svc_ = s; }
    // anchorCenterTop — середина верхнего края (под значком Пункта управления), экранные координаты
    bool navigateBack() override; // значок в строке меню из подробной панели возвращает к сетке, а не закрывает
    void open(POINT anchorCenterTop, const MonitorInfo& monitor, Backdrop* backdrop);
    void mediaChanged();       // обложка/трек
    void devicesChanged();     // пришли списки сетей/устройств
    SIZE sizePt() const;
    // Самопроверка
    enum class Id { WiFi, NowPlaying, Bluetooth, Appearance, Overview, Project, Calculator, Screenshot, Focus, Display, Sound, Edit, None };
    void testOpenDetail(Id id);
    void testDetailSlider(UINT msg, float t); // самопроверка: мышь на ползунке подробной панели в доле t его длины
    bool detailOpen() const { return detail_ != Id::None; }
    // Свой набор модулей вместо theme.controlCenter.modules (без записи в user.json); nullopt — как в настройках
    void testSetModules(std::optional<std::vector<std::string>> modules) { testModules_ = std::move(modules); }
    int testModuleCount() const { return (int)placeModules(nullptr).size(); }
    float testHoverGlow() const {
        double v = 0;
        for (const auto& m : modules_) v = std::max(v, m.hover.value());
        return (float)v;
    }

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
        RectF rect;         // px, координаты содержимого (без анимации)
        Spring press{0};    // нажатие: модуль чуть «вдавливается»
        Spring on{0};       // включённость: белый круг/цвет значка появляются плавно
        Spring hover{0};    // наведение: стекло ровно светлеет, проявляется «›»
        Spring knobGlass{0}; // ползунок зажат: таблетка → стеклянный прямоугольник (плитка не «вдавливается»)
        // Подскок значка на конце ползунка [M]: side — какой конец (−1 слева, +1 справа), phase 1 — рост, 2 — возврат
        Spring endScale{0};
        int endPhase = 0, endSide = 0;
        float lastV = -1;
        bool hoverGoal = false;    // куда идёт наведение (с задержкой hoverDelay)
        double hoverWait = 0;
    };
    // Строка подробной панели
    struct Row {
        enum class Type { Header, Section, Item, Separator, Footer, Slider } type;
        std::wstring title;
        std::string symbol;
        bool on = false;           // выбрано/включено (синий круг, галочка, переключатель)
        bool toggle = false;       // у заголовка — переключатель справа
        bool accessoryLock = false;
        std::function<void()> action;
        float y = 0, h = 0;        // pt от верха панели
    };

    void buildLayout();
    RectF animated(const RectF& r, float appear) const;
    float radiusOf(const Module& m) const;
    int moduleAt(POINT p) const;
    void setHover(int idx, POINT p);
    GlassGlow glowFor(const Module& m) const;
    void activate(Module& m, POINT p);
    void setSlider(Id id, POINT p);
    bool isOn(Id id) const;
    void syncOn(bool snap);
    // add — «светится» поверх стекла (plus-lighter: цвет прибавляется к стеклу)
    void symbol(ID2D1DeviceContext* d2d, const char* name, float cx, float cy, float sizePx, D2D1_COLOR_F c,
                DWRITE_FONT_WEIGHT w = DWRITE_FONT_WEIGHT_SEMI_BOLD, bool add = false);
    void bluetoothRune(ID2D1DeviceContext* d2d, float cx, float cy, float sizePx, D2D1_COLOR_F c);
    // Строка по базовой линии (px), обрезка многоточием по ширине
    void textAt(ID2D1DeviceContext* d2d, const std::wstring& s, float sizePt, DWRITE_FONT_WEIGHT w, float x, float baseline,
                float maxW, D2D1_COLOR_F c, float animScale, bool add = false);
    void decodeArtwork();
    void drawModules(ID2D1DeviceContext* d2d, float a, float gridAlpha);
    // knob — ручка под курсором (0..1), knobW/knobH — её размер (px)
    // glass — доля «стеклянной» ручки (ползунок зажат): таблетка тает, вместо неё прозрачный кружок
    void drawSliderTrack(ID2D1DeviceContext* d2d, float x0, float x1, float y, float th, float v, bool enabled, float a,
                         float knob = 0, float knobW = 0, float knobH = 0, float glass = 0);

    // Подробные панели
    void openDetail(Id id);
    void closeDetail();

    void buildRows();
    RectF detailRect() const;       // конечная форма подробной панели, px
    RectF detailShape(float t) const; // текущая форма (из модуля в панель)
    // Ход перехода [M] Mac (60 к/с): размер меняется с самого начала, положение догоняет во второй половине
    // (при раскрытии панель сначала растёт на месте плитки, при возврате сначала сжимается на месте, затем «падает»
    // к плитке); сетка гаснет быстро в начале раскрытия и проявляется поздно и резко при возврате
    bool detailOpening() const { return detail_ != Id::None; }
    float gridAlpha(float t) const;      // прозрачность сетки при ходе формы t (0 — плитка, 1 — панель)
    float sourceAlpha(float t) const;    // прозрачность содержимого плитки-источника
    float detailContentAlpha(float t) const; // прозрачность содержимого панели
    void drawDetail(ID2D1DeviceContext* d2d, float a, float t);
    void detailMouse(UINT msg, POINT p);
    float detailHeightPt() const;

    Services svc_;
    std::vector<Module> modules_;
    float width_ = 0, height_ = 0;
    bool lightText_ = true;      // белый текст (над тёмным фоном)
    int pressed_ = -1;
    Id dragSlider_ = Id::None;
    bool dragging_ = false;
    ComPtr<ID2D1Bitmap> artwork_;
    uint64_t artworkSerial_ = 0;

    Id detail_ = Id::None, detailShown_ = Id::None; // открытая панель / та, что сейчас рисуется (в т.ч. при закрытии)
    RectF detailFrom_;
    Spring detailT_{0};                // ход формы 0..1 (плитка → панель); задаётся из detailClock_ по кривой [M]
    double detailClock_ = 0;           // линейное время перехода 0..1 (0 — плитка, 1 — панель)
    double detailProgress() const;     // доля времени текущего перехода (0 — начало, 1 — конец) в его направлении
    float detailCurve(double p) const; // измеренная кривая размера по доле времени
    std::vector<Row> rows_;
    int rowPressed_ = -1;
    int hover_ = -1;                   // модуль под курсором
    int rowHover_ = -1;
    // Раскладка модулей из theme.controlCenter.modules: место в сетке (колонка, ряд, ширина, высота в ячейках)
    struct Placement {
        Id id;
        Kind kind;
        int col, row, w, h;
    };
    std::vector<Placement> placeModules(int* rows) const;
    std::optional<std::vector<std::string>> testModules_;
    bool detailSliderDrag_ = false;
    int detailSliderHover_ = -1;       // строка-ползунок под курсором в подробной панели (ручка показывается сразу)
    Spring detailKnobGlass_{0};        // зажатый ползунок подробной панели: таблетка → стекло
    Spring detailEndScale_{0};         // подскок значка на конце ползунка подробной панели
    int detailEndPhase_ = 0, detailEndSide_ = 0;
    float detailLastV_ = -1;
    // Подскок значка: вызывается при каждом новом значении ползунка (dragging — тянут ли сейчас)
    void endBounceOnValue(Spring& scale, int& phase, int& side, float& lastV, float v, bool dragging);
    bool endBounceTick(Spring& scale, int& phase, double dt);
};

} // namespace tahoe
