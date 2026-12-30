#include "platform/ScreenFreeze.h"
#include "platform/OnExit.h"
#include "platform/RecordLimits.h"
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
    if (!item) return false;
    const auto size=item.Size();
    if (!recording::validFrame(size.Width,size.Height) ||
        size.Width!=out.rect.right-out.rect.left || size.Height!=out.rect.bottom-out.rect.top) return false;
    auto pool=wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(device,wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized,1,size);
    if (!pool) return false;
    auto session = pool.CreateCaptureSession(item);
    if (!session) return false;
    try { session.IsCursorCaptureEnabled(cursor); } catch (...) {}
    try { session.IsBorderRequired(false); } catch (...) {}
    auto arrived=std::make_shared<winrt::handle>(CreateEventW(nullptr,FALSE,FALSE,nullptr));
    if (!*arrived) return false;
    auto token = pool.FrameArrived([arrived](auto&&, auto&&) { SetEvent(arrived->get()); });
    OnExit closePool([&] { pool.Close(); });
    OnExit closeSession([&] { session.Close(); });
    OnExit unsubscribe([&] { pool.FrameArrived(token); });
    session.StartCapture();
    bool ok = false;
    if (WaitForSingleObject(arrived->get(), 1500) == WAIT_OBJECT_0) {
        if (auto frame = pool.TryGetNextFrame()) {
            auto surface=frame.Surface();
            if (!surface) return false;
            auto access = surface.as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            ComPtr<ID3D11Texture2D> tex;
            if (access && SUCCEEDED(access->GetInterface(IID_PPV_ARGS(&tex))) && tex) {
                auto content=frame.ContentSize();
                if (content.Width!=size.Width || content.Height!=size.Height) return false;
                D3D11_TEXTURE2D_DESC d{};
                tex->GetDesc(&d);
                if (!d.Width || !d.Height || uint64_t(d.Width)*d.Height>48'000'000 ||
                    d.Width!=UINT(size.Width) || d.Height!=UINT(size.Height)) return false;
                d.MipLevels = d.ArraySize = 1;
                d.Usage = D3D11_USAGE_STAGING;
                d.BindFlags = 0;
                d.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
                d.MiscFlags = 0;
                ComPtr<ID3D11Texture2D> staging;
                if (SUCCEEDED(d3d->CreateTexture2D(&d, nullptr, &staging))) {
                    out.bgra.resize((size_t)d.Width * d.Height * 4);
                    ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, tex.Get(), 0, nullptr);
                    D3D11_MAPPED_SUBRESOURCE m{};
                    if (SUCCEEDED(ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) {
                        out.width = d.Width;
                        out.height = d.Height;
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
    return ok;
}

} // namespace

std::vector<FrozenScreen> freezeScreens(const std::vector<std::pair<HMONITOR,RECT>>& monitors,bool cursor) {
        std::vector<FrozenScreen> result;
        uint64_t pixels=0;
        for (auto& [mon,r]:monitors) {
            if (!mon || r.right<=r.left || r.bottom<=r.top) return {};
            pixels+=uint64_t(r.right-r.left)*(r.bottom-r.top);
            if (pixels>64'000'000) return {};
        }
        auto* frames=&result;
        const ULONGLONG t0 = GetTickCount64();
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
                    if (!insp) return {};
                    auto device = insp.as<wdx::Direct3D11::IDirect3DDevice>();
                    if (!device) return {};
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
        TLOG("screenshot: %zu of %zu monitors frozen in %llu ms", frames->size(), monitors.size(), GetTickCount64() - t0);
        return result;
}

bool cropFrozen(const std::vector<const FrozenScreen*>& frames, const RECT& want, float corner, std::vector<uint8_t>& bgra, UINT& w, UINT& h) {
    RECT all{}, r{};
    for (const FrozenScreen* f : frames) {
        if (!f || !f->width || !f->height || uint64_t(f->width)*f->height>48'000'000 ||
            f->bgra.size()<size_t(f->width)*f->height*4) return false;
        UnionRect(&all,&all,&f->rect);
    }
    if (!IntersectRect(&r, &want, &all)) return false;
    w = (UINT)(r.right - r.left);
    h = (UINT)(r.bottom - r.top);
    if (!w || !h || uint64_t(w)*h>64'000'000) return false;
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
        corner=std::min(corner,float(std::min(w,h))*.5f);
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
