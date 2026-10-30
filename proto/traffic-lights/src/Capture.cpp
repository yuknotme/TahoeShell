#include "Capture.h"

#include "Common.h"

#include <wincodec.h>
#include <wrl/client.h>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Graphics.Capture.h>
#include <winrt/Windows.Graphics.DirectX.Direct3D11.h>
#include <windows.graphics.capture.interop.h>
#include <windows.graphics.directx.direct3d11.interop.h>

#include <atomic>
#include <chrono>
#include <mutex>

using Microsoft::WRL::ComPtr;
namespace wgc = winrt::Windows::Graphics::Capture;
namespace wdx = winrt::Windows::Graphics::DirectX;

namespace tl {

bool savePng(const Image& img, const std::wstring& path) {
    ComPtr<IWICImagingFactory> f;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&f)))) return false;
    ComPtr<IWICStream> st;
    ComPtr<IWICBitmapEncoder> enc;
    ComPtr<IWICBitmapFrameEncode> fr;
    if (FAILED(f->CreateStream(&st)) || FAILED(st->InitializeFromFilename(path.c_str(), GENERIC_WRITE))) return false;
    if (FAILED(f->CreateEncoder(GUID_ContainerFormatPng, nullptr, &enc)) || FAILED(enc->Initialize(st.Get(), WICBitmapEncoderNoCache)))
        return false;
    if (FAILED(enc->CreateNewFrame(&fr, nullptr)) || FAILED(fr->Initialize(nullptr))) return false;
    fr->SetSize(img.w, img.h);
    // 32bppBGR кодер PNG подменил бы на 24bppBGR (и картинка поехала бы полосами) — пишем BGRA с непрозрачной альфой
    WICPixelFormatGUID fmt = GUID_WICPixelFormat32bppBGRA;
    if (FAILED(fr->SetPixelFormat(&fmt)) || fmt != GUID_WICPixelFormat32bppBGRA) return false;
    // Снимки экрана непрозрачны — альфу не пишем (у DWM в ней бывает мусор)
    std::vector<uint8_t> px = img.px;
    for (size_t i = 3; i < px.size(); i += 4) px[i] = 255;
    if (FAILED(fr->WritePixels(img.h, img.w * 4, (UINT)px.size(), px.data()))) return false;
    return SUCCEEDED(fr->Commit()) && SUCCEEDED(enc->Commit());
}

Image zoomNearest(const Image& img, int k) {
    Image o;
    o.w = img.w * k, o.h = img.h * k;
    o.px.resize((size_t)o.w * o.h * 4);
    for (int y = 0; y < o.h; ++y)
        for (int x = 0; x < o.w; ++x) memcpy(o.at(x, y), img.at(x / k, y / k), 4);
    return o;
}

void blit(Image& dst, const Image& src, int x0, int y0) {
    for (int y = 0; y < src.h; ++y) {
        const int dy = y0 + y;
        if (dy < 0 || dy >= dst.h) continue;
        for (int x = 0; x < src.w; ++x) {
            const int dx = x0 + x;
            if (dx >= 0 && dx < dst.w) memcpy(dst.at(dx, dy), src.at(x, y), 4);
        }
    }
}

void drawLabel(Image& img, int x, int y, const std::wstring& text, COLORREF color) {
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = img.w;
    bi.bmiHeader.biHeight = -img.h;
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    void* bits = nullptr;
    HDC dc = CreateCompatibleDC(nullptr);
    HBITMAP bmp = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
    if (!bmp) {
        DeleteDC(dc);
        return;
    }
    memcpy(bits, img.px.data(), img.px.size());
    HGDIOBJ old = SelectObject(dc, bmp);
    HFONT font = CreateFontW(-14, 0, 0, 0, FW_SEMIBOLD, 0, 0, 0, DEFAULT_CHARSET, 0, 0, CLEARTYPE_QUALITY, 0, L"Segoe UI");
    HGDIOBJ oldF = SelectObject(dc, font);
    SetBkMode(dc, TRANSPARENT);
    SetTextColor(dc, RGB(0, 0, 0));
    TextOutW(dc, x + 1, y + 1, text.c_str(), (int)text.size());
    SetTextColor(dc, color);
    TextOutW(dc, x, y, text.c_str(), (int)text.size());
    GdiFlush();
    memcpy(img.px.data(), bits, img.px.size());
    SelectObject(dc, oldF);
    DeleteObject(font);
    SelectObject(dc, old);
    DeleteObject(bmp);
    DeleteDC(dc);
}

