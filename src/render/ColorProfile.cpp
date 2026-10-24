#include "render/ColorProfile.h"
#include "core/Config.h"
#include "core/Log.h"
#include "platform/Monitors.h"

#include <d2d1effects.h>

namespace tahoe {

ComPtr<ID2D1Effect> makeColorManagement(Device& dev, const Config& cfg, const std::wstring& monitorDevice, bool inverse) {
    const std::wstring model = monitorPnpId(monitorDevice);
    if (model.empty()) return {};
    std::wstring file;
    for (const auto& [m, f] : cfg.theme().colorProfiles)
        if (_wcsicmp(m.c_str(), model.c_str()) == 0) file = f;
    if (file.empty()) return {};
    if (file.find(L':') == std::wstring::npos) file = cfg.dir() + L"\\" + file;
    bool ok = false;
    const std::string icc = readFileUtf8(file, &ok); // байты профиля как есть
    auto* d2d = dev.d2d.Get();
    ComPtr<ID2D1ColorContext> src, dst;
    ComPtr<ID2D1Effect> fx;
    if (!ok || icc.empty() || FAILED(d2d->CreateColorContext(D2D1_COLOR_SPACE_SRGB, nullptr, 0, &src)) ||
        FAILED(d2d->CreateColorContext(D2D1_COLOR_SPACE_CUSTOM, (const BYTE*)icc.data(), (UINT32)icc.size(), &dst)) ||
        FAILED(d2d->CreateEffect(CLSID_D2D1ColorManagement, &fx))) {
        TLOG("color: profile for monitor %s not loaded (%s)", narrow(model).c_str(), narrow(file).c_str());
        return {};
    }
    fx->SetValue(D2D1_COLORMANAGEMENT_PROP_SOURCE_COLOR_CONTEXT, inverse ? dst.Get() : src.Get());
    fx->SetValue(D2D1_COLORMANAGEMENT_PROP_DESTINATION_COLOR_CONTEXT, inverse ? src.Get() : dst.Get());
    fx->SetValue(D2D1_COLORMANAGEMENT_PROP_ALPHA_MODE, D2D1_COLORMANAGEMENT_ALPHA_MODE_PREMULTIPLIED);
    fx->SetValue(D2D1_COLORMANAGEMENT_PROP_QUALITY, D2D1_COLORMANAGEMENT_QUALITY_BEST);
    return fx;
}

bool ColorLayer::setMonitor(Device& dev, const Config& cfg, const std::wstring& monitorDevice) {
    if (known_ && monitorDevice == device_) return false;
    const bool had = fx_ != nullptr;
    known_ = true;
    device_ = monitorDevice;
    fx_ = makeColorManagement(dev, cfg, monitorDevice);
    layer_.Reset();
    return had || fx_;
}

void ColorLayer::begin(ID2D1DeviceContext* d2d, ID2D1Bitmap1* surface) {
    if (fx_ && surface) {
        const D2D1_SIZE_U s = surface->GetPixelSize();
        if (!layer_ || layer_->GetPixelSize().width != s.width || layer_->GetPixelSize().height != s.height) {
            layer_.Reset();
            float dx = 96, dy = 96;
            surface->GetDpi(&dx, &dy);
            const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dx, dy);
            d2d->CreateBitmap(D2D1::SizeU(std::max(1u, s.width), std::max(1u, s.height)), nullptr, 0, &props, &layer_);
        }
    }
    if (fx_ && layer_) {
        d2d->SetTarget(layer_.Get());
        d2d->BeginDraw();
        d2d->Clear(D2D1::ColorF(0, 0, 0, 0));
    } else {
        d2d->SetTarget(surface);
        d2d->BeginDraw();
    }
}

HRESULT ColorLayer::end(ID2D1DeviceContext* d2d, ID2D1Bitmap1* surface) {
    HRESULT hr = d2d->EndDraw();
    if (!fx_ || !layer_) return hr;
    d2d->SetTarget(surface);
    d2d->BeginDraw();
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    fx_->SetInput(0, layer_.Get());
    d2d->DrawImage(fx_.Get());
    const HRESULT hr2 = d2d->EndDraw();
    fx_->SetInput(0, nullptr);
    return FAILED(hr) ? hr : hr2;
}

ComPtr<ID2D1Bitmap1> ColorLayer::convert(ID2D1DeviceContext* d2d, ID2D1Bitmap1* image) {
    if (!fx_ || !image) return image;
    const D2D1_SIZE_U s = image->GetPixelSize();
    float dx = 96, dy = 96;
    image->GetDpi(&dx, &dy);
    const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
        D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED), dx, dy);
    ComPtr<ID2D1Bitmap1> out;
    if (FAILED(d2d->CreateBitmap(s, nullptr, 0, &props, &out))) return image;
    ComPtr<ID2D1Image> prev;
    d2d->GetTarget(&prev);
    D2D1_MATRIX_3X2_F tr;
    d2d->GetTransform(&tr);
    d2d->SetTarget(out.Get());
    d2d->BeginDraw();
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    d2d->Clear(D2D1::ColorF(0, 0, 0, 0));
    fx_->SetInput(0, image);
    d2d->DrawImage(fx_.Get());
    const HRESULT hr = d2d->EndDraw();
    fx_->SetInput(0, nullptr);
    d2d->SetTransform(tr);
    d2d->SetTarget(prev.Get());
    return SUCCEEDED(hr) ? out : ComPtr<ID2D1Bitmap1>(image);
}

} // namespace tahoe
