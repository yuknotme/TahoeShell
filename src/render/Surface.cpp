#include "render/Surface.h"
#include "core/Log.h"

namespace tahoe {

bool Surface::create(Device& dev, HWND hwnd, UINT width, UINT height, bool ownComposition) {
    dev_ = &dev;
    hwnd_ = hwnd;
    width_ = wantW_ = std::max(1u, width);
    height_ = wantH_ = std::max(1u, height);

    DXGI_SWAP_CHAIN_DESC1 desc{};
    desc.Width = width_;
    desc.Height = height_;
    desc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    desc.SampleDesc.Count = 1;
    desc.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
    desc.BufferCount = 2;
    desc.SwapEffect = DXGI_SWAP_EFFECT_FLIP_SEQUENTIAL;
    desc.AlphaMode = DXGI_ALPHA_MODE_PREMULTIPLIED;
    desc.Flags = DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
    ComPtr<IDXGISwapChain1> sc;
    HRESULT hr = dev.dxgiFactory->CreateSwapChainForComposition(dev.d3d.Get(), &desc, nullptr, &sc);
    if (FAILED(hr)) {
        TLOG("surface: CreateSwapChainForComposition failed 0x%08x", hr);
        return false;
    }
    sc.As(&swap_);
    swap_->SetMaximumFrameLatency(1); // минимальная задержка: максимум один кадр в очереди
    waitable_ = swap_->GetFrameLatencyWaitableObject();

    dcomp_ = dev.dcomp;
    if (ownComposition && FAILED(DCompositionCreateDevice(dev.dxgi.Get(), IID_PPV_ARGS(dcomp_.ReleaseAndGetAddressOf())))) return false;
    {
        std::lock_guard lock(dcompLock_);
        if (FAILED(dcomp_->CreateTargetForHwnd(hwnd, TRUE, &target_))) return false;
        dcomp_->CreateVisual(&visual_);
        visual_->SetContent(swap_.Get());
        target_->SetRoot(visual_.Get());
        dcomp_->Commit();
    }
    return createTargets();
}

void Surface::destroy() {
    releaseTargets();
    if (waitable_) CloseHandle(waitable_);
    waitable_ = nullptr;
    std::lock_guard lock(dcompLock_);
    mirror_.Reset();
    mirrorTarget_.Reset();
    mirrorOn_ = false;
    visual_.Reset();
    target_.Reset();
    swap_.Reset();
    dcomp_.Reset();
}

bool Surface::createTargets() {
    ComPtr<ID3D11Texture2D> buffer;
    if (FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(&buffer)))) return false;
    if (FAILED(dev_->d3d->CreateRenderTargetView(buffer.Get(), nullptr, &rtv_))) return false;
    ComPtr<IDXGISurface> surf;
    buffer.As(&surf);
    D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET | D2D1_BITMAP_OPTIONS_CANNOT_DRAW,
        D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    return SUCCEEDED(dev_->d2d->CreateBitmapFromDxgiSurface(surf.Get(), &props, &d2dTarget_));
}

void Surface::releaseTargets() {
    rtv_.Reset();
    d2dTarget_.Reset();
    if (dev_) {
        dev_->d2d->SetTarget(nullptr);
        dev_->ctx->OMSetRenderTargets(0, nullptr, nullptr);
        dev_->ctx->Flush();
    }
}

bool Surface::resize(UINT width, UINT height) {
    wantW_ = std::max(1u, width);
    wantH_ = std::max(1u, height);
    return applySize();
}

bool Surface::reserve(UINT width, UINT height) {
    reserveW_ = width;
    reserveH_ = height;
    return wantW_ ? applySize() : true;
}

bool Surface::applySize() {
    const UINT width = std::max(wantW_, reserveW_), height = std::max(wantH_, reserveH_);
    if (width == width_ && height == height_) return true;
    releaseTargets();
    width_ = width;
    height_ = height;
    HRESULT hr = swap_->ResizeBuffers(0, width_, height_, DXGI_FORMAT_UNKNOWN,
                                      DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT);
    if (FAILED(hr)) {
        TLOG("surface: ResizeBuffers failed 0x%08x", hr);
        return false;
    }
    return createTargets();
}

bool Surface::ready() {
    return !waitable_ || WaitForSingleObject(waitable_, 0) == WAIT_OBJECT_0;
}

bool Surface::waitReady(DWORD ms) {
    return !waitable_ || WaitForSingleObject(waitable_, ms) == WAIT_OBJECT_0;
}

ID3D11RenderTargetView* Surface::beginFrame() {
    finished_ = false;
    const float clear[4] = {0, 0, 0, 0};
    dev_->ctx->ClearRenderTargetView(rtv_.Get(), clear);
    return rtv_.Get();
}

