#pragma once
#include "common.h"

namespace tahoe {

// Общие на всё приложение графические объекты: D3D11, D2D, DWrite, DirectComposition, WIC.
struct Device {
    ComPtr<ID3D11Device> d3d;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<IDXGIDevice> dxgi;
    ComPtr<IDXGIFactory2> dxgiFactory;
    ComPtr<ID2D1Factory1> d2dFactory;
    ComPtr<ID2D1Device> d2dDevice;
    ComPtr<ID2D1DeviceContext> d2d;
    ComPtr<IDWriteFactory> dwrite;
    ComPtr<IDCompositionDevice> dcomp;
    ComPtr<IWICImagingFactory> wic;
    std::wstring adapterName;
    HWND lostNotify = nullptr; // кому слать WM_APP_DEVICELOST
    bool lost = false;

    bool create();
    // Сброс или обновление видеодрайвера: Present вернул DEVICE_REMOVED/RESET — сообщить окну lostNotify (один раз)
    void reportLost(HRESULT hr);
};

} // namespace tahoe
