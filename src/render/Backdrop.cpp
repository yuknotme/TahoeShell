#include "render/Backdrop.h"
#include "core/Log.h"
#include "core/Stats.h"

#include <chrono>
#include <thread>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.Metadata.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <winrt/Windows.Security.Authorization.AppCapabilityAccess.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

namespace tahoe {

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wdx = winrt::Windows::Graphics::DirectX;

struct Backdrop::Impl {
    struct Region {
        RECT rect{};
        bool rectChanged = true;
        bool hasContent = false;
        ComPtr<ID3D11Texture2D> tex;
        ComPtr<ID3D11ShaderResourceView> srv;
        UINT w = 0, h = 0;
        std::function<void()> onChanged;
        // «Отпечаток» содержимого: уменьшенная копия (mip 2). Если не изменился — потребителей не будим.
        ComPtr<ID3D11Texture2D> sigStaging;
        std::vector<uint8_t> signature;
        // Часть области, изменения в которой важны (координаты области). Пусто — вся область.
        RECT watch{};
    };

    Device* dev = nullptr;
    HWND notify = nullptr;
    WPARAM tag = 0;
    wdx::Direct3D11::IDirect3DDevice winrtDevice{nullptr};
    wgc::GraphicsCaptureItem item{nullptr};
    wgc::Direct3D11CaptureFramePool pool{nullptr};
    wgc::GraphicsCaptureSession session{nullptr};
    winrt::event_token frameToken{};
    wgc::Direct3D11CaptureFrame current{nullptr};
    ComPtr<ID3D11Texture2D> currentTex;
    winrt::Windows::Graphics::SizeInt32 size{};
    std::atomic<bool> pending{false};
    bool dirtySupported = false;
    std::vector<Region> regions;

    bool ensureRegionTexture(Region& r) {
        UINT w = (UINT)std::max<LONG>(1, r.rect.right - r.rect.left);
        UINT h = (UINT)std::max<LONG>(1, r.rect.bottom - r.rect.top);
        if (r.tex && r.w == w && r.h == h) return true;
        D3D11_TEXTURE2D_DESC td{};
        td.Width = w;
        td.Height = h;
        td.MipLevels = 0; // полная цепочка mip — для размытия
        td.ArraySize = 1;
        td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        td.SampleDesc.Count = 1;
        td.Usage = D3D11_USAGE_DEFAULT;
        td.BindFlags = D3D11_BIND_SHADER_RESOURCE | D3D11_BIND_RENDER_TARGET;
        td.MiscFlags = D3D11_RESOURCE_MISC_GENERATE_MIPS;
        r.tex.Reset();
        r.srv.Reset();
        if (FAILED(dev->d3d->CreateTexture2D(&td, nullptr, &r.tex))) return false;
        if (FAILED(dev->d3d->CreateShaderResourceView(r.tex.Get(), nullptr, &r.srv))) return false;
        r.w = w;
        r.h = h;
        r.hasContent = false;
        return true;
    }

    // Возвращает true, если содержимое области действительно изменилось
    bool copyRegion(Region& r) {
        if (!currentTex || !ensureRegionTexture(r)) return false;
        D3D11_BOX box{};
        box.left = (UINT)std::clamp<LONG>(r.rect.left, 0, size.Width);
        box.top = (UINT)std::clamp<LONG>(r.rect.top, 0, size.Height);
        box.right = (UINT)std::clamp<LONG>(r.rect.right, 0, size.Width);
        box.bottom = (UINT)std::clamp<LONG>(r.rect.bottom, 0, size.Height);
        box.back = 1;
        if (box.right <= box.left || box.bottom <= box.top) return false;
        // Часть области может выходить за монитор — копируем видимую часть на своё место
        UINT dx = (UINT)((LONG)box.left - r.rect.left);
        UINT dy = (UINT)((LONG)box.top - r.rect.top);
        dev->ctx->CopySubresourceRegion(r.tex.Get(), 0, dx, dy, 0, currentTex.Get(), 0, &box);
        dev->ctx->GenerateMips(r.srv.Get());
        r.hasContent = true;
        return signatureChanged(r);
    }

