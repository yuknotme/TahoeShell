#pragma once
#include "design/Design.h"
#include "platform/TrayHost.h"
#include "ui/GlassPopup.h"
#include "ui/TrayIconImage.h"
#include "ui/TrayPins.h"

namespace tahoe {

// Скрытые значки строки меню — стеклянная полоса под шевроном. В macOS своего такого окна нет, ближайшее —
// Ice / Bartender: те же значки, что в строке меню (одноцветные или цветные — как там), с тем же шагом,
// ряд высотой со строку меню. Клики уходят приложению так же, как с панели задач Windows: одиночный, двойной
// (так многие программы открывают главное окно), правый — его меню. Ctrl+клик (⌘ на Mac) — закрепить значок
// в строке меню. Подпись значка — подсказкой под ним, после задержки.
class TrayPopup : public GlassPopup {
public:
    void setSources(TrayHost* tray, TrayPins* pins) {
        tray_ = tray;
        pins_ = pins;
    }
    // anchor — середина нижнего края кнопки-шеврона (экранные координаты)
    void open(POINT anchor, const MonitorInfo& monitor, Backdrop* backdrop);
    // Значки или закрепление поменялись: перестроить ряд (и размер окна, если оно открыто)
    void refresh();
    // Ctrl+клик по значку — закрепить его в строке меню
    std::function<void(const TrayIcon& icon)> onPin;
    // Нажатие на значок — перед тем как оно уйдёт программе (её меню покажется нашим), cell — экранный прямоугольник
    // значка; отпускание — после того как ушло
    std::function<void(const TrayIcon& icon, bool right, RECT cell)> onTrayPress;
    std::function<void(const TrayIcon& icon, bool right)> onTrayRelease;
    // Активным стало окно fg: это меню программы, открытое правым щелчком по её значку здесь (или её служебное окно, через
    // которое Windows показывает такое меню), — полоса остаётся открытой. Своё окно программы, другая программа — нет
    bool keepOpenFor(HWND fg) const;
    // Открыто меню значка из полосы (наше меню с пунктами программы или её собственное, пока его ждём): полоса не
    // закрывается ни от смены активного окна (меню программ отдают фокус прежнему окну), ни от щелчка по меню — как у
    // Mac, меню значка и ряд значков закрываются вместе (App::trayMenuClosed)
    void holdForMenu(bool on) { menuHold_ = on; }
    bool heldForMenu() const { return isOpen() && menuHold_; }

    // Самопроверка
    int count() const { return (int)cells_.size(); }
    bool testCellCenter(int i, float& xPt, float& yPt) const; // центр значка i (координаты содержимого, pt)
    uint64_t testCellUid(int i) const { return i >= 0 && i < (int)cells_.size() ? cells_[i].uid : 0; }
    bool testTooltipShown() const { return tipOpacity_.value() > 0.5; }

protected:
    void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) override;
    void drawContent(ID2D1DeviceContext* d2d, float appear) override;
    std::vector<RECT> hitRects() override;
    void onMouse(UINT msg, POINT local) override;
    bool tickContent(double dt) override;

private:
    struct Cell {
        uint64_t uid = 0;   // TrayIcon::uid: номер в TrayHost меняется при добавлении и удалении значков
        std::wstring tip;   // подсказка: первая строка подписи приложения, иначе его название
        RectF rect;         // место значка (шаг строки меню), pt
    };
    void build();
    RECT contentRectFor(POINT anchor) const;
    int cellAt(POINT p) const;
    POINT anchorFor(const Cell& c) const;            // точка под значком, экранные координаты
    ID2D1Bitmap* bitmapFor(const TrayIcon& icon, TrayIconStyle style);
    TrayIconStyle iconStyle() const;
    RectF tipRect() const;                           // подсказка под значком, pt; пустой — нет подсказки
    void setHover(int idx);

    TrayHost* tray_ = nullptr;
    TrayPins* pins_ = nullptr;
    POINT anchor_{};
    Backdrop* openBackdrop_ = nullptr;
    std::vector<Cell> cells_;
    float width_ = 0, barHeight_ = 0, height_ = 0;  // pt; height_ — вместе с местом под подсказку
    int hover_ = -1, pressed_ = -1;
    bool pressedRight_ = false, pressedPin_ = false;
    DWORD rightPid_ = 0;          // чей значок нажали правой кнопкой (его меню не закрывает полосу)
    ULONGLONG rightAt_ = 0;
    bool menuHold_ = false;       // holdForMenu
    // Двойной клик — как в Windows: второе нажатие на тот же значок в пределах GetDoubleClickTime и SM_CXDOUBLECLK
    uint64_t lastDownUid_ = 0;
    ULONGLONG lastDownAt_ = 0;
    POINT lastDownPt_{};
    // Подсказка: первая — после задержки, пока она видна, соседние — сразу
    Spring tipOpacity_{0};
    double hoverTime_ = 0;
    int tipCell_ = -1;
    std::map<uint64_t, ComPtr<ID2D1Bitmap>> bitmaps_; // по serial << 3 | стиль
    std::map<uint64_t, TrayIconKind> kinds_;          // одноцветный ли значок, по serial
    Font tipFont_, emptyFont_;
};

} // namespace tahoe
