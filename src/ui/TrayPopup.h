#pragma once
#include "design/Design.h"
#include "platform/TrayHost.h"
#include "ui/GlassPopup.h"
#include "ui/TrayPins.h"

namespace tahoe {

// Окно трея под кнопкой-шевроном в строке меню: все значки области уведомлений в цвете,
// двумя разделами — «В строке меню» (закреплённые) и «Скрытые». Левый клик — как клик по значку
// на панели задач (приложение открывает своё окно или меню), правый — меню «Закрепить / Убрать».
class TrayPopup : public GlassPopup {
public:
    void setSources(TrayHost* tray, TrayPins* pins) {
        tray_ = tray;
        pins_ = pins;
    }
    // anchor — середина нижнего края кнопки-шеврона (экранные координаты)
    void open(POINT anchor, const MonitorInfo& monitor, Backdrop* backdrop);
    // Значки или закрепление поменялись: перестроить сетку (и размер окна, если оно открыто)
    void refresh();
    // Правый клик по значку: показать меню закрепления; point — экранная точка под значком
    std::function<void(const TrayIcon& icon, POINT point)> onContext;

    int count(bool pinned) const;
    // Самопроверка: центр ячейки i в разделе (координаты содержимого, pt)
    bool testCellCenter(bool pinned, int i, float& xPt, float& yPt) const;

protected:
    void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) override;
    void drawContent(ID2D1DeviceContext* d2d, float appear) override;
    std::vector<RECT> hitRects() override;
    void onMouse(UINT msg, POINT local) override;

private:
    struct Cell {
        std::wstring key;  // значок ищется по ключу: индексы в TrayHost сдвигаются при добавлении и удалении
        std::wstring name;
        uint64_t serial = 0;
        bool pinned = false;
        RectF rect;
    };
    struct Section {
        std::wstring title, empty;
        float top = 0, gridTop = 0, bottom = 0;
        bool pinned = false;
    };
    void build();
    RECT contentRectFor(POINT anchor) const;
    int cellAt(POINT p) const;
    const TrayIcon* iconFor(const Cell& c) const;
    ID2D1Bitmap* bitmapFor(const TrayIcon& icon);

    TrayHost* tray_ = nullptr;
    TrayPins* pins_ = nullptr;
    POINT anchor_{};
    Backdrop* openBackdrop_ = nullptr;
    std::vector<Cell> cells_;
    Section sections_[2];
    float width_ = 0, height_ = 0, footerTop_ = 0;
    int hover_ = -1, pressed_ = -1;
    std::map<uint64_t, ComPtr<ID2D1Bitmap>> bitmaps_; // по serial значка
    Font section_, footer_, empty_;
};

} // namespace tahoe
