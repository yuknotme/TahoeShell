#include "render/Device.h"
#include "core/Log.h"

namespace tahoe {

void Device::trimIdle() {
    if (lost || !dxgi || !ctx) return;
    if (d2dDevice) d2dDevice->ClearResources();
    ctx->ClearState();
    ComPtr<IDXGIDevice3> trim;
    if (SUCCEEDED(dxgi.As(&trim))) trim->Trim();
}

void Device::reportLost(HRESULT hr) {
    if (lost) return;
    lost = true;
    TLOG("device: lost 0x%08x, reason 0x%08x", (unsigned)hr, d3d ? (unsigned)d3d->GetDeviceRemovedReason() : 0u);
    if (lostNotify) PostMessageW(lostNotify, WM_APP_DEVICELOST, 0, 0);
}

void Device::deferCommit() {
    std::lock_guard lock(dcompLock);
    if (!dcomp) return;
    if (!commitNotify) {
        dcomp->Commit();
        return;
    }
    commitPending = true;
    if (!commitPosted) commitPosted = PostMessageW(commitNotify, WM_APP_COMMIT, 0, 0) != FALSE;
}

void Device::flushCommit() {
    std::lock_guard lock(dcompLock);
    commitPosted = false;
    if (!commitPending || !dcomp) return;
    commitPending = false;
    dcomp->Commit();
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
    // Интерфейс должен успевать даже при нагрузке на GPU (игра, видео во весь экран)
    const HRESULT gpuPriority = dxgi->SetGPUThreadPriority(7);
    TLOG("device: %ls, GPU priority 7 — 0x%08x", adapterName.c_str(), (unsigned)gpuPriority);
    // [M] Очередь кадров устройства — по умолчанию 3 на всё устройство, а за один тик кадр отдают 4–6 окон (Dock каждого
    // монитора, строки меню, «Джинн»): Present ждал, пока GPU и композитор разберут прежние, — ровно 4.1 или 8.2 мс
    // (один-два кадра 240 Гц) посреди кадра, «Джинн» подлагивал (журнал «hitch:», 29.10.2026). Задержку каждого окна
    // держит его цепочка кадров (SetMaximumFrameLatency(1) и ожидание её готовности — Surface::ready)
    ComPtr<IDXGIDevice1> dxgi1;
    if (SUCCEEDED(dxgi.As(&dxgi1))) dxgi1->SetMaximumFrameLatency(16);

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
