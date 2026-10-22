#pragma once
#include "ui/ControlPainter.h"
#include "ui/GlassPopup.h"

namespace tahoe {

// Элемент управления «в руке», пока его тянут из галереи: настоящее стекло модуля и его содержимое под курсором,
// поверх всех окон и прозрачное для мыши (кнопку держит галерея, она и сообщает, куда отпустили)
class ControlGhost : public GlassPopup {
public:
    ControlGhost() { dismissOnOutsideClick = false; }
    void setControls(const Controls* c) { controls_ = c; }
    std::function<ID2D1Bitmap*()> artwork;
    // Курсор — в середине элемента (как держат элемент из галереи)
    void begin(ControlId id, ControlSize size, POINT screen, const MonitorInfo& monitor, Backdrop* backdrop, bool lightText);
    void moveTo(POINT screen);
    // animated = false — элемент лёг в Пункт управления и сам «приземляется» оттуда, где был «призрак»
    void end(bool animated = true) { hide(animated); }

protected:
    void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) override;
    void drawContent(ID2D1DeviceContext* d2d, float appear) override;
    std::vector<RECT> hitRects() override { return {}; }

private:
    const Controls* controls_ = nullptr;
    ControlId id_ = ControlId::None;
    ControlSize size_ = ControlSize::Small;
    float w_ = 0, h_ = 0;
    bool lightText_ = true;
};

} // namespace tahoe
