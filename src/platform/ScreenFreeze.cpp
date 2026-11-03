#include "platform/ScreenFreeze.h"
#include "core/Log.h"

#include <d3d11.h>
#include <thread>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

namespace tahoe {

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wdx = winrt::Windows::Graphics::DirectX;

namespace {

// Первый кадр захвата монитора → память. [M] Первый кадр новой сессии составляется заново: окна, исключённые из захвата
// перед её запуском, в нём уже не видны (самопроверка island-capture)
bool grabMonitor(ID3D11Device* d3d, ID3D11DeviceContext* ctx, const wdx::Direct3D11::IDirect3DDevice& device, bool cursor, FrozenScreen& out) {
    auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
    wgc::GraphicsCaptureItem item{nullptr};
    winrt::check_hresult(interop->CreateForMonitor(out.monitor, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(item)));
    auto pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(device, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 1, item.Size());
    auto session = pool.CreateCaptureSession(item);
    try { session.IsCursorCaptureEnabled(cursor); } catch (...) {}
    try { session.IsBorderRequired(false); } catch (...) {}
    HANDLE arrived = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    auto token = pool.FrameArrived([arrived](auto&&, auto&&) { SetEvent(arrived); });
    session.StartCapture();
    bool ok = false;
    if (WaitForSingleObject(arrived, 1500) == WAIT_OBJECT_0) {
        if (auto frame = pool.TryGetNextFrame()) {
            auto access = frame.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            ComPtr<ID3D11Texture2D> tex;
            if (SUCCEEDED(access->GetInterface(IID_PPV_ARGS(&tex)))) {
                D3D11_TEXTURE2D_DESC d{};
                tex->GetDesc(&d);
                d.MipLevels = d.ArraySize = 1;
                d.Usage = D3D11_USAGE_STAGING;
                d.BindFlags = 0;
                d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                d.MiscFlags = 0;
                ComPtr<ID3D11Texture2D> staging;
                if (SUCCEEDED(d3d->CreateTexture2D(&d, nullptr, &staging))) {
                    ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, tex.Get(), 0, nullptr);
                    D3D11_MAPPED_SUBRESOURCE m{};
                    if (SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) {
                        out.width = d.Width;
                        out.height = d.Height;
                        out.bgra.resize((size_t)d.Width * d.Height * 4);
                        for (UINT y = 0; y < d.Height; ++y)
                            memcpy(out.bgra.data() + (size_t)y * d.Width * 4, (const uint8_t*)m.pData + (size_t)y * m.RowPitch, (size_t)d.Width * 4);
                        ctx->Unmap(staging.Get(), 0);
                        for (size_t i = 3; i < out.bgra.size(); i += 4) out.bgra[i] = 255;
                        ok = true;
                    }
                }
            }
            frame.Close();
        }
    }
    pool.FrameArrived(token);
    session.Close();
    pool.Close();
    CloseHandle(arrived);
    return ok;
}

} // namespace

void freezeScreens(std::vector<std::pair<HMONITOR, RECT>> monitors, bool cursor, HWND notify, UINT msg, WPARAM tag) {
    std::thread([monitors = std::move(monitors), cursor, notify, msg, tag] {
        SetThreadDescription(GetCurrentThread(), L"TahoeShell Screen Freeze");
        auto* frames = new std::vector<FrozenScreen>();
        const ULONGLONG t0 = GetTickCount64();
        winrt::init_apartment(winrt::apartment_type::multi_threaded);
        {
            ComPtr<ID3D11Device> d3d;
            ComPtr<ID3D11DeviceContext> ctx;
            ComPtr<IDXGIDevice> dxgi;
            if (SUCCEEDED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION, &d3d,
                                            nullptr, &ctx)) &&
                SUCCEEDED(d3d.As(&dxgi))) {
                try {
                    winrt::com_ptr<::IInspectable> insp;
                    winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), insp.put()));
                    auto device = insp.as<wdx::Direct3D11::IDirect3DDevice>();
                    for (const auto& [mon, rect] : monitors) {
                        FrozenScreen f;
                        f.monitor = mon;
                        f.rect = rect;
                        try {
                            if (grabMonitor(d3d.Get(), ctx.Get(), device, cursor, f)) frames->push_back(std::move(f));
                        } catch (const winrt::hresult_error& e) {
                            TLOG("screenshot: monitor capture failed 0x%08x", (unsigned)e.code());
                        }
                    }
                    device.Close();
                } catch (const winrt::hresult_error& e) {
                    TLOG("screenshot: capture device failed 0x%08x", (unsigned)e.code());
                }
            }
        }
        winrt::uninit_apartment();
        TLOG("screenshot: %zu of %zu monitors frozen in %llu ms", frames->size(), monitors.size(), GetTickCount64() - t0);
        if (!PostMessageW(notify, msg, tag, (LPARAM)frames)) delete frames;
    }).detach();
}

bool cropFrozen(const std::vector<const FrozenScreen*>& frames, const RECT& want, float corner, std::vector<uint8_t>& bgra, UINT& w, UINT& h) {
    RECT all{}, r{};
    for (const FrozenScreen* f : frames) UnionRect(&all, &all, &f->rect);
    if (!IntersectRect(&r, &want, &all)) return false;
    w = (UINT)(r.right - r.left);
    h = (UINT)(r.bottom - r.top);
    bgra.assign((size_t)w * h * 4, 0);
    for (const FrozenScreen* f : frames) {
        RECT part{};
        if (!IntersectRect(&part, &r, &f->rect)) continue;
        for (LONG y = part.top; y < part.bottom; ++y) {
            const size_t sx = (size_t)(part.left - f->rect.left), sy = (size_t)(y - f->rect.top);
            if (sy >= f->height || sx >= f->width) continue;
            const size_t n = std::min<size_t>((size_t)(part.right - part.left), f->width - sx);
            memcpy(bgra.data() + ((size_t)(y - r.top) * w + (size_t)(part.left - r.left)) * 4, f->bgra.data() + (sy * f->width + sx) * 4, n * 4);
        }
    }
    if (corner > 0.5f && EqualRect(&r, &want)) {
        const int n = (int)std::ceil(corner);
        for (int cy = 0; cy < n; ++cy)
            for (int cx = 0; cx < n; ++cx) {
                const float dx = corner - (cx + 0.5f), dy = corner - (cy + 0.5f);
                const float cover = std::clamp(corner - std::sqrt(dx * dx + dy * dy) + 0.5f, 0.0f, 1.0f);
                if (cover >= 1.0f) continue;
                const uint8_t a = (uint8_t)std::lround(cover * 255);
                const UINT xs[2] = {(UINT)cx, w - 1 - (UINT)cx}, ys[2] = {(UINT)cy, h - 1 - (UINT)cy};
                for (UINT yy : ys)
                    for (UINT xx : xs)
                        if (xx < w && yy < h) bgra[((size_t)yy * w + xx) * 4 + 3] = a;
            }
    }
    return true;
}

} // namespace tahoe
