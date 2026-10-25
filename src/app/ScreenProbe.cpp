#include "app/ScreenProbe.h"
#include "core/Log.h"

#include <chrono>
#include <d3d11.h>
#include <mutex>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

namespace tahoe {

namespace wgc = winrt::Windows::Graphics::Capture;
namespace wdx = winrt::Windows::Graphics::DirectX;

namespace {
constexpr size_t kMaxFrames = 1500; // ~6 с при 240 Гц

// Часы кадров захвата (SystemRelativeTime) — QPC в единицах по 100 нс
int64_t qpc100ns() {
    LARGE_INTEGER c{}, f{};
    QueryPerformanceCounter(&c);
    QueryPerformanceFrequency(&f);
    return (int64_t)((double)c.QuadPart * 1e7 / (double)f.QuadPart);
}
} // namespace

struct ScreenProbe::Impl {
    ComPtr<ID3D11Device> d3d;
    ComPtr<ID3D11DeviceContext> ctx;
    ComPtr<ID3D11Texture2D> staging;
    wgc::GraphicsCaptureItem item{nullptr};
    wgc::Direct3D11CaptureFramePool pool{nullptr};
    wgc::GraphicsCaptureSession session{nullptr};
    winrt::event_token token{};
    POINT origin{};  // левый верхний угол монитора на экране
    D3D11_BOX box{}; // область в пикселях кадра монитора
    int scale = 1;
    int64_t start = 0;
    mutable std::mutex m;
    std::vector<Frame> frames;
    bool stopped = false;
};

ScreenProbe::ScreenProbe() = default;
ScreenProbe::~ScreenProbe() { stop(); }

bool ScreenProbe::start(HMONITOR mon, const RECT& area, int scale) {
    stop();
    auto s = std::make_unique<Impl>();
    MONITORINFO mi{sizeof(mi)};
    if (!GetMonitorInfoW(mon, &mi)) return false;
    RECT a{};
    if (!IntersectRect(&a, &area, &mi.rcMonitor)) return false;
    area_ = a;
    scale_ = std::max(1, scale);
    s->scale = scale_;
    s->origin = POINT{mi.rcMonitor.left, mi.rcMonitor.top};
    s->box = D3D11_BOX{(UINT)(a.left - mi.rcMonitor.left), (UINT)(a.top - mi.rcMonitor.top), 0, (UINT)(a.right - mi.rcMonitor.left),
                       (UINT)(a.bottom - mi.rcMonitor.top), 1};
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                 &s->d3d, nullptr, &s->ctx)))
        return false;
    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = s->box.right - s->box.left;
    sd.Height = s->box.bottom - s->box.top;
    sd.MipLevels = sd.ArraySize = 1;
    sd.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    if (FAILED(s->d3d->CreateTexture2D(&sd, nullptr, &s->staging))) return false;
    try {
        ComPtr<IDXGIDevice> dxgi;
        s->d3d.As(&dxgi);
        winrt::com_ptr<::IInspectable> insp;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), insp.put()));
        auto device = insp.as<wdx::Direct3D11::IDirect3DDevice>();
        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        winrt::check_hresult(interop->CreateForMonitor(mon, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(s->item)));
        s->pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(device, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 3, s->item.Size());
        s->session = s->pool.CreateCaptureSession(s->item);
        try { s->session.IsCursorCaptureEnabled(false); } catch (...) {}
        try { s->session.IsBorderRequired(false); } catch (...) {}
        // [M] Иначе кадры — не чаще 60 в секунду (лаборатория: через 16.7 мс), а мигание длится кадр композитора (240 Гц)
        try { s->session.MinUpdateInterval(std::chrono::milliseconds(1)); } catch (...) {}
        Impl* raw = s.get();
        s->token = s->pool.FrameArrived([raw](const wgc::Direct3D11CaptureFramePool& pool, auto&&) {
            std::lock_guard lock(raw->m);
            if (raw->stopped) return;
            while (auto f = pool.TryGetNextFrame()) {
                Frame out;
                out.ms = (double)(f.SystemRelativeTime().count() - raw->start) / 1e4;
                ComPtr<ID3D11Texture2D> tex;
                auto access = f.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
                D3D11_MAPPED_SUBRESOURCE m{};
                if (raw->frames.size() < kMaxFrames && SUCCEEDED(access->GetInterface(IID_PPV_ARGS(&tex)))) {
                    raw->ctx->CopySubresourceRegion(raw->staging.Get(), 0, 0, 0, 0, tex.Get(), 0, &raw->box);
                    if (SUCCEEDED(raw->ctx->Map(raw->staging.Get(), 0, D3D11_MAP_READ, 0, &m))) {
                        const int w = (int)(raw->box.right - raw->box.left), h = (int)(raw->box.bottom - raw->box.top);
                        out.w = (w + raw->scale - 1) / raw->scale;
                        out.h = (h + raw->scale - 1) / raw->scale;
                        out.bgra.resize((size_t)out.w * out.h * 4);
                        for (int y = 0; y < out.h; ++y) {
                            const uint8_t* row = static_cast<const uint8_t*>(m.pData) + (size_t)(y * raw->scale) * m.RowPitch;
                            for (int x = 0; x < out.w; ++x) memcpy(&out.bgra[((size_t)y * out.w + x) * 4], row + (size_t)x * raw->scale * 4, 4);
                        }
                        raw->ctx->Unmap(raw->staging.Get(), 0);
                        raw->frames.push_back(std::move(out));
                    }
                }
                f.Close();
            }
        });
        s->start = qpc100ns();
        s->session.StartCapture();
    } catch (const winrt::hresult_error& e) {
        TLOG("probe: start failed 0x%08x", (unsigned)e.code());
        return false;
    }
    impl_ = std::move(s);
    return true;
}

void ScreenProbe::stop() {
    if (!impl_) return;
    {
        std::lock_guard lock(impl_->m);
        // [M] Уже остановлена: отписка от FrameArrived у закрытого пула — отказ, а в C++/WinRT отписка noexcept —
        // std::terminate (второй start() лаборатории так и падал)
        if (impl_->stopped) return;
        impl_->stopped = true;
    }
    try { impl_->pool.FrameArrived(impl_->token); } catch (...) {}
    try { impl_->session.Close(); } catch (...) {}
    try { impl_->pool.Close(); } catch (...) {}
    // Кадры остаются до следующего start()
}

std::vector<ScreenProbe::Frame> ScreenProbe::frames() const {
    if (!impl_) return {};
    std::lock_guard lock(impl_->m);
    return impl_->frames;
}

double ScreenProbe::nowMs() const { return impl_ ? (double)(qpc100ns() - impl_->start) / 1e4 : 0; }

double ScreenProbe::msAtQpc(int64_t qpc) const {
    if (!impl_) return 0;
    LARGE_INTEGER f{};
    QueryPerformanceFrequency(&f);
    return ((double)qpc * 1e7 / (double)f.QuadPart - (double)impl_->start) / 1e4;
}

uint32_t ScreenProbe::colorAt(const Frame& f, POINT p) const {
    if (f.w <= 0 || f.h <= 0) return 0;
    const int x = std::clamp((int)(p.x - area_.left) / scale_, 0, f.w - 1), y = std::clamp((int)(p.y - area_.top) / scale_, 0, f.h - 1);
    const uint8_t* px = &f.bgra[((size_t)y * f.w + x) * 4];
    return ((uint32_t)px[2] << 16) | ((uint32_t)px[1] << 8) | px[0];
}

} // namespace tahoe
