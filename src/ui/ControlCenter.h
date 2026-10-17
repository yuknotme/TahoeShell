#pragma once
#include "platform/AudioService.h"
#include "platform/BrightnessService.h"
#include "platform/ConnectivityService.h"
#include "platform/MediaService.h"
#include "ui/GlassPopup.h"

namespace tahoe {

// Пункт управления Tahoe: сетка 4 колонки, каждый модуль — отдельное стекло прямо над обоями.
// Состав повторяет Tahoe; где у Mac нет аналога на Windows — ближайшее полезное действие Windows.
class ControlCenter : public GlassPopup {
public:
    struct Services {
        AudioService* audio = nullptr;
        BrightnessService* brightness = nullptr;
        ConnectivityService* net = nullptr;
        MediaService* media = nullptr;
    };
    std::function<void()> onEditControls;

    void setServices(const Services& s) { svc_ = s; }
    // anchorRightTop — правый верх (под значком Пункта управления), экранные координаты
    void open(POINT anchorRightTop, const MonitorInfo& monitor, Backdrop* backdrop);
    void mediaChanged();       // обложка/трек
    SIZE sizePt() const;

protected:
    void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float appear) override;
    void drawContent(ID2D1DeviceContext* d2d, float appear) override;
    std::vector<RECT> hitRects() override;
    void onMouse(UINT msg, POINT local) override;

private:
    enum class Id { WiFi, NowPlaying, Bluetooth, Project, Focus, Screenshot, Overview, Display, Sound, Dark, Calculator, Timer, Settings, Edit };
    enum class Kind { Tile, Circle, Square, Slider, Button };
    struct Module {
        Id id;
        Kind kind;
        RectF rect; // px, координаты содержимого (без анимации)
    };
    void buildLayout();
    RectF animated(const RectF& r, float appear) const;
    float radiusOf(const Module& m) const;
    int moduleAt(POINT p) const;
    void activate(Id id, POINT p);
    void setSlider(Id id, POINT p);
    bool isOn(Id id) const;
    void ensureFormats();
    void drawGlyph(ID2D1DeviceContext* d2d, const wchar_t* glyph, RectF r, float sizePt, D2D1_COLOR_F c);
    void drawText(ID2D1DeviceContext* d2d, const std::wstring& s, IDWriteTextFormat* f, RectF r, D2D1_COLOR_F c);
    void decodeArtwork();

    Services svc_;
    std::vector<Module> modules_;
    float width_ = 0, height_ = 0;
    bool lightText_ = true;      // белый текст (над тёмным фоном)
    int pressed_ = -1;
    Id dragSlider_ = Id::Edit;
    bool dragging_ = false;
    ComPtr<IDWriteTextFormat> title_, subtitle_, glyph_, glyphSmall_, button_;
    float formatScale_ = 0;
    ComPtr<ID2D1Bitmap> artwork_;
    uint64_t artworkSerial_ = 0;
};

} // namespace tahoe
