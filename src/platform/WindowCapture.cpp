#include "platform/WindowCapture.h"
#include "core/Log.h"
#include "core/Stats.h"

#include <chrono>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Graphics.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

namespace tahoe {

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wdx = winrt::Windows::Graphics::DirectX;

struct WindowCapture::Impl {
    Device* dev = nullptr;
    wdx::Direct3D11::IDirect3DDevice winrtDevice{nullptr};
    wgc::GraphicsCaptureItem item{nullptr};
    wgc::Direct3D11CaptureFramePool pool{nullptr};
    wgc::GraphicsCaptureSession session{nullptr};
    winrt::event_token frameToken{};
    wgc::Direct3D11CaptureFrame current{nullptr};
    ComPtr<ID3D11Texture2D> currentTex;
    winrt::Windows::Graphics::SizeInt32 size{};
    std::atomic<bool> pending{false};
    HWND notify = nullptr;
    WPARAM tag = 0;
    bool dirtySupported = false;
};

WindowCapture::WindowCapture() : impl_(std::make_unique<Impl>()) {}
WindowCapture::~WindowCapture() { stop(); }

bool WindowCapture::start(Device& dev, HWND hwnd, HWND notify, WPARAM tag, int minIntervalMs) {
    auto& s = *impl_;
    hwnd_ = hwnd;
    s.dev = &dev;
    s.notify = notify;
    s.tag = tag;
    try {
        winrt::com_ptr<::IInspectable> insp;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dev.dxgi.Get(), insp.put()));
        s.winrtDevice = insp.as<wdx::Direct3D11::IDirect3DDevice>();
        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        winrt::check_hresult(interop->CreateForWindow(hwnd, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(s.item)));
        s.size = s.item.Size();
        if (s.size.Width <= 0 || s.size.Height <= 0) return false;
        s.pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(s.winrtDevice, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2,
                                                                       s.size);
        s.session = s.pool.CreateCaptureSession(s.item);
        try { s.session.IsCursorCaptureEnabled(false); } catch (...) {}
        try { s.session.IsBorderRequired(false); } catch (...) {}
        if (minIntervalMs > 0) {
            try { s.session.MinUpdateInterval(std::chrono::milliseconds(minIntervalMs)); } catch (...) {}
        }
        try {
            // Windows 11 24H2+: кадр сообщает, что именно в окне изменилось — перерисовываем стекло, только
            // если изменение попало под панель
            s.session.DirtyRegionMode(wgc::GraphicsCaptureDirtyRegionMode::ReportOnly);
            s.dirtySupported = true;
        } catch (...) {
            s.dirtySupported = false;
        }
        Impl* raw = impl_.get();
        s.frameToken = s.pool.FrameArrived([raw](auto&&, auto&&) {
            ++g_stats.captureFrames;
            if (!raw->pending.exchange(true)) PostMessageW(raw->notify, WM_APP_WINCAPTURE, raw->tag, 0);
        });
        s.session.StartCapture();
        return true;
    } catch (const winrt::hresult_error& e) {
        TLOG("wincapture: start %p failed 0x%08x", (void*)hwnd, (unsigned)e.code());
        stop();
        return false;
    }
}

