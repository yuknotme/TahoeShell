#include "render/Surface.h"
#include "core/Log.h"

namespace tahoe {

bool Surface::create(Device& dev, HWND hwnd, UINT width, UINT height) {
    dev_ = &dev;
    hwnd_ = hwnd;
    width_ = std::max(1u, width);
    height_ = std::max(1u, height);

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

    if (FAILED(dev.dcomp->CreateTargetForHwnd(hwnd, TRUE, &target_))) return false;
    dev.dcomp->CreateVisual(&visual_);
    visual_->SetContent(swap_.Get());
    target_->SetRoot(visual_.Get());
    dev.dcomp->Commit();
    return createTargets();
}

void Surface::destroy() {
    releaseTargets();
    if (waitable_) CloseHandle(waitable_);
    waitable_ = nullptr;
    visual_.Reset();
    target_.Reset();
    swap_.Reset();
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
    width = std::max(1u, width);
    height = std::max(1u, height);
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

ID3D11RenderTargetView* Surface::beginFrame() {
    const float clear[4] = {0, 0, 0, 0};
    dev_->ctx->ClearRenderTargetView(rtv_.Get(), clear);
    return rtv_.Get();
}

void Surface::present() {
    // Present(0): не ждём vsync здесь — темп задаёт FrameClock (часы композитора).
    HRESULT hr = swap_->Present(0, 0);
    if (FAILED(hr)) TLOG("surface: Present failed 0x%08x", hr);
}

} // namespace tahoe
