#pragma once
#include "ui/GlassPopup.h"

namespace tahoe {

// Индикатор громкости Tahoe: стеклянная капсула под значком Пункта управления (не посреди экрана),
// название устройства, полоса с делениями. Исчезает через hudHold секунд после последнего изменения.
class VolumeHud : public GlassPopup {
public:
    VolumeHud() { dismissOnOutsideClick = false; }
    void showVolume(POINT anchorRightTop, const MonitorInfo& monitor, Backdrop* backdrop, float volume, bool muted,
                    const std::wstring& device);

protected:
    void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) override;
    void drawContent(ID2D1DeviceContext* d2d, float appear) override;
    std::vector<RECT> hitRects() override { return {}; }
    bool tickContent(double dt) override;

private:
    float volume_ = 0;
    bool muted_ = false;
    std::wstring device_;
    double shownFor_ = 0;
    bool lightText_ = true;
    ComPtr<IDWriteTextFormat> title_, glyph_;
};

} // namespace tahoe
