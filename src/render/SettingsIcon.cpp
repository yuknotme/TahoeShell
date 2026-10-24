#include "render/SettingsIcon.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "platform/AppleIcons.h"
#include "render/Draw2D.h"
#include "render/Snapshot.h"

namespace tahoe {

std::wstring settingsAppIconPath(Device& dev) {
    // Есть выгрузка значков Apple с Mac — настоящий значок «Системных настроек»
    const std::wstring apple = appleicons::app(L"System Settings", appleicons::Style::Default, 256);
    if (!apple.empty()) return apple;
    // Номер в имени — версия рисунка: поменяли рисунок — поменяли номер, и значок перерисуется
    const std::wstring path = appDataDir() + L"\\settings-app-icon-1.png";
    if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) return path;
    if (!dev.wic || !dev.d2dFactory) return {};
    constexpr UINT N = 256;
    ComPtr<IWICBitmap> bmp;
    if (FAILED(dev.wic->CreateBitmap(N, N, GUID_WICPixelFormat32bppPBGRA, WICBitmapCacheOnDemand, &bmp))) return {};
    ComPtr<ID2D1RenderTarget> rt;
    const auto props = D2D1::RenderTargetProperties(D2D1_RENDER_TARGET_TYPE_DEFAULT,
                                                    D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    if (FAILED(dev.d2dFactory->CreateWicBitmapRenderTarget(bmp.Get(), props, &rt))) return {};
    // Тело значка — по сетке значков Apple (824 из 1024: поля по 10 %), чуть выше центра — под ним тень
    const float body = N * 0.805f, x0 = (N - body) / 2, y0 = x0 - N * 0.012f;
    ComPtr<ID2D1PathGeometry> squircle = makeSquircle(dev.d2dFactory.Get(), body);
    if (!squircle) return {};
    rt->BeginDraw();
    rt->Clear(D2D1::ColorF(0, 0, 0, 0));
    // Мягкая тень под значком (как у значков в Dock macOS): несколько колец, вниз на 1.5 % стороны
    ComPtr<ID2D1SolidColorBrush> shadow;
    rt->CreateSolidColorBrush(D2D1::ColorF(0, 0, 0, 0.045f), &shadow);
    for (int k = 1; k <= 5; ++k) {
        const float e = N * 0.006f * (float)k, s = (body + e * 2) / body;
        rt->SetTransform(D2D1::Matrix3x2F::Scale(s, s) * D2D1::Matrix3x2F::Translation(x0 - e, y0 - e + N * 0.015f));
        rt->FillGeometry(squircle.Get(), shadow.Get());
    }
    // Подложка: серый, сверху светлее (как градиент значков разделов)
    D2D1_GRADIENT_STOP stops[3] = {{0, D2D1::ColorF(0.70f, 0.71f, 0.74f)}, {0.75f, D2D1::ColorF(0.46f, 0.47f, 0.50f)},
                                   {1, D2D1::ColorF(0.44f, 0.45f, 0.48f)}};
    ComPtr<ID2D1GradientStopCollection> coll;
    ComPtr<ID2D1LinearGradientBrush> grad;
    rt->CreateGradientStopCollection(stops, 3, &coll);
    if (coll)
        rt->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, 0), D2D1::Point2F(0, body)), coll.Get(), &grad);
    rt->SetTransform(D2D1::Matrix3x2F::Translation(x0, y0));
    if (grad) rt->FillGeometry(squircle.Get(), grad.Get());
    // Светлая кромка сверху — блик стекла
    ComPtr<ID2D1SolidColorBrush> rim;
    rt->CreateSolidColorBrush(D2D1::ColorF(1, 1, 1, 0.22f), &rim);
    rt->DrawGeometry(squircle.Get(), rim.Get(), N * 0.006f);
    rt->SetTransform(D2D1::Matrix3x2F::Identity());
    ComPtr<ID2D1SolidColorBrush> white;
    rt->CreateSolidColorBrush(D2D1::ColorF(0.97f, 0.97f, 0.98f), &white);
    drawSettingsGear(rt.Get(), dev.d2dFactory.Get(), white.Get(), N * 0.5f, y0 + body * 0.5f, body);
    if (FAILED(rt->EndDraw())) return {};
    // Пиксели → PNG (из премультиплицированных в обычные)
    WICRect rc{0, 0, (INT)N, (INT)N};
    ComPtr<IWICBitmapLock> lock;
    if (FAILED(bmp->Lock(&rc, WICBitmapLockRead, &lock))) return {};
    UINT size = 0, stride = 0;
    BYTE* data = nullptr;
    lock->GetStride(&stride);
    lock->GetDataPointer(&size, &data);
    if (!data) return {};
    std::vector<uint8_t> px((size_t)N * N * 4);
    for (UINT y = 0; y < N; ++y) memcpy(px.data() + (size_t)y * N * 4, data + (size_t)y * stride, (size_t)N * 4);
    lock.Reset();
    for (size_t i = 0; i + 3 < px.size(); i += 4) {
        const int a = px[i + 3];
        if (a > 0 && a < 255)
            for (int k = 0; k < 3; ++k) px[i + k] = (uint8_t)std::min(255, px[i + k] * 255 / a);
    }
    if (!writePngFile(dev, px, N, N, path)) return {};
    TLOG("settings icon: %s", narrow(path).c_str());
    return path;
}

bool saveIconPng(Device& dev, HICON icon, const std::wstring& path) {
    if (!icon) return false;
    ICONINFO ii{};
    if (!GetIconInfo(icon, &ii)) return false;
    BITMAP bm{};
    GetObjectW(ii.hbmColor ? ii.hbmColor : ii.hbmMask, sizeof(bm), &bm);
    const int w = bm.bmWidth, h = ii.hbmColor ? bm.bmHeight : bm.bmHeight / 2;
    std::vector<uint8_t> px;
    if (w > 0 && h > 0 && ii.hbmColor) {
        BITMAPINFO bi{};
        bi.bmiHeader = {sizeof(BITMAPINFOHEADER), w, -h, 1, 32, BI_RGB};
        px.resize((size_t)w * h * 4);
        HDC dc = GetDC(nullptr);
        GetDIBits(dc, ii.hbmColor, 0, h, px.data(), &bi, DIB_RGB_COLORS);
        bool anyAlpha = false;
        for (size_t i = 3; i < px.size(); i += 4) anyAlpha |= px[i] != 0;
        if (!anyAlpha) {
            // Старый значок без альфы: прозрачность — из маски (1 — прозрачно)
            std::vector<uint8_t> mask((size_t)w * h * 4);
            GetDIBits(dc, ii.hbmMask, 0, h, mask.data(), &bi, DIB_RGB_COLORS);
            for (size_t i = 0; i < px.size(); i += 4) px[i + 3] = mask[i] ? 0 : 255;
        }
        ReleaseDC(nullptr, dc);
    }
    if (ii.hbmColor) DeleteObject(ii.hbmColor);
    if (ii.hbmMask) DeleteObject(ii.hbmMask);
    return !px.empty() && writePngFile(dev, px, (UINT)w, (UINT)h, path);
}

} // namespace tahoe
