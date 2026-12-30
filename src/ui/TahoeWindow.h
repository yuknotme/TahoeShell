#pragma once
#include "ui/GlassPopup.h"

namespace tahoe {

// Окно в стиле macOS Tahoe поверх GlassPopup: сплошной фон окна, «непрерывные» углы, тень, светофор (серый, пока окно
// не в фокусе; значки × − при наведении), заголовок по центру (со значком), перетаскивание за любое пустое место,
// Esc закрывает. Наследники рисуют содержимое ниже заголовка (drawBody) и ловят в нём мышь (bodyMouse) —
// «Свойства» и «Параметры вида» меню рабочего стола
class TahoeWindow : public GlassPopup {
public:
    TahoeWindow() {
        windowMode = true;
        dismissOnOutsideClick = false;
    }
    // Размер в pt; at — левый верхний угол на экране (без него — по центру монитора); backdrop — фон под окном (сплошной
    // фон окна его не показывает — нужен, чтобы знать цвет обоев под окном, backdropAverage)
    void openWindow(const MonitorInfo& monitor, SIZE sizePt, std::optional<POINT> at = std::nullopt, Backdrop* backdrop = nullptr);
    // Новая высота (pt) — окно растёт или сжимается вниз от заголовка (свернули раздел)
    void setHeightPt(float hPt);
    std::function<void()> onClosed;

protected:
    std::wstring title_;
    bool titleRaw_ = false;         // заголовок — имя файла (или уже собранная строка с ним): без перевода
    ComPtr<ID2D1Bitmap> titleIcon_; // значок слева от заголовка
    bool panel_ = false;            // панель: только «закрыть», мелкий серый заголовок («Параметры вида»)
    bool minimizable_ = true;       // false — жёлтая кнопка серая и не нажимается (как у «Об этом Mac»)
    // > 0 — вместо строки заголовка панель инструментов такой высоты (pt): светофор по центру её высоты («Разметка»)
    float toolbarPt_ = 0;
    // > 0 — свой угол окна и середина первой кнопки светофора от левого края (pt): у окна с панелью инструментов Tahoe угол
    // больше, а светофор концентричен ему («Системные настройки»: угол 32.5, светофор в 26 от краёв)
    float radiusPt_ = 0, trafficXPt_ = 0;
    float windowRadius() const;     // px
    float trafficX() const;         // px
    // Цвет фона вместо palette.windowBackground (у «Об этом компьютере» — с оттенком обоев); пусто — обычный
    std::optional<Color> background_;
    float width_ = 0, height_ = 0;  // px
    bool active_ = true;

    virtual void drawBody(ID2D1DeviceContext* d2d, float a) = 0;
    virtual bool bodyMouse(UINT msg, POINT p) { return false; } // true — обработано (окно не тянуть)
    virtual bool bodyKey(UINT msg, WPARAM wp) { return false; }
    virtual bool bodyTick(double dt) { return false; }
    float titleHeight() const;    // px
    float trafficCy() const;      // середина светофора по высоте, px
    float appearScale(float a) const; // масштаб окна при появлении и уходе (motion.windows)
    float appearOpacity(float a) const { return isOpen() ? 1.0f : a; } // [M] E1, E7: окно появляется сразу непрозрачным, гаснет только при уходе
    float shadowExtentPt() const override; // гауссова тень окна (desktopWindows.shadow)
    ID2D1SolidColorBrush* col(Color c, float a);
    ComPtr<ID2D1Bitmap> makeBitmap(const struct IconImage& img); // картинка значка → D2D (в потоке интерфейса)

    void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) override;
    void drawContent(ID2D1DeviceContext* d2d, float appear) override;
    std::vector<RECT> hitRects() override;
    void onMouse(UINT msg, POINT local) override;
    bool onKeyMsg(UINT msg, WPARAM wp) override;
    bool tickContent(double dt) override { return bodyTick(dt); }
    void onActivated(bool active) override;
    void onRelocated(Backdrop*) override;
    void onCaptureLost() override; // наследник со своим перетаскиванием — переопределяет и зовёт этот

private:
    int trafficAt(float x, float y) const;
    RectF trafficRect() const;
    bool trafficHover_ = false;
    int trafficPress_ = -1;
    bool movingWindow_ = false;
    POINT moveStart_{};
};

} // namespace tahoe
