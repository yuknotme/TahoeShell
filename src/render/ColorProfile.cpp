#include "render/ColorProfile.h"
#include "core/Config.h"
#include "core/Log.h"
#include "platform/Monitors.h"

#include <cmath>
#include <d2d1effects.h>
#include <map>

namespace tahoe {

namespace {
// Файл профиля для монитора (theme.colorProfiles по коду модели); пусто — нет
std::wstring profileFile(const Config& cfg, const std::wstring& monitorDevice) {
    const std::wstring model = monitorPnpId(monitorDevice);
    if (model.empty()) return {};
    std::wstring file;
    for (const auto& [m, f] : cfg.theme().colorProfiles)
        if (_wcsicmp(m.c_str(), model.c_str()) == 0) file = f;
    if (!file.empty() && file.find(L':') == std::wstring::npos) file = cfg.dir() + L"\\" + file;
    return file;
}

uint32_t be32(const std::string& d, size_t at) {
    return at + 4 > d.size() ? 0
                              : (uint32_t)(uint8_t)d[at] << 24 | (uint32_t)(uint8_t)d[at + 1] << 16 | (uint32_t)(uint8_t)d[at + 2] << 8 |
                                    (uint32_t)(uint8_t)d[at + 3];
}
double s15(const std::string& d, size_t at) { return (int32_t)be32(d, at) / 65536.0; }
} // namespace

bool makeDisplayTransform(const Config& cfg, const std::wstring& monitorDevice, DisplayTransform& out) {
    const std::wstring file = profileFile(cfg, monitorDevice);
    if (file.empty()) return false;
    bool ok = false;
    const std::string d = readFileUtf8(file, &ok);
    if (!ok || d.size() < 132 || d.compare(36, 4, "acsp") != 0 || d.compare(16, 4, "RGB ") != 0 || d.compare(20, 4, "XYZ ") != 0)
        return false;
    // Таблица тегов: подпись, смещение, размер
    std::map<std::string, std::pair<size_t, size_t>> tags;
    const uint32_t n = be32(d, 128);
    for (uint32_t i = 0; i < n && 132 + 12 * (size_t)i + 12 <= d.size(); ++i) {
        const size_t e = 132 + 12 * (size_t)i;
        tags[d.substr(e, 4)] = {be32(d, e + 4), be32(d, e + 8)};
    }
    // Таблицы (A2B0) — профиль сложнее матрицы: его пересчитывает только эффект
    if (tags.count("A2B0") || tags.count("B2A0")) return false;
    double M[3][3]; // столбцы — основные цвета монитора в XYZ (D50, как в профиле)
    const char* xyz[3] = {"rXYZ", "gXYZ", "bXYZ"};
    for (int c = 0; c < 3; ++c) {
        auto it = tags.find(xyz[c]);
        if (it == tags.end() || it->second.first + 20 > d.size() || d.compare(it->second.first, 4, "XYZ ") != 0) return false;
        for (int r = 0; r < 3; ++r) M[r][c] = s15(d, it->second.first + 8 + 4 * r);
    }
    const char* trc[3] = {"rTRC", "gTRC", "bTRC"};
    for (int c = 0; c < 3; ++c) {
        auto it = tags.find(trc[c]);
        if (it == tags.end()) return false;
        const size_t at = it->second.first;
        if (d.compare(at, 4, "curv") == 0 && be32(d, at + 8) == 1 && at + 14 <= d.size())
            out.gamma[c] = (float)(((uint8_t)d[at + 12] << 8 | (uint8_t)d[at + 13]) / 256.0);
        else if (d.compare(at, 4, "curv") == 0 && be32(d, at + 8) == 0)
            out.gamma[c] = 1.0f;
        else if (d.compare(at, 4, "para") == 0 && at + 16 <= d.size() && (((uint8_t)d[at + 8] << 8) | (uint8_t)d[at + 9]) == 0)
            out.gamma[c] = (float)s15(d, at + 12);
        else
            return false; // кривая таблицей или с линейным участком
    }
    // sRGB в XYZ D50 (как в профиле sRGB: адаптация Брэдфорда) и обратная матрица монитора
    const double S[3][3] = {{0.4360747, 0.3850649, 0.1430804}, {0.2225045, 0.7168786, 0.0606169}, {0.0139322, 0.0971045, 0.7141733}};
    const double det = M[0][0] * (M[1][1] * M[2][2] - M[1][2] * M[2][1]) - M[0][1] * (M[1][0] * M[2][2] - M[1][2] * M[2][0]) +
                       M[0][2] * (M[1][0] * M[2][1] - M[1][1] * M[2][0]);
    if (std::abs(det) < 1e-9) return false;
    double I[3][3];
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) {
            const int r1 = (c + 1) % 3, r2 = (c + 2) % 3, c1 = (r + 1) % 3, c2 = (r + 2) % 3;
            I[r][c] = (M[r1][c1] * M[r2][c2] - M[r1][c2] * M[r2][c1]) / det;
        }
    for (int r = 0; r < 3; ++r)
        for (int c = 0; c < 3; ++c) out.m[r * 3 + c] = (float)(I[r][0] * S[0][c] + I[r][1] * S[1][c] + I[r][2] * S[2][c]);
    return true;
}

ComPtr<ID2D1Effect> makeColorManagement(Device& dev, const Config& cfg, const std::wstring& monitorDevice, bool inverse) {
    const std::wstring model = monitorPnpId(monitorDevice);
    if (model.empty()) return {};
    const std::wstring file = profileFile(cfg, monitorDevice);
    if (file.empty()) return {};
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
    if ((fx_ || exact_) && surface) {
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
    if ((fx_ || exact_) && layer_) {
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
    if (!layer_ || (!fx_ && !exact_)) return hr;
    if (exact_) {
        // Пересчёт — в свою картинку (8 бит), она — на поверхность: так же складываются слои окна в композиторе
        const D2D1_SIZE_U s = layer_->GetPixelSize();
        if (fx_ && (!out_ || out_->GetPixelSize().width != s.width || out_->GetPixelSize().height != s.height)) {
            out_.Reset();
            const D2D1_BITMAP_PROPERTIES1 props = D2D1::BitmapProperties1(
                D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
            d2d->CreateBitmap(s, nullptr, 0, &props, &out_);
        }
        ID2D1Bitmap1* src = layer_.Get();
        HRESULT hr2 = S_OK;
        if (fx_ && out_) {
            d2d->SetTarget(out_.Get());
            d2d->BeginDraw();
            d2d->SetTransform(D2D1::Matrix3x2F::Identity());
            fx_->SetInput(0, layer_.Get());
            d2d->DrawImage(fx_.Get(), D2D1::Point2F(0, 0), D2D1::RectF(0, 0, (float)s.width, (float)s.height), D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR,
                           D2D1_COMPOSITE_MODE_SOURCE_COPY);
            hr2 = d2d->EndDraw();
            fx_->SetInput(0, nullptr);
            src = out_.Get();
        }
        d2d->SetTarget(surface);
        d2d->BeginDraw();
        d2d->SetTransform(D2D1::Matrix3x2F::Identity());
        d2d->DrawBitmap(src, D2D1::RectF(0, 0, (float)s.width, (float)s.height), 1.0f, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR);
        const HRESULT hr3 = d2d->EndDraw();
        return FAILED(hr) ? hr : FAILED(hr2) ? hr2 : hr3;
    }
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
