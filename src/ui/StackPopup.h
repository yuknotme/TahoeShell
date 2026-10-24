#pragma once
#include "design/Design.h"
#include "platform/IconLoader.h"
#include "ui/GlassPopup.h"
#include "ui/SmoothScroll.h"

namespace tahoe {

// Стопка в виде «Сетки» (как папка «Загрузки» в Dock macOS): стеклянная панель над иконкой (у Dock слева и справа —
// сбоку от неё), свежие файлы первыми, превью, клик — открыть, колесо — прокрутка.
class StackPopup : public GlassPopup {
public:
    void setIconLoader(IconLoader* icons) { icons_ = icons; }
    // anchor — середина края иконки в Dock, обращённого от края экрана (экранные координаты): у Dock внизу — верхнего
    // sort — порядок файлов: "added" или пусто (свежие первыми), "name", "modified", "kind"
    void open(const std::wstring& folder, const std::wstring& title, POINT anchor, const MonitorInfo& monitor, Backdrop* backdrop,
              DockEdge edge = DockEdge::Bottom, const std::string& sort = {});
    bool onIconReady(uint64_t id, IconImage& image); // true — иконка наша
    int itemCount() const { return (int)items_.size(); }
    std::wstring itemName(int i) const { return i >= 0 && i < (int)items_.size() ? items_[i].name : std::wstring(); } // самопроверка

protected:
    void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) override;
    void drawContent(ID2D1DeviceContext* d2d, float appear) override;
    std::vector<RECT> hitRects() override;
    void onMouse(UINT msg, POINT local) override;
    bool tickContent(double dt) override { return scroll_.step(dt); }

private:
    struct Item {
        std::wstring path, name;
        uint64_t request = 0;
        ComPtr<ID2D1Bitmap> icon;
        RectF rect; // ячейка, без прокрутки
    };
    int itemAt(POINT p) const;
    RectF openButton() const;

    IconLoader* icons_ = nullptr;
    std::wstring folder_, title_;
    std::vector<Item> items_;
    float width_ = 0, height_ = 0, gridTop_ = 0, contentH_ = 0;
    SmoothScroll scroll_;
    int pressed_ = -1, hover_ = -1;
    bool buttonHover_ = false, buttonPressed_ = false;
    static constexpr wchar_t kOpenLabel[] = L"Открыть в Проводнике";
    bool lightText_ = true;
    ComPtr<IDWriteTextFormat> label_;
    Font header_, button_;
};

} // namespace tahoe