struct MonitorCapture::Impl {
    ComPtr<ID3D11Device> dev;
    ComPtr<ID3D11DeviceContext> ctx;
    wdx::Direct3D11::IDirect3DDevice rtDev{nullptr};
    wgc::GraphicsCaptureItem item{nullptr};
    wgc::Direct3D11CaptureFramePool pool{nullptr};
    wgc::GraphicsCaptureSession session{nullptr};
    winrt::event_token token{};
    RECT mon{};
    std::function<void(ID3D11Texture2D*, int64_t)> cb;
    std::mutex mx;
    ComPtr<ID3D11Texture2D> staging;
    int sw = 0, sh = 0;
    std::atomic<int> frames{0};
    double freq = 0;
};

MonitorCapture::MonitorCapture() : impl_(std::make_unique<Impl>()) {}
MonitorCapture::~MonitorCapture() { stop(); }

RECT MonitorCapture::monitorRect() const { return impl_->mon; }
int MonitorCapture::frames() const { return impl_->frames; }

bool MonitorCapture::start(HMONITOR mon, std::function<void(ID3D11Texture2D*, int64_t)> onFrame) {
    Impl& m = *impl_;
    MONITORINFO mi{sizeof(mi)};
    GetMonitorInfoW(mon, &mi);
    m.mon = mi.rcMonitor;
    LARGE_INTEGER f;
    QueryPerformanceFrequency(&f);
    m.freq = (double)f.QuadPart;
    m.cb = std::move(onFrame);
    if (FAILED(D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT, nullptr, 0, D3D11_SDK_VERSION,
                                 &m.dev, nullptr, &m.ctx)))
        return false;
    try {
        ComPtr<IDXGIDevice> dxgi;
        m.dev.As(&dxgi);
        winrt::com_ptr<::IInspectable> insp;
        winrt::check_hresult(CreateDirect3D11DeviceFromDXGIDevice(dxgi.Get(), insp.put()));
        m.rtDev = insp.as<wdx::Direct3D11::IDirect3DDevice>();
        auto interop = winrt::get_activation_factory<wgc::GraphicsCaptureItem, IGraphicsCaptureItemInterop>();
        winrt::check_hresult(interop->CreateForMonitor(mon, winrt::guid_of<wgc::GraphicsCaptureItem>(), winrt::put_abi(m.item)));
        m.pool = wgc::Direct3D11CaptureFramePool::CreateFreeThreaded(m.rtDev, wdx::DirectXPixelFormat::B8G8R8A8UIntNormalized, 3,
                                                                    m.item.Size());
        m.session = m.pool.CreateCaptureSession(m.item);
        try { m.session.IsCursorCaptureEnabled(false); } catch (...) {}
        try { m.session.IsBorderRequired(false); } catch (...) {}
        // Windows 11 24H2: без этого захват может приходить реже частоты экрана
        try { m.session.MinUpdateInterval(winrt::Windows::Foundation::TimeSpan{std::chrono::milliseconds(1)}); } catch (...) {}
        m.token = m.pool.FrameArrived([this](wgc::Direct3D11CaptureFramePool const& sender, winrt::Windows::Foundation::IInspectable const&) {
            auto fr = sender.TryGetNextFrame();
            if (!fr) return;
            auto access = fr.Surface().as<::Windows::Graphics::DirectX::Direct3D11::IDirect3DDxgiInterfaceAccess>();
            ComPtr<ID3D11Texture2D> tex;
            if (SUCCEEDED(access->GetInterface(IID_PPV_ARGS(&tex)))) {
                const int64_t t100 = fr.SystemRelativeTime().count();
                const int64_t qpc = (int64_t)(t100 * (impl_->freq / 1e7));
                ++impl_->frames;
                if (impl_->cb) impl_->cb(tex.Get(), qpc);
            }
            fr.Close();
        });
        m.session.StartCapture();
        return true;
    } catch (const winrt::hresult_error& e) {
        logf(L"захват: ошибка 0x%08X", (unsigned)e.code());
        return false;
    }
}

