#pragma once
#include "ui/GlassPopup.h"
#include "ui/MenuModel.h"

namespace tahoe {

// Закреплённый снимок поверх всех окон [≈ Kadr «Закрепить»; у Mac такого нет — ближе всего «плавающее» окно Preview]:
// картинка со скруглёнными углами и тенью окна, тянется за любое место; колесо — масштаб (у курсора), Ctrl+колесо —
// прозрачность; наведение — «×» в углу; правая кнопка — меню (скопировать, разметка, масштаб, прозрачность, закрыть);
// Esc, Ctrl+W — закрыть, Ctrl+C — скопировать, двойной щелчок — открыть в «Разметке». Не больше 20 сразу (App)
class PinnedShot : public GlassPopup {
public:
    PinnedShot() {
        takesFocus = true;          // клавиши (Esc, Ctrl+C) — когда по нему щёлкнули
        hideOnDeactivate = false;   // остаётся, пока не закроют
        dismissOnOutsideClick = false;
        windowTitle = L"Закреплённый снимок";
    }
    // Картинка (BGRA, обычная альфа) — по центру монитора или в rect (экран, физические точки: где её сняли)
    void pin(std::vector<uint8_t> bgra, UINT w, UINT h, const MonitorInfo& monitor, Backdrop* backdrop, std::optional<RECT> at = std::nullopt);
    std::function<void(std::vector<uint8_t> bgra, UINT w, UINT h)> onCopy;
    std::function<void(std::vector<MenuItem>, POINT)> onMenu;
    std::function<void()> onClosed;
    float testZoom() const { return zoom_; }
    float testOpacity() const { return opacity_; }
    void testWheel(int delta, bool ctrl);
    void releaseIfClosed();
    bool testHasImage() const { return !pixels_.empty() || bitmap_.Get(); }

protected:
    void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) override;
    void drawContent(ID2D1DeviceContext* d2d, float appear) override;
    std::vector<RECT> hitRects() override;
    void onMouse(UINT msg, POINT local) override;
    bool onKeyMsg(UINT msg, WPARAM wp) override;
    bool tickContent(double dt) override;
    LPCWSTR cursorAt(POINT local) override;
    void onHide() override;
    void onRelocated(Backdrop*) override {
        if (w_) zoom_ = (float)(contentRect().right - contentRect().left) / w_;
    }
    void onCaptureLost() override;
    float shadowExtentPt() const override;

private:
    void setZoom(float z, POINT anchorScreen);
    void menu(POINT screen);
    RectF closeRect() const;
    std::vector<uint8_t> pixels_;
    UINT w_ = 0, h_ = 0;
    ComPtr<ID2D1Bitmap1> bitmap_;
    float zoom_ = 1, opacity_ = 1;
    float baseScale_ = 1;           // точка картинки → точка экрана при масштабе 100 %
    bool hover_ = false, dragging_ = false, closePressed_ = false;
    POINT dragFrom_{};
    ULONGLONG lastClick_ = 0;
    Spring hoverShow_{0};
    double labelLeft_ = 0;          // подпись «150 %» после колеса, с
};

} // namespace tahoe
