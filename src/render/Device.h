#pragma once
#include "common.h"

#include <mutex>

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
    void trimIdle(); // render thread, only between frames on suspend or memory pressure
    // Сброс или обновление видеодрайвера: Present вернул DEVICE_REMOVED/RESET — сообщить окну lostNotify (один раз)
    void reportLost(HRESULT hr);

    // Изменения окон на общем устройстве DirectComposition — одним Commit за кадр (render/Surface): каждый следующий Commit
    // за одно обновление экрана ждёт его, как и Present. Главный цикл отдаёт всё в конце кадра (flushCommit); commitNotify
    // получит WM_APP_COMMIT — на случай модального цикла, где главного нет. Без commitNotify — Commit сразу (окна других
    // процессов оболочки без своего цикла кадров)
    HWND commitNotify = nullptr;
    void deferCommit();
    void flushCommit();
    bool commitPending = false;
    bool commitPosted = false;
    // Вызовы общего устройства DirectComposition — по одному: «Джинн» показывает картинку окна и из потока-сторожа
    std::recursive_mutex dcompLock;
};

} // namespace tahoe
