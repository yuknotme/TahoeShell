#pragma once
#include "ui/GlassPopup.h"
#include "core/Shelf.h"
#include <array>

namespace tahoe {
class ShelfPad final: public GlassPopup {
public:
    ShelfPad(){dismissOnOutsideClick=false;activateOnShow=false;hideOnDeactivate=false;windowTitle=L"Полка";}
    void present(POINT cursor,const MonitorInfo& monitor,unsigned active,std::array<unsigned,shelf::boards> counts);
    unsigned at(POINT screen) const;
    void hover(POINT screen);
    void resetHover();
    RectF segment(unsigned i) const;
private:
    unsigned active_=0;
    int hot_=-1;
    std::array<unsigned,shelf::boards> counts_{};
    std::array<Spring,shelf::boards> emphasis_;
    void drawGlass(ID3D11RenderTargetView*,UINT,UINT,const BackdropView&,float) override {}
    void drawContent(ID2D1DeviceContext* d,float a) override;
    bool tickContent(double dt) override;
    std::vector<RECT> hitRects() override;
};
} // namespace tahoe
