#include "render/Device.h"
#include "core/Log.h"

namespace tahoe {

void Device::reportLost(HRESULT hr) {
    if (lost) return;
    lost = true;
    TLOG("device: lost 0x%08x, reason 0x%08x", (unsigned)hr, d3d ? (unsigned)d3d->GetDeviceRemovedReason() : 0u);
    if (lostNotify) PostMessageW(lostNotify, WM_APP_DEVICELOST, 0, 0);
}

bool Device::create() {
    UINT flags = D3D11_CREATE_DEVICE_BGRA_SUPPORT;
#ifdef _DEBUG
    flags |= D3D11_CREATE_DEVICE_DEBUG;
#endif
    const D3D_FEATURE_LEVEL levels[] = {D3D_FEATURE_LEVEL_11_1, D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1};
    HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, (UINT)std::size(levels),
                                   D3D11_SDK_VERSION, &d3d, nullptr, &ctx);
#ifdef _DEBUG
    if (FAILED(hr)) {
        flags &= ~D3D11_CREATE_DEVICE_DEBUG;
        hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, flags, levels, (UINT)std::size(levels),
                               D3D11_SDK_VERSION, &d3d, nullptr, &ctx);
    }
#endif
    if (FAILED(hr)) {
        TLOG("device: D3D11CreateDevice failed 0x%08x", hr);
        return false;
    }
    // Кадры захвата приходят из пула потоков WGC — защищаем контекст.
    ComPtr<ID3D11Multithread> mt;
    if (SUCCEEDED(ctx.As(&mt))) mt->SetMultithreadProtected(TRUE);

    d3d.As(&dxgi);
    ComPtr<IDXGIAdapter> adapter;
    dxgi->GetAdapter(&adapter);
    DXGI_ADAPTER_DESC desc{};
    adapter->GetDesc(&desc);
    adapterName = desc.Description;
    adapter->GetParent(IID_PPV_ARGS(&dxgiFactory));
    dxgi->SetGPUThreadPriority(7); // интерфейс должен успевать даже при нагрузке на GPU

    D2D1_FACTORY_OPTIONS opts{};
    hr = D2D1CreateFactory(D2D1_FACTORY_TYPE_MULTI_THREADED, __uuidof(ID2D1Factory1), &opts,
                           reinterpret_cast<void**>(d2dFactory.GetAddressOf()));
    if (FAILED(hr)) return false;
    if (FAILED(d2dFactory->CreateDevice(dxgi.Get(), &d2dDevice))) return false;
    if (FAILED(d2dDevice->CreateDeviceContext(D2D1_DEVICE_CONTEXT_OPTIONS_NONE, &d2d))) return false;
    d2d->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE); // прозрачный фон → только grayscale

    if (FAILED(DWriteCreateFactory(DWRITE_FACTORY_TYPE_SHARED, __uuidof(IDWriteFactory),
                                   reinterpret_cast<IUnknown**>(dwrite.GetAddressOf()))))
        return false;
    if (FAILED(DCompositionCreateDevice(dxgi.Get(), IID_PPV_ARGS(&dcomp)))) return false;
    CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic));
    TLOG("device: %s", narrow(adapterName).c_str());
    return true;
}

} // namespace tahoe