    bool signatureChanged(Region& r) {
        const UINT level = 2;
        UINT w = std::max(1u, r.w >> level), h = std::max(1u, r.h >> level);
        D3D11_TEXTURE2D_DESC sd{};
        if (r.sigStaging) r.sigStaging->GetDesc(&sd);
        if (!r.sigStaging || sd.Width != w || sd.Height != h) {
            sd = {};
            sd.Width = w;
            sd.Height = h;
            sd.MipLevels = 1;
            sd.ArraySize = 1;
            sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
            sd.SampleDesc.Count = 1;
            sd.Usage = D3D11_USAGE_STAGING;
            sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
            r.sigStaging.Reset();
            r.signature.clear();
            if (FAILED(dev->d3d->CreateTexture2D(&sd, nullptr, &r.sigStaging))) return true;
        }
        dev->ctx->CopySubresourceRegion(r.sigStaging.Get(), 0, 0, 0, 0, r.tex.Get(), level, nullptr);
        D3D11_MAPPED_SUBRESOURCE m{};
        if (FAILED(dev->ctx->Map(r.sigStaging.Get(), 0, D3D11_MAP_READ, 0, &m))) return true;
        // Сравниваем только «важную» часть
        RECT wr = IsRectEmpty(&r.watch) ? RECT{0, 0, (LONG)r.w, (LONG)r.h} : r.watch;
        UINT x0 = std::min(w - 1, (UINT)std::max<LONG>(0, wr.left) >> level), x1 = std::min(w, ((UINT)std::max<LONG>(0, wr.right) >> level) + 1);
        UINT y0 = std::min(h - 1, (UINT)std::max<LONG>(0, wr.top) >> level), y1 = std::min(h, ((UINT)std::max<LONG>(0, wr.bottom) >> level) + 1);
        std::vector<uint8_t> cur;
        cur.reserve((size_t)(x1 - x0) * (y1 - y0) * 4);
        for (UINT y = y0; y < y1; ++y) {
            const uint8_t* row = (const uint8_t*)m.pData + (size_t)y * m.RowPitch;
            cur.insert(cur.end(), row + x0 * 4, row + x1 * 4);
        }
        dev->ctx->Unmap(r.sigStaging.Get(), 0);
        bool changed = cur != r.signature;
        r.signature.swap(cur);
        return changed;
    }
};

Backdrop::Backdrop() : impl_(std::make_unique<Impl>()) {}
Backdrop::~Backdrop() { stop(); }

bool Backdrop::start(Device& dev, HMONITOR monitor, HWND notifyWindow, WPARAM tag, int minIntervalMs) {
    auto& s = *impl_;
    monitor_ = monitor;
    s.dev = &dev;
    s.notify = notifyWindow;
    s.tag = tag;
    try {
        if (!wgc::GraphicsCaptureSession::IsSupported()) {
            TLOG("backdrop: WGC not supported");
            return false;
        }
        // Разрешение на захват без жёлтой рамки. Блокирующий вызов — в MTA-потоке.
        std::thread([] {
            try {
                winrt::init_apartment(winrt::apartment_type::multi_threaded);
                auto status = wgc::GraphicsCaptureAccess::RequestAccessAsync(wgc::GraphicsCaptureAccessKind::Borderless).get();
                TLOG("backdrop: borderless access status %d", (int)status);
            } catch (...) {
                TLOG("backdrop: borderless access request failed");
            }
        }).join();

        winrt::com_ptr<::IInspectable> insp;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dev.dxgi.Get(), insp.put()));
        s.winrtDevice = insp.as<wdx::Direct3D11::IDirect3DDevice>();

        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        winrt::check_hresult(interop->CreateForMonitor(monitor, winrt::guid_of<wgc::GraphicsCaptureItem>(),
                                                       winrt::put_abi(s.item)));
        s.size = s.item.Size();
        s.pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(
            s.winrtDevice, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 3, s.size);
        s.session = s.pool.CreateCaptureSession(s.item);
        try { s.session.IsCursorCaptureEnabled(false); } catch (...) {}
        if (minIntervalMs > 0) {
            // Не чаще, чем нужно потребителям этого монитора (Windows 11 24H2+)
            try { s.session.MinUpdateInterval(std::chrono::milliseconds(minIntervalMs)); } catch (...) {}
        }
        try { s.session.IsBorderRequired(false); } catch (...) { TLOG("backdrop: border cannot be disabled"); }
        try {
            s.session.DirtyRegionMode(wgc::GraphicsCaptureDirtyRegionMode::ReportOnly);
            s.dirtySupported = true;
        } catch (...) {
            s.dirtySupported = false;
        }
        Impl* raw = impl_.get();
        s.frameToken = s.pool.FrameArrived([raw](auto&&, auto&&) {
            ++g_stats.captureFrames;
            if (!raw->pending.exchange(true)) PostMessageW(raw->notify, WM_APP_BACKDROP, raw->tag, 0);
        });
        s.session.StartCapture();
        TLOG("backdrop: capture started %dx%d dirty=%d", s.size.Width, s.size.Height, s.dirtySupported);
        return true;
    } catch (const winrt::hresult_error& e) {
        TLOG("backdrop: start failed 0x%08x %s", (unsigned)e.code(), narrow(e.message()).c_str());
        stop();
        return false;
    }
}

void Backdrop::stop() {
    auto& s = *impl_;
    try {
        if (s.pool) s.pool.FrameArrived(s.frameToken);
        if (s.current) s.current.Close();
        if (s.session) s.session.Close();
        if (s.pool) s.pool.Close();
    } catch (...) {}
    s.current = nullptr;
    s.currentTex.Reset();
    s.session = nullptr;
    s.pool = nullptr;
    s.item = nullptr;
}

bool Backdrop::active() const { return impl_->session != nullptr; }

