// Снимок монитора через Windows.Graphics.Capture — как у «Ножниц»: на нём и окна DirectComposition (панели
// TahoeShell), которые GDI-снимок экрана (CopyFromScreen) пропускает. Для проверки картинки «как видит пользователь».
//   TahoeShell.exe --grab-screen <файл.png>
#include "core/Log.h"
#include "render/Device.h"
#include "render/Snapshot.h"

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

namespace tahoe {

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wdx = winrt::Windows::Graphics::DirectX;

int runScreenGrab(const std::wstring& out) {
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    Device dev;
    if (!dev.create()) return 2;
    try {
        winrt::com_ptr<::IInspectable> insp;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dev.dxgi.Get(), insp.put()));
        auto device = insp.as<wdx::Direct3D11::IDirect3DDevice>();
        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        wgc::GraphicsCaptureItem item{nullptr};
        HMONITOR mon = MonitorFromPoint(POINT{0, 0}, MONITOR_DEFAULTTOPRIMARY);
        winrt::check_hresult(interop->CreateForMonitor(mon, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item)));
        auto pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(device, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2,
                                                                       item.Size());
        auto session = pool.CreateCaptureSession(item);
        try { session.IsCursorCaptureEnabled(false); } catch (...) {}
        try { session.IsBorderRequired(false); } catch (...) {}
        HANDLE arrived = CreateEventW(nullptr, FALSE, FALSE, nullptr);
        auto token = pool.FrameArrived([arrived](auto&&, auto&&) { SetEvent(arrived); });
        session.StartCapture();
        // Первый кадр приходит сразу; ждём ещё немного — берём самый свежий
        bool got = WaitForSingleObject(arrived, 3000) == WAIT_OBJECT_0;
        Sleep(250);
        wgc::Direct3D11CaptureFrame latest{nullptr};
        while (auto f = pool.TryGetNextFrame()) {
            if (latest) latest.Close();
            latest = f;
        }
        bool ok = false;
        if (got && latest) {
            auto access = latest.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            ComPtr<ID3D11Texture2D> tex;
            winrt::check_hresult(access->GetInterface(IID_PPV_ARGS(&tex)));
            ok = saveTexturePng(dev, tex.Get(), out);
            latest.Close();
        }
        pool.FrameArrived(token);
        session.Close();
        pool.Close();
        CloseHandle(arrived);
        return ok ? 0 : 4;
    } catch (const winrt::hresult_error& e) {
        fwprintf(stderr, L"grab-screen: 0x%08x\n", (unsigned)e.code());
        return 3;
    }
}

} // namespace tahoe