void MonitorCapture::stop() {
    Impl& m = *impl_;
    try {
        if (m.pool && m.token.value) m.pool.FrameArrived(m.token);
        m.token = {};
        if (m.session) m.session.Close();
        if (m.pool) m.pool.Close();
    } catch (...) {
    }
    m.session = nullptr, m.pool = nullptr, m.item = nullptr;
    std::lock_guard lk(m.mx);
    m.cb = nullptr;
}

bool MonitorCapture::read(ID3D11Texture2D* tex, RECT screen, Image& out) {
    Impl& m = *impl_;
    D3D11_TEXTURE2D_DESC td;
    tex->GetDesc(&td);
    RECT r{screen.left - m.mon.left, screen.top - m.mon.top, screen.right - m.mon.left, screen.bottom - m.mon.top};
    r.left = std::max<LONG>(0, r.left), r.top = std::max<LONG>(0, r.top);
    r.right = std::min<LONG>((LONG)td.Width, r.right), r.bottom = std::min<LONG>((LONG)td.Height, r.bottom);
    if (r.right <= r.left || r.bottom <= r.top) return false;
    const int w = r.right - r.left, h = r.bottom - r.top;
    std::lock_guard lk(m.mx);
    if (!m.staging || m.sw != w || m.sh != h) {
        D3D11_TEXTURE2D_DESC sd{};
        sd.Width = w, sd.Height = h, sd.MipLevels = 1, sd.ArraySize = 1, sd.Format = td.Format;
        sd.SampleDesc.Count = 1, sd.Usage = D3D11_USAGE_STAGING, sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
        m.staging.Reset();
        if (FAILED(m.dev->CreateTexture2D(&sd, nullptr, &m.staging))) return false;
        m.sw = w, m.sh = h;
    }
    D3D11_BOX box{(UINT)r.left, (UINT)r.top, 0, (UINT)r.right, (UINT)r.bottom, 1};
    m.ctx->CopySubresourceRegion(m.staging.Get(), 0, 0, 0, 0, tex, 0, &box);
    D3D11_MAPPED_SUBRESOURCE ms;
    if (FAILED(m.ctx->Map(m.staging.Get(), 0, D3D11_MAP_READ, 0, &ms))) return false;
    out.w = w, out.h = h;
    out.px.resize((size_t)w * h * 4);
    for (int y = 0; y < h; ++y) memcpy(&out.px[(size_t)y * w * 4], (const uint8_t*)ms.pData + (size_t)y * ms.RowPitch, (size_t)w * 4);
    m.ctx->Unmap(m.staging.Get(), 0);
    return true;
}

bool grabRect(RECT screen, Image& out) {
    MonitorCapture cap;
    std::mutex mx;
    Image last;
    std::atomic<bool> got{false};
    POINT c{(screen.left + screen.right) / 2, (screen.top + screen.bottom) / 2};
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!cap.start(MonitorFromPoint(c, MONITOR_DEFAULTTONEAREST), [&](ID3D11Texture2D* tex, int64_t) {
            Image img;
            if (!cap.read(tex, screen, img)) return;
            std::lock_guard lk(mx);
            last = std::move(img);
            got = true;
            SetEvent(ev);
        })) {
        CloseHandle(ev);
        return false;
    }
    WaitForSingleObject(ev, 3000);
    Sleep(200); // самый свежий кадр, а не первый
    cap.stop();
    CloseHandle(ev);
    std::lock_guard lk(mx);
    if (!got) return false;
    out = std::move(last);
    return true;
}

} // namespace tl
