// Слой окна в DirectComposition (render/LayerSurface.h)
#include "render/LayerSurface.h"
#include "core/Log.h"

namespace tahoe {

bool LayerSurface::ensure(Device& dev, UINT w, UINT h) {
    w = std::clamp<UINT>(w, 1u, D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION);
    h = std::clamp<UINT>(h, 1u, D3D11_REQ_TEXTURE2D_U_OR_V_DIMENSION);
    if (comp_ && dev_ == &dev && w == w_ && h == h_) return true;
    dev_ = &dev;
    tex_.Reset();
    target_.Reset();
    D3D11_TEXTURE2D_DESC td{};
    td.Width = w;
    td.Height = h;
    td.MipLevels = td.ArraySize = 1;
    td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    td.SampleDesc.Count = 1;
    td.Usage = D3D11_USAGE_DEFAULT;
    td.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
    ComPtr<IDXGISurface> surf;
    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET,
                                                                  D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(dev.d3d->CreateTexture2D(&td, nullptr, &tex_)) || FAILED(tex_.As(&surf)) ||
        FAILED(dev.d2d->CreateBitmapFromDxgiSurface(surf.Get(), &props, &target_))) {
        TLOG("layer: texture %ux%u failed", w, h);
        tex_.Reset();
        target_.Reset();
        comp_.Reset();
        return false;
    }
    std::lock_guard lock(dev.dcompLock);
    ComPtr<IDCompositionSurface> next;
    const HRESULT hr = dev.dcomp ? dev.dcomp->CreateSurface(w, h, DXGI_FORMAT_B8G8R8A8_UNORM, DXGI_ALPHA_MODE_PREMULTIPLIED, &next) : E_POINTER;
    if (FAILED(hr)) {
        TLOG("layer: CreateSurface %ux%u failed 0x%08x", w, h, (unsigned)hr);
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) dev.reportLost(hr);
        comp_.Reset();
        return false;
    }
    if (!visual_ && FAILED(dev.dcomp->CreateVisual(&visual_))) return false;
    comp_ = next;
    fresh_ = true;
    w_ = w;
    h_ = h;
    return true;
}

void LayerSurface::destroy() {
    tex_.Reset();
    target_.Reset();
    if (dev_) {
        std::lock_guard lock(dev_->dcompLock);
        comp_.Reset();
        visual_.Reset();
    } else {
        comp_.Reset();
        visual_.Reset();
    }
    w_ = h_ = 0;
}

bool LayerSurface::deliver(const RECT* r) {
    if (!comp_ || !tex_ || !dev_) return false;
    RECT all{0, 0, (LONG)w_, (LONG)h_};
    RECT rc = r && !fresh_ ? *r : all;
    IntersectRect(&rc, &rc, &all);
    if (IsRectEmpty(&rc)) return true;
    std::lock_guard lock(dev_->dcompLock);
    ComPtr<ID3D11Texture2D> dst;
    POINT at{};
    const HRESULT hr = comp_->BeginDraw(&rc, IID_PPV_ARGS(&dst), &at);
    if (FAILED(hr)) {
        if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) dev_->reportLost(hr);
        return false;
    }
    // at — где в общей текстуре композитора лежит начало прямоугольника rc
    const D3D11_BOX box{(UINT)rc.left, (UINT)rc.top, 0, (UINT)rc.right, (UINT)rc.bottom, 1};
    dev_->ctx->CopySubresourceRegion(dst.Get(), 0, (UINT)at.x, (UINT)at.y, 0, tex_.Get(), 0, &box);
    comp_->EndDraw();
    if (fresh_) {
        visual_->SetContent(comp_.Get());
        fresh_ = false;
    }
    dev_->deferCommit();
    return true;
}

} // namespace tahoe