void Surface::setOffset(float x, float y) {
    std::lock_guard lock(dcompLock_);
    if (!visual_ || !dcomp_) return;
    visual_->SetOffsetX(x);
    visual_->SetOffsetY(y);
    dcomp_->Commit();
}

void Surface::setContentVisible(bool on) {
    std::lock_guard lock(dcompLock_);
    if (!visual_ || !dcomp_) return;
    const bool dropMirror = on && mirrorOn_ && mirror_;
    if (on == contentVisible_ && !dropMirror) return;
    contentVisible_ = on;
    if (on) visual_->SetClip(static_cast<IDCompositionClip*>(nullptr));
    else visual_->SetClip(D2D_RECT_F{0, 0, 0, 0});
    if (dropMirror) {
        mirror_->SetClip(D2D_RECT_F{0, 0, 0, 0});
        mirrorOn_ = false;
    }
    dcomp_->Commit();
}

bool Surface::addMirror(HWND hwnd) {
    std::lock_guard lock(dcompLock_);
    if (mirror_) return true;
    if (!dcomp_ || !swap_ || FAILED(dcomp_->CreateTargetForHwnd(hwnd, TRUE, &mirrorTarget_))) return false;
    if (FAILED(dcomp_->CreateVisual(&mirror_))) {
        mirrorTarget_.Reset();
        return false;
    }
    mirror_->SetContent(swap_.Get());
    mirror_->SetClip(D2D_RECT_F{0, 0, 0, 0});
    mirrorTarget_->SetRoot(mirror_.Get());
    mirrorOn_ = false;
    return SUCCEEDED(dcomp_->Commit());
}

void Surface::setMirror(bool on, float offsetX, float offsetY) {
    std::lock_guard lock(dcompLock_);
    if (!mirror_ || !dcomp_ || (!on && !mirrorOn_)) return;
    if (on) {
        mirror_->SetOffsetX(offsetX);
        mirror_->SetOffsetY(offsetY);
        mirror_->SetClip(static_cast<IDCompositionClip*>(nullptr));
    } else {
        mirror_->SetClip(D2D_RECT_F{0, 0, 0, 0});
    }
    mirrorOn_ = on;
    dcomp_->Commit();
}

void Surface::finish() {
    if (finished_ || !cm_) return;
    finished_ = true;
    // Копия кадра → эффект (sRGB → профиль монитора) → обратно в тот же буфер с заменой пикселей
    ComPtr<ID3D11Texture2D> back;
    if (FAILED(swap_->GetBuffer(0, IID_PPV_ARGS(&back)))) return;
    D3D11_TEXTURE2D_DESC d{};
    back->GetDesc(&d);
    D3D11_TEXTURE2D_DESC cd{};
    if (cmTex_) cmTex_->GetDesc(&cd);
    if (!cmTex_ || cd.Width != d.Width || cd.Height != d.Height) {
        cmTex_.Reset();
        cmBitmap_.Reset();
        D3D11_TEXTURE2D_DESC td = d;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        td.MiscFlags = 0;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.CPUAccessFlags = 0;
        if (FAILED(dev_->d3d->CreateTexture2D(&td, nullptr, &cmTex_))) return;
        ComPtr<IDXGISurface> surf;
        cmTex_.As(&surf);
        const D2D1_BITMAP_PROPERTIES1 props =
            D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(dev_->d2d->CreateBitmapFromDxgiSurface(surf.Get(), &props, &cmBitmap_))) {
            cmTex_.Reset();
            return;
        }
    }
    dev_->ctx->CopyResource(cmTex_.Get(), back.Get());
    auto* d2d = dev_->d2d.Get();
    d2d->SetTarget(d2dTarget_.Get());
    d2d->BeginDraw();
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    cm_->SetInput(0, cmBitmap_.Get());
    d2d->DrawImage(cm_.Get(), D2D1::Point2F(0, 0), D2D1::RectF(0, 0, (float)d.Width, (float)d.Height), D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR,
                   D2D1_COMPOSITE_MODE_SOURCE_COPY);
    d2d->EndDraw();
    d2d->SetTarget(nullptr);
    cm_->SetInput(0, nullptr);
}

void Surface::present() {
    finish();
    // Present(0): не ждём vsync здесь — темп задаёт FrameClock (часы композитора).
    HRESULT hr = swap_->Present(0, 0);
    if (hr == DXGI_ERROR_DEVICE_REMOVED || hr == DXGI_ERROR_DEVICE_RESET) dev_->reportLost(hr);
    else if (FAILED(hr)) TLOG("surface: Present failed 0x%08x", hr);
}

} // namespace tahoe