int Backdrop::addRegion(std::function<void()> onChanged) {
    impl_->regions.emplace_back();
    impl_->regions.back().onChanged = std::move(onChanged);
    return (int)impl_->regions.size() - 1;
}

void Backdrop::setRegionRect(int region, const RECT& rc) {
    auto& r = impl_->regions[region];
    if (EqualRect(&r.rect, &rc)) return;
    r.rect = rc;
    r.rectChanged = true;
}

ID3D11ShaderResourceView* Backdrop::regionSrv(int region) const {
    auto& r = impl_->regions[region];
    return r.hasContent ? r.srv.Get() : nullptr;
}

ID3D11Texture2D* Backdrop::regionTexture(int region) const {
    auto& r = impl_->regions[region];
    return r.hasContent ? r.tex.Get() : nullptr;
}

float Backdrop::regionLuminance(int region) const {
    auto& r = impl_->regions[region];
    if (!r.hasContent || !r.tex) return -1;
    D3D11_TEXTURE2D_DESC d{};
    r.tex->GetDesc(&d);
    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = sd.Height = 1;
    sd.MipLevels = sd.ArraySize = 1;
    sd.Format = d.Format;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    auto* dev = impl_->dev;
    if (FAILED(dev->d3d->CreateTexture2D(&sd, nullptr, &staging))) return -1;
    dev->ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, r.tex.Get(), d.MipLevels - 1, nullptr);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(dev->ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return -1;
    const uint8_t* px = static_cast<const uint8_t*>(m.pData);
    float l = (0.0722f * px[0] + 0.7152f * px[1] + 0.2126f * px[2]) / 255.0f;
    dev->ctx->Unmap(staging.Get(), 0);
    return l;
}

void Backdrop::setRegionWatch(int region, const RECT& watch) {
    impl_->regions[region].watch = watch;
}

SIZE Backdrop::regionSize(int region) const {
    auto& r = impl_->regions[region];
    return SIZE{(LONG)r.w, (LONG)r.h};
}

uint32_t Backdrop::update() {
    auto& s = *impl_;
    if (!s.pool) return 0;
    s.pending = false;
    ++g_stats.backdropUpdates;
    uint32_t changed = 0;
    try {
        wgc::Direct3D11CaptureFrame latest{nullptr};
        while (auto f = s.pool.TryGetNextFrame()) {
            if (latest) latest.Close();
            latest = f;
        }
        std::vector<RECT> dirty;
        bool allDirty = false;
        if (latest) {
            if (s.current) s.current.Close();
            s.current = latest;
            s.currentTex.Reset();
            auto access = latest.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            winrt::check_hresult(access->GetInterface(IID_PPV_ARGS(s.currentTex.GetAddressOf())));
            auto contentSize = latest.ContentSize();
            if (contentSize.Width != s.size.Width || contentSize.Height != s.size.Height) {
                s.size = contentSize;
                s.pool.Recreate(s.winrtDevice, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 3, s.size);
                allDirty = true;
            }
            if (s.dirtySupported) {
                for (auto&& r : latest.DirtyRegions()) {
                    RECT d{r.X, r.Y, r.X + r.Width, r.Y + r.Height};
                    // Наши окна исключены из картинки захвата, но DWM всё равно отмечает их прямоугольник
                    // «грязным», когда мы перерисовываемся. Иначе — петля: кадр → захват → кадр…
                    // Области совпадают с нашими окнами, поэтому такой прямоугольник — это мы сами.
                    bool self = false;
                    for (auto& reg : s.regions)
                        if (!IsRectEmpty(&reg.rect) && EqualRect(&reg.rect, &d)) { self = true; break; }
                    if (!self) dirty.push_back(d);
                }
            } else {
                allDirty = true;
            }
        }
        for (size_t i = 0; i < s.regions.size(); ++i) {
            auto& r = s.regions[i];
            if (IsRectEmpty(&r.rect)) continue; // область выключена (например, закрытое меню)
            bool need = r.rectChanged || !r.hasContent || allDirty;
            if (!need && latest) {
                for (auto& d : dirty) {
                    RECT tmp;
                    RECT interest = r.rect;
                    if (!IsRectEmpty(&r.watch)) {
                        interest = r.watch;
                        OffsetRect(&interest, r.rect.left, r.rect.top);
                    }
                    if (IntersectRect(&tmp, &d, &interest)) { need = true; break; }
                }
            }
            if (need && s.currentTex) {
                bool contentChanged = s.copyRegion(r);
                ++g_stats.regionCopies;
                if (contentChanged || r.rectChanged) changed |= 1u << i;
                r.rectChanged = false;
            }
        }
    } catch (const winrt::hresult_error& e) {
        TLOG("backdrop: update failed 0x%08x", (unsigned)e.code());
    }
    for (size_t i = 0; i < s.regions.size(); ++i)
        if ((changed & (1u << i)) && s.regions[i].onChanged) s.regions[i].onChanged();
    return changed;
}

} // namespace tahoe