void WindowCapture::stop() {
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

bool WindowCapture::fetch() {
    auto& s = *impl_;
    if (!s.pool) return false;
    s.pending = false;
    try {
        wgc::Direct3D11CaptureFrame latest{nullptr};
        RECT origin{};
        GetWindowRect(hwnd_, &origin);
        while (auto f = s.pool.TryGetNextFrame()) {
            if (latest) latest.Close();
            latest = f;
            if (s.dirtySupported) {
                try {
                    for (auto&& d : f.DirtyRegions())
                        dirty_.push_back(RECT{origin.left + d.X, origin.top + d.Y, origin.left + d.X + d.Width, origin.top + d.Y + d.Height});
                } catch (...) {
                    allDirty_ = true;
                }
            } else {
                allDirty_ = true;
            }
        }
        if (!latest) return false;
        if (s.current) s.current.Close();
        s.current = latest;
        s.currentTex.Reset();
        auto access = latest.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
        winrt::check_hresult(access->GetInterface(IID_PPV_ARGS(s.currentTex.GetAddressOf())));
        auto contentSize = latest.ContentSize();
        if (contentSize.Width != s.size.Width || contentSize.Height != s.size.Height) {
            // Окно изменило размер: пул под новый размер (текущий кадр ещё старого)
            s.size = contentSize;
            s.pool.Recreate(s.winrtDevice, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 2, s.size);
            allDirty_ = true;
        }
        ++frames_;
        return true;
    } catch (const winrt::hresult_error& e) {
        TLOG("wincapture: fetch %p failed 0x%08x", (void*)hwnd_, (unsigned)e.code());
        return false;
    }
}

ID3D11Texture2D* WindowCapture::texture() const { return impl_->currentTex.Get(); }
SIZE WindowCapture::size() const { return SIZE{impl_->size.Width, impl_->size.Height}; }

// ───────────────────────────── набор ─────────────────────────────

void WindowCaptures::init(Device& dev, HWND notify) {
    dev_ = &dev;
    notify_ = notify;
}

WindowCapture* WindowCaptures::get(HWND hwnd) const {
    for (auto& c : captures_)
        if (c->window() == hwnd) return c.get();
    return nullptr;
}

WindowCapture* WindowCaptures::ensure(HWND hwnd, int minIntervalMs) {
    if (!dev_ || !hwnd) return nullptr;
    if (WindowCapture* c = get(hwnd)) return c;
    if (auto it = failedAt_.find(hwnd); it != failedAt_.end() && GetTickCount64() - it->second < 1000) return nullptr;
    auto c = std::make_unique<WindowCapture>();
    if (!c->start(*dev_, hwnd, notify_, 0, minIntervalMs)) {
        failedAt_[hwnd] = GetTickCount64();
        return nullptr;
    }
    failedAt_.erase(hwnd);
    TLOG("wincapture: started %p (%zu active)", (void*)hwnd, captures_.size() + 1);
    captures_.push_back(std::move(c));
    return captures_.back().get();
}

void WindowCaptures::prune(const std::vector<HWND>& keep) {
    for (size_t i = 0; i < captures_.size();) {
        HWND h = captures_[i]->window();
        bool wanted = IsWindow(h) && std::find(keep.begin(), keep.end(), h) != keep.end();
        if (wanted) {
            ++i;
        } else {
            TLOG("wincapture: stopped %p", (void*)h);
            captures_.erase(captures_.begin() + i);
        }
    }
    for (auto it = failedAt_.begin(); it != failedAt_.end();)
        it = IsWindow(it->first) ? std::next(it) : failedAt_.erase(it);
}

bool WindowCaptures::fetchAll() {
    bool any = false;
    for (auto& c : captures_) any |= c->fetch();
    return any;
}

void WindowCaptures::clearDirty() {
    for (auto& c : captures_) c->clearDirty();
}

void WindowCaptures::stopAll() { captures_.clear(); }

void downscaleBGRA(const uint8_t* src, size_t pitch, int w, int h, int maxSide, IconImage& out, bool opaque) {
    const int f = std::max(1, (std::max(w, h) + maxSide - 1) / maxSide);
    out.width = std::max(1, w / f);
    out.height = std::max(1, h / f);
    out.pixels.assign((size_t)out.width * out.height * 4, 255);
    out.fromPack = false;
    const unsigned n = (unsigned)(f * f);
    for (int y = 0; y < out.height; ++y)
        for (int x = 0; x < out.width; ++x) {
            unsigned b = 0, g = 0, r = 0, a = 0;
            for (int yy = 0; yy < f; ++yy) {
                const uint8_t* row = src + (size_t)(y * f + yy) * pitch + (size_t)x * f * 4;
                for (int xx = 0; xx < f; ++xx) {
                    b += row[xx * 4];
                    g += row[xx * 4 + 1];
                    r += row[xx * 4 + 2];
                    a += row[xx * 4 + 3];
                }
            }
            uint8_t* d = &out.pixels[((size_t)y * out.width + x) * 4];
            d[0] = (uint8_t)(b / n);
            d[1] = (uint8_t)(g / n);
            d[2] = (uint8_t)(r / n);
            d[3] = opaque ? 255 : (uint8_t)(a / n);
        }
}

bool WindowCaptures::copyFrame(HWND hwnd, const RECT& windowRect, const RECT& visible, ComPtr<ID3D11Texture2D>& out, RECT& crop) {
    WindowCapture* c = get(hwnd);
    if (!c || !c->texture()) return false;
    c->fetch();
    ID3D11Texture2D* tex = c->texture();
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    d.Usage = D3D11_USAGE_DEFAULT;
    d.BindFlags = D3D11_BIND_SHADER_RESOURCE;
    d.CPUAccessFlags = 0;
    d.MiscFlags = 0;
    d.MipLevels = 1;
    out.Reset();
    if (FAILED(dev_->d3d->CreateTexture2D(&d, nullptr, &out))) return false;
    dev_->ctx->CopyResource(out.Get(), tex);
    const int W = windowRect.right - windowRect.left, H = windowRect.bottom - windowRect.top;
    crop = RECT{0, 0, (LONG)d.Width, (LONG)d.Height};
    if ((int)d.Width == W && (int)d.Height == H) {
        crop = RECT{std::clamp<LONG>(visible.left - windowRect.left, 0, W), std::clamp<LONG>(visible.top - windowRect.top, 0, H),
                    std::clamp<LONG>(visible.right - windowRect.left, 1, W), std::clamp<LONG>(visible.bottom - windowRect.top, 1, H)};
    }
    return true;
}

bool WindowCaptures::readback(HWND hwnd, const RECT& windowRect, const RECT& visible, int maxSide, IconImage& out) {
    WindowCapture* c = get(hwnd);
    if (!c || !c->texture()) return false;
    c->fetch(); // самый свежий кадр, если он уже в пуле
    ID3D11Texture2D* tex = c->texture();
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    // Кадр — размером с окно (с невидимыми рамками); берём только видимую часть
    const int W = windowRect.right - windowRect.left, H = windowRect.bottom - windowRect.top;
    D3D11_BOX box{0, 0, 0, d.Width, d.Height, 1};
    if ((int)d.Width == W && (int)d.Height == H) {
        box.left = (UINT)std::clamp<LONG>(visible.left - windowRect.left, 0, W);
        box.top = (UINT)std::clamp<LONG>(visible.top - windowRect.top, 0, H);
        box.right = (UINT)std::clamp<LONG>(visible.right - windowRect.left, (LONG)box.left + 1, W);
        box.bottom = (UINT)std::clamp<LONG>(visible.bottom - windowRect.top, (LONG)box.top + 1, H);
    }
    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = box.right - box.left;
    sd.Height = box.bottom - box.top;
    sd.MipLevels = sd.ArraySize = 1;
    sd.Format = d.Format;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(dev_->d3d->CreateTexture2D(&sd, nullptr, &staging))) return false;
    dev_->ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, tex, 0, &box);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(dev_->ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    downscaleBGRA(static_cast<const uint8_t*>(m.pData), m.RowPitch, (int)sd.Width, (int)sd.Height, maxSide, out, true);
    dev_->ctx->Unmap(staging.Get(), 0);
    TLOG("wincapture: readback %p frame %ux%u → %dx%d", (void*)hwnd, d.Width, d.Height, out.width, out.height);
    return out.valid();
}

} // namespace tahoe
