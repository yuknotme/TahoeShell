#pragma once
#include "render/Device.h"

namespace tahoe {

// Слой окна в DirectComposition (каркас окна-приложения, docs/architecture.md → «Каркас окна-приложения» → «Слои»): свой
// визуал (его кладут под визуал окна — Surface::visual) и своя поверхность композитора. Рисуют в свою текстуру (D3D и
// D2D, как у Surface — её же читает самопроверка), композитору уходят только изменённые прямоугольники (BeginDraw с
// прямоугольником: остальное в поверхности остаётся). Сдвиг и обрезка визуала — без перерисовки. Commit — общий, в конце
// кадра (Device::deferCommit), как у всех окон устройства
class LayerSurface {
public:
    LayerSurface() = default;
    LayerSurface(const LayerSurface&) = delete;
    LayerSurface& operator=(const LayerSurface&) = delete;
    ~LayerSurface() { destroy(); }

    // Текстура и поверхность этого размера (не меньше 1 × 1); тот же размер — ничего. Новая поверхность — пустая: первый
    // deliver отдаёт её целиком
    bool ensure(Device& dev, UINT w, UINT h);
    void destroy();
    bool ready() const { return comp_ != nullptr; }
    UINT width() const { return w_; }
    UINT height() const { return h_; }
    ID2D1Bitmap1* target() const { return target_.Get(); }
    ID3D11Texture2D* texture() const { return tex_.Get(); }
    IDCompositionVisual* visual() const { return visual_.Get(); }
    // Текстура → поверхность композитора: прямоугольник r (nullptr — вся; у новой поверхности — всегда вся)
    bool deliver(const RECT* r = nullptr);

private:
    Device* dev_ = nullptr;
    UINT w_ = 0, h_ = 0;
    ComPtr<ID3D11Texture2D> tex_;
    ComPtr<ID2D1Bitmap1> target_;
    ComPtr<IDCompositionSurface> comp_;
    ComPtr<IDCompositionVisual> visual_;
    bool fresh_ = true; // поверхность ещё ни разу не получила картинку — визуалу её отдать с первым deliver
};

} // namespace tahoe
