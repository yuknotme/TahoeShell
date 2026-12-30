#include "ui/AboutWindow.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "platform/Launcher.h"
#include "platform/SystemControls.h"
#include "render/ColorLab.h"
#include "render/Draw2D.h"
#include "settings/WinSettings.h"

#include <dxgi1_6.h>
#include <wincodec.h>

#include <thread>

namespace tahoe {

namespace {

// Картинка рабочего стола, уменьшенная до width px (для экрана на картинке устройства)
IconImage decodeScaled(const std::wstring& path, UINT width) {
    IconImage img;
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return img;
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec))) return img;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(dec->GetFrame(0, &frame))) return img;
    UINT w = 0, h = 0;
    frame->GetSize(&w, &h);
    if (!w || !h) return img;
    const UINT tw = std::min(w, width), th = std::max(1u, (UINT)((uint64_t)h * tw / w));
    ComPtr<IWICBitmapScaler> scaler;
    wic->CreateBitmapScaler(&scaler);
    if (FAILED(scaler->Initialize(frame.Get(), tw, th, WICBitmapInterpolationModeFant))) return img;
    ComPtr<IWICFormatConverter> conv;
    wic->CreateFormatConverter(&conv);
    if (FAILED(conv->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return img;
    img.width = (int)tw;
    img.height = (int)th;
    img.pixels.resize((size_t)tw * th * 4);
    if (FAILED(conv->CopyPixels(nullptr, tw * 4, (UINT)img.pixels.size(), img.pixels.data()))) return IconImage{};
    return img;
}


// «13th Gen Intel(R) Core(TM) i5-13600KF» → без «(R)», «(TM)» — как у Mac («Intel Core i5»)
std::wstring cleanCpu(std::wstring s) {
    for (const wchar_t* junk : {L"(R)", L"(TM)", L"(tm)", L"(r)"})
        for (size_t at; (at = s.find(junk)) != std::wstring::npos;) s.erase(at, wcslen(junk));
    // «… CPU @ 3.50GHz» у старых Intel — без частоты и «CPU»
    if (const size_t at = s.find(L" @ "); at != std::wstring::npos) s.resize(at);
    if (s.size() > 4 && s.compare(s.size() - 4, 4, L" CPU") == 0) s.resize(s.size() - 4);
    while (!s.empty() && s.back() == L' ') s.pop_back();
    return s;
}

// Видеокарта с наибольшей своей памятью и её память круглыми гигабайтами, как у Mac («Intel HD Graphics 620 1536 МБ»):
// DXGI отдаёт память за вычетом зарезервированного (8 ГБ — «8,34 ГБ» в десятичных), поэтому — до целых ГиБ
std::wstring graphics() {
    ComPtr<IDXGIFactory1> f;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) return win::gpuName();
    std::wstring best;
    SIZE_T bestMem = 0;
    ComPtr<IDXGIAdapter1> a;
    for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i, a.Reset()) {
        DXGI_ADAPTER_DESC1 d{};
        if (FAILED(a->GetDesc1(&d)) || (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)) continue;
        if (!best.empty() && d.DedicatedVideoMemory < bestMem) continue;
        bestMem = d.DedicatedVideoMemory;
        best = d.Description;
    }
    if (best.empty()) return win::gpuName();
    const double gib = bestMem / 1073741824.0;
    // Число и единица — через неразрывный пробел: «8 ГБ» не рвётся по строкам
    if (gib >= 0.9) return best + L" " + lang::number(std::round(gib), 0) + L" " + lang::tr(L"ГБ");
    if (bestMem) return best + L" " + lang::number(bestMem / 1048576.0, 0) + L" " + lang::tr(L"МБ");
    return best;
}

// [M] «2.71 GHz 2-ядерный процессор Intel Core i5»: частота (номинальная, «~MHz» в реестре), число ядер и название без
// «13th Gen» (у Mac — «Intel Core i5»). Частота — с точкой, как у Mac и в русском; 3494 МГц — «3.5 GHz»
std::wstring processor() {
    std::wstring name = cleanCpu(win::cpuName());
    if (const size_t gen = name.find(L" Gen "); gen != std::wstring::npos && gen < 8) name.erase(0, gen + 5);
    DWORD mhz = 0, size = sizeof(mhz);
    RegGetValueW(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"~MHz", RRF_RT_REG_DWORD, nullptr, &mhz, &size);
    DWORD bytes = 0;
    int cores = 0;
    GetLogicalProcessorInformationEx(RelationProcessorCore, nullptr, &bytes);
    std::vector<uint8_t> buf(bytes);
    if (bytes && GetLogicalProcessorInformationEx(RelationProcessorCore, (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)buf.data(), &bytes))
        for (DWORD off = 0; off < bytes;) {
            auto* p = (PSYSTEM_LOGICAL_PROCESSOR_INFORMATION_EX)(buf.data() + off);
            ++cores;
            off += p->Size;
        }
    if (!mhz || !cores) return name;
    const double ghz = mhz / 1000.0, tenth = std::round(ghz * 10) / 10;
    wchar_t num[16];
    swprintf_s(num, std::abs(ghz - tenth) < 0.015 ? L"%.1f" : L"%.2f", std::abs(ghz - tenth) < 0.015 ? tenth : ghz);
    return lang::trf(L"{0} GHz {1}-ядерный процессор {2}", {num, std::to_wstring(cores), name});
}

bool junkSerial(const std::wstring& sn) {
    std::wstring low = sn;
    for (auto& ch : low) ch = (wchar_t)towlower(ch);
    return sn.empty() || low.find(L"serial number") != std::wstring::npos || low.find(L"to be filled") != std::wstring::npos ||
           low.find(L"default string") != std::wstring::npos || low.find(L"o.e.m") != std::wstring::npos || low == L"none";
}

} // namespace

void AboutWindow::openOn(const MonitorInfo& monitor, Backdrop* desktop) {
    if (isOpen()) {
        SetForegroundWindow(inputWindow());
        return;
    }
    const auto& d = env_.cfg->theme().desktopWindows;
    title_.clear(); // у «Об этом Mac» заголовка нет
    collect();
    prepareFor(monitor); // строки раскладываются в px этого монитора — высота окна известна до показа
    const float hPt = layoutRows();
    const float s = env_.cfg->scaleFor(monitor.scale);
    const LONG w = (LONG)std::ceil(d.aboutWidth * s), h = (LONG)std::ceil(hPt * s);
    // [M] Mac ставит окно по середине по ширине и выше середины: верх — в aboutTop доли свободного места экрана
    const RECT& r = monitor.rect;
    const POINT at{(r.left + r.right) / 2 - w / 2, r.top + (LONG)std::round((float)std::max<LONG>(0, (r.bottom - r.top) - h) * d.aboutTop)};
    background_.reset();
    material_.Reset();
    materialFor_ = RECT{};
    source_ = desktop;
    openWindow(monitor, SIZE{(LONG)std::ceil(d.aboutWidth), (LONG)std::ceil(hPt)}, at, desktop);
    loadWallpaper();
    computeMaterial();
    if (!testMode_) SetForegroundWindow(inputWindow());
}

void AboutWindow::collect() {
    // У Mac — модель («MacBook Pro») и её описание («13-inch, 2020, …»); у самосборного ПК — «Настольный компьютер»
    // и системная плата
    model_ = win::productName();
    subtitle_ = win::boardName();
    // Проверка чужих SMBIOS без реестра: TAHOE_ABOUT_TEST="Gigabyte Technology Co., Ltd.|Z390 AORUS ULTRA|…|Z390 AORUS ULTRA-CF"
    wchar_t test[512] = {};
    if (GetEnvironmentVariableW(L"TAHOE_ABOUT_TEST", test, (DWORD)std::size(test))) {
        std::vector<std::wstring> f;
        for (std::wstring s = test;;) {
            const size_t bar = s.find(L'|');
            f.push_back(s.substr(0, bar));
            if (bar == std::wstring::npos) break;
            s.erase(0, bar + 1);
        }
        f.resize(4);
        model_ = win::productNameFrom(f[0], f[1], f[3]);
        subtitle_ = win::boardNameFrom(f[2], f[3]);
    }
    if (subtitle_ == model_) subtitle_.clear();
    laptop_ = sys::powerState().hasBattery;
    const COLORREF back = win::desktopColor();
    desktop_ = Color{GetRValue(back) / 255.0f, GetGValue(back) / 255.0f, GetBValue(back) / 255.0f, 1};
    rows_.clear();
    rows_.push_back({L"Процессор", processor()});
    rows_.push_back({L"Графика", graphics()});
    rows_.push_back({L"Память", win::memoryDescription()});
    if (const std::wstring sn = win::biosSerial(); !junkSerial(sn)) rows_.push_back({L"Серийный номер", sn, true});
    // [M] «macOS — Tahoe 26.7»: у нас «Windows — 11 Pro 25H2» (без номера сборки)
    std::wstring os = win::windowsVersion();
    if (const size_t paren = os.rfind(L" ("); paren != std::wstring::npos) os.resize(paren);
    if (os.rfind(L"Windows ", 0) == 0) os.erase(0, 8);
    rows_.push_back({L"Windows", os});
}

Font AboutWindow::monoFont(float sizePt) const {
    // Серийный номер у Mac — SF Mono; у нас — он, если установлен, иначе моноширинные шрифты Windows
    Font f = design().font(sizePt, scale());
    ComPtr<IDWriteFontCollection> fonts;
    env_.dev->dwrite->GetSystemFontCollection(&fonts);
    for (const wchar_t* family : {L"SF Mono", L"Cascadia Mono", L"Consolas"}) {
        UINT32 index = 0;
        BOOL exists = FALSE;
        if (!fonts || FAILED(fonts->FindFamilyName(family, &index, &exists)) || !exists) continue;
        ComPtr<IDWriteTextFormat> fmt;
        if (SUCCEEDED(env_.dev->dwrite->CreateTextFormat(family, fonts.Get(), DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STYLE_NORMAL,
                                                         DWRITE_FONT_STRETCH_NORMAL, sizePt * scale(), L"", &fmt))) {
            f.format = fmt;
            f.tracking = 0;
            break;
        }
    }
    return f;
}

ComPtr<IDWriteTextLayout> AboutWindow::valueLayout(const Row& r) const {
    // Значение с переносом по словам в колонку; строки — ровно через aboutLine (первая база — на 0.8 строки от верха)
    const auto& d = env_.cfg->theme().desktopWindows;
    const Font f = r.mono ? monoFont(d.aboutTextSize) : design().font(d.aboutTextSize, scale());
    const float w = width_ > 0 ? width_ : pt(d.aboutWidth);
    const float colW = std::max(1.0f, w - pt(d.aboutValueX) - pt(d.aboutValueRight));
    ComPtr<IDWriteTextLayout> lay;
    if (FAILED(env_.dev->dwrite->CreateTextLayout(r.value.c_str(), (UINT32)r.value.size(), f.format.Get(), colW, pt(200), &lay))) return nullptr;
    lay->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    lay->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_LEADING);
    lay->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
    lay->SetLineSpacing(DWRITE_LINE_SPACING_METHOD_UNIFORM, pt(d.aboutLine), pt(d.aboutLine) * 0.8f);
    return lay;
}

float AboutWindow::layoutRows() {
    const auto& d = env_.cfg->theme().desktopWindows;
    float base = d.aboutFirstBaseline; // pt
    float last = base;
    for (Row& r : rows_) {
        r.lines = 1;
        if (auto lay = valueLayout(r)) {
            DWRITE_TEXT_METRICS tm{};
            lay->GetMetrics(&tm);
            r.lines = std::max<int>(1, (int)tm.lineCount);
        }
        r.baseline = base;
        last = base + d.aboutLine * (float)(r.lines - 1);
        base = last + d.aboutLine + d.aboutRowGap;
    }
    buttonTop_ = last + d.aboutButtonGap;
    copyrightTop_ = buttonTop_ + d.aboutCopyrightTop; // база первой строки копирайта
    return copyrightTop_ + d.aboutCopyrightLine + d.aboutBottom;
}

void AboutWindow::loadWallpaper() {
    wallpaper_.Reset();
    const uint64_t gen = ++wallpaperGen_;
    const std::wstring path = win::monitorWallpaper(monitor_.rect);
    wallpaperFromDesktop_ = path.empty();
    if (path.empty()) return; // живые обои (Wallpaper Engine): файла нет — картинка из фона рабочего стола (computeMaterial)
    if (!app_) return;
    const UINT px = (UINT)std::ceil(pt(env_.cfg->theme().desktopWindows.aboutImageWidth) * 2);
    HWND app = app_;
    std::thread([this, path, px, gen, app] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        IconImage img = decodeScaled(path, px);
        CoUninitialize();
        auto* fn = new std::function<void()>([this, img = std::move(img), gen] {
            if (gen != wallpaperGen_) return;
            wallpaper_ = makeBitmap(img);
            invalidate();
        });
        if (!PostMessageW(app, WM_APP_DESKTOP, 0, reinterpret_cast<LPARAM>(fn))) delete fn;
    }).detach();
}

namespace {
// Уровень mip своей области фона — на процессор (BGRA плотно); уровень — самый мелкий, где клетка не больше maxCell px.
// false — кадра в области ещё нет
bool readRegion(Device& dev, Backdrop& b, int region, float maxCell, std::vector<uint8_t>& px, UINT& W, UINT& H, float& cell) {
    ID3D11Texture2D* tex = b.regionTexture(region);
    const SIZE rs = b.regionSize(region);
    if (!tex || rs.cx <= 0 || rs.cy <= 0) return false;
    D3D11_TEXTURE2D_DESC td{};
    tex->GetDesc(&td);
    UINT level = 0;
    while (level + 1 < td.MipLevels && (float)(1u << (level + 1)) <= maxCell) ++level;
    cell = (float)(1u << level);
    W = std::max(1u, (UINT)rs.cx >> level);
    H = std::max(1u, (UINT)rs.cy >> level);
    D3D11_TEXTURE2D_DESC sd{};
    sd.Width = W;
    sd.Height = H;
    sd.MipLevels = sd.ArraySize = 1;
    sd.Format = td.Format;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    ComPtr<ID3D11Texture2D> staging;
    if (FAILED(dev.d3d->CreateTexture2D(&sd, nullptr, &staging))) return false;
    const D3D11_BOX box{0, 0, 0, W, H, 1};
    dev.ctx->CopySubresourceRegion(staging.Get(), 0, 0, 0, 0, tex, level, &box);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(dev.ctx->Map(staging.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    px.resize((size_t)W * H * 4);
    for (UINT y = 0; y < H; ++y) memcpy(&px[(size_t)y * W * 4], static_cast<const uint8_t*>(m.pData) + (size_t)y * m.RowPitch, (size_t)W * 4);
    dev.ctx->Unmap(staging.Get(), 0);
    return true;
}
} // namespace

bool AboutWindow::computeMaterial() {
    if (!source_ || !isOpen()) return false;
    computedAt_ = GetTickCount64();
    frameDirty_ = false;
    const auto& d = env_.cfg->theme().desktopWindows;
    const RECT win = contentRect();
    const float sigma = std::max(1.0f, pt(d.aboutBlur));
    // Своя область фона — окно с запасом 2.5σ (обои за краями окна тоже окрашивают его, как у Mac)
    const LONG pad = (LONG)std::ceil(sigma * 2.5f);
    RECT big{win.left - pad, win.top - pad, win.right + pad, win.bottom + pad};
    IntersectRect(&big, &big, &monitor_.rect);
    if (IsRectEmpty(&big)) return false;
    if (regionOn_ != source_) {
        if (regionOn_) {
            regionOn_->removeRegion(region_);
            regionOn_->removeRegion(picRegion_);
        }
        // Новый кадр рабочего стола (живые обои) — пересчитать фон окна (и картинку устройства)
        auto dirty = [this] {
            frameDirty_ = true;
            invalidate();
        };
        region_ = source_->addRegion(dirty);
        picRegion_ = source_->addRegion(dirty);
        regionOn_ = source_;
    }
    RECT rel = big;
    OffsetRect(&rel, -monitor_.rect.left, -monitor_.rect.top);
    source_->setRegionRect(region_, rel);
    RECT mon = monitor_.rect;
    OffsetRect(&mon, -monitor_.rect.left, -monitor_.rect.top);
    source_->setRegionRect(picRegion_, wallpaperFromDesktop_ ? mon : RECT{});
    source_->update();
    // Картинка устройства из рабочего стола (у обоев нет файла): весь монитор, ~2 px картинки на pt экрана устройства
    if (wallpaperFromDesktop_) {
        std::vector<uint8_t> px;
        UINT pw = 0, ph = 0;
        float pc = 1;
        const float want = (float)(monitor_.rect.right - monitor_.rect.left) / std::max(1.0f, pt(d.aboutImageWidth) * 2);
        if (readRegion(*env_.dev, *source_, picRegion_, std::max(1.0f, want), px, pw, ph, pc)) {
            IconImage img;
            img.width = (int)pw;
            img.height = (int)ph;
            img.pixels = std::move(px);
            for (size_t i = 3; i < img.pixels.size(); i += 4) img.pixels[i] = 255;
            wallpaper_ = makeBitmap(img);
        }
    }
    // Уровень mip: клетка ≈ σ/8 px — гаусс на процессоре остаётся дешёвым, а размытие гладким
    std::vector<uint8_t> raw;
    UINT W = 0, H = 0;
    float cell = 1;
    if (!readRegion(*env_.dev, *source_, region_, sigma / 8, raw, W, H, cell)) return false;
    // В линейном свете (как среднее у «Системных настроек»)
    std::vector<float> img((size_t)W * H * 3);
    for (size_t i = 0; i < (size_t)W * H; ++i)
        for (int c = 0; c < 3; ++c) img[i * 3 + c] = srgbToLinear(raw[i * 4 + 2 - c] / 255.0f); // BGRA
    // Гаусс по строкам и столбцам; за краем — крайняя клетка
    const float st = sigma / cell;
    const int r = std::max(1, (int)std::ceil(st * 3));
    std::vector<float> k((size_t)r * 2 + 1);
    float ks = 0;
    for (int i = -r; i <= r; ++i) ks += k[(size_t)(i + r)] = std::exp(-0.5f * (i / st) * (i / st));
    for (float& v : k) v /= ks;
    std::vector<float> tmp(img.size());
    auto pass = [&](const std::vector<float>& in, std::vector<float>& out, bool horizontal) {
        for (UINT y = 0; y < H; ++y)
            for (UINT x = 0; x < W; ++x) {
                float acc[3] = {0, 0, 0};
                for (int i = -r; i <= r; ++i) {
                    const int sx = horizontal ? std::clamp((int)x + i, 0, (int)W - 1) : (int)x;
                    const int sy = horizontal ? (int)y : std::clamp((int)y + i, 0, (int)H - 1);
                    const float* p = &in[((size_t)sy * W + sx) * 3];
                    for (int c = 0; c < 3; ++c) acc[c] += p[c] * k[(size_t)(i + r)];
                }
                for (int c = 0; c < 3; ++c) out[((size_t)y * W + x) * 3 + c] = acc[c];
            }
    };
    pass(img, tmp, true);
    pass(tmp, img, false);
    // Клетки под окном → цвет фона окна (CIELAB, aboutLab*)
    const float* lab = env_.cfg->isDark() ? d.aboutLabDark : d.aboutLabLight;
    const float ox = (float)(win.left - big.left) / cell, oy = (float)(win.top - big.top) / cell;
    const UINT ow = (UINT)std::ceil((win.right - win.left) / cell) + 2, oh = (UINT)std::ceil((win.bottom - win.top) / cell) + 2;
    std::vector<uint8_t> out((size_t)ow * oh * 4);
    double sum[3] = {0, 0, 0};
    for (UINT y = 0; y < oh; ++y)
        for (UINT x = 0; x < ow; ++x) {
            // Клетка картинки x — точка окна (x − 0.5)·cell: картинка рисуется со сдвигом на полклетки (drawBody)
            const int sx = std::clamp((int)std::floor(ox + (float)x - 0.5f), 0, (int)W - 1);
            const int sy = std::clamp((int)std::floor(oy + (float)y - 0.5f), 0, (int)H - 1);
            const float* p = &img[((size_t)sy * W + sx) * 3];
            const Lab l = toLab(Color{linearToSrgb(p[0]), linearToSrgb(p[1]), linearToSrgb(p[2]), 1});
            const Color c = fromLab(Lab{lab[0] * l.L + lab[1], lab[2] * l.a + lab[3], lab[2] * l.b + lab[4]});
            uint8_t* q = &out[((size_t)y * ow + x) * 4];
            q[0] = (uint8_t)std::lround(std::clamp(c.b, 0.0f, 1.0f) * 255);
            q[1] = (uint8_t)std::lround(std::clamp(c.g, 0.0f, 1.0f) * 255);
            q[2] = (uint8_t)std::lround(std::clamp(c.r, 0.0f, 1.0f) * 255);
            q[3] = 255;
            sum[0] += c.r, sum[1] += c.g, sum[2] += c.b;
        }
    material_.Reset();
    env_.dev->d2d->CreateBitmap(D2D1::SizeU(ow, oh), out.data(), ow * 4,
                                D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)), &material_);
    materialCell_ = cell;
    materialFor_ = win;
    // Под картинкой — тот же цвет в среднем: стекло окна (тень и края при появлении)
    const double n = std::max(1.0, (double)ow * oh);
    background_ = Color{(float)(sum[0] / n), (float)(sum[1] / n), (float)(sum[2] / n), 1};
    invalidate();
    return material_ != nullptr;
}

void AboutWindow::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float a) {
    // Окно сдвинули, кадра фона ещё не было — фон заново; пришёл новый кадр рабочего стола — не чаще aboutRefresh
    const RECT now = contentRect();
    const bool frame = frameDirty_ && GetTickCount64() - computedAt_ >= (ULONGLONG)(env_.cfg->theme().desktopWindows.aboutRefresh * 1000);
    if (!material_ || !EqualRect(&now, &materialFor_) || frame) computeMaterial();
    TahoeWindow::drawGlass(rtv, w, h, bg, a);
}

void AboutWindow::onRelocated(Backdrop* b) {
    TahoeWindow::onRelocated(b);
    source_ = b;
    background_.reset();
    material_.Reset();
    materialFor_ = RECT{};
    layoutRows();
    loadWallpaper();
    computeMaterial();
}

void AboutWindow::onHide() {
    TahoeWindow::onHide();
    if (regionOn_ && region_ >= 0) regionOn_->setRegionRect(region_, RECT{}); // области больше не нужны
    if (regionOn_ && picRegion_ >= 0) regionOn_->setRegionRect(picRegion_, RECT{});
}

// ───────────────────────────── рисование ─────────────────────────────

void AboutWindow::drawBody(ID2D1DeviceContext* d2d, float a) {
    const auto& d = env_.cfg->theme().desktopWindows;
    const Palette& pal = env_.cfg->palette();
    auto P = [&](float v) { return pt(v); };
    const float cx = width_ / 2;
    // Строка по базовой линии (px): x — левый край, по середине или правый край — по выравниванию шрифта
    auto textAt = [&](const Font& f, const std::wstring& t, float x, float baseline, float boxW, Color c, bool raw) {
        if (t.empty()) return;
        auto lay = raw ? design().layoutRaw(f, t, boxW, f.lineHeight * 2) : design().layout(f, t, boxW, f.lineHeight * 2);
        if (!lay) return;
        DWRITE_LINE_METRICS lm{};
        UINT32 n = 0;
        lay->GetLineMetrics(&lm, 1, &n);
        DWRITE_TEXT_METRICS tm{};
        lay->GetMetrics(&tm);
        d2d->DrawTextLayout(D2D1::Point2F(x, baseline - (tm.top + lm.baseline)), lay.Get(), col(c, a));
    };

    // Фон окна [M] как у Mac — размытые обои под окном (computeMaterial), по форме окна
    if (material_) {
        auto clip = makeContinuousRect(env_.dev->d2dFactory.Get(), D2D1::RectF(0, 0, width_, height_), P(d.radius),
                                       env_.cfg->theme().cornerExponent);
        ComPtr<ID2D1Layer> layer;
        d2d->CreateLayer(&layer);
        d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), clip.Get()), layer.Get());
        const D2D1_SIZE_U bs = material_->GetPixelSize();
        const float c = materialCell_;
        d2d->DrawBitmap(material_.Get(), D2D1::RectF(-c / 2, -c / 2, bs.width * c - c / 2, bs.height * c - c / 2), a,
                        D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        d2d->PopLayer();
    }

    // Картинка устройства: монитор (или ноутбук) с обоями рабочего стола на экране [M] у Mac — само устройство с его
    // экраном; ширина aboutImageWidth, верх — aboutImageTop
    {
        const float W = P(d.aboutImageWidth), top = P(d.aboutImageTop);
        const Color bezelC{0.07f, 0.07f, 0.08f, 1}, silver{0.72f, 0.73f, 0.75f, 1}, silverDark{0.55f, 0.56f, 0.58f, 1};
        RectF bez;
        if (laptop_) {
            const float lw = W * 0.86f;
            bez = RectF{cx - lw / 2, top, lw, lw * 0.64f};
        } else {
            bez = RectF{cx - W / 2, top, W, W * 0.56f};
        }
        d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(bez), P(laptop_ ? 5.f : 4.f), P(laptop_ ? 5.f : 4.f)), col(bezelC, a));
        const float inset = P(laptop_ ? 4.f : 3.f);
        const RectF scr{bez.x + inset, bez.y + inset, bez.w - inset * 2, bez.h - inset * 2 - (laptop_ ? P(2) : 0)};
        if (wallpaper_) {
            const D2D1_SIZE_F bs = wallpaper_->GetSize();
            const float k = std::max(scr.w / std::max(1.0f, bs.width), scr.h / std::max(1.0f, bs.height));
            const float sw = bs.width * k, sh = bs.height * k;
            d2d->PushAxisAlignedClip(toD2D(scr), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
            d2d->DrawBitmap(wallpaper_.Get(), D2D1::RectF(scr.cx() - sw / 2, scr.cy() - sh / 2, scr.cx() + sw / 2, scr.cy() + sh / 2), a,
                            D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
            d2d->PopAxisAlignedClip();
        } else {
            d2d->FillRectangle(toD2D(scr), col(desktop_, a));
        }
        if (laptop_) {
            // Корпус: тонкая серебристая полоса шире крышки, посередине — выемка для пальца
            const RectF base{cx - W / 2, bez.bottom(), W, P(5)};
            d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(base), P(2.5f), P(2.5f)), col(silver, a));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - P(12), base.y, cx + P(12), base.y + P(2)), P(1), P(1)), col(silverDark, a));
        } else {
            // Ножка и подставка
            d2d->FillRectangle(D2D1::RectF(cx - P(9), bez.bottom(), cx + P(9), bez.bottom() + P(7)), col(silverDark, a));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(cx - P(26), bez.bottom() + P(7), cx + P(26), bez.bottom() + P(10)), P(1.5f), P(1.5f)),
                                      col(silver, a));
        }
    }

    // Модель и её описание — по середине. Не помещается (длинное имя производителя и платы) — шрифт мельче, но не меньше
    // aboutTitleMinScale, дальше — «…»: раньше строка вылезала за края окна (снимок второго ПК 29.10.2026)
    const float inset = P(d.aboutTitleInset), fitW = std::max(1.0f, width_ - 2 * inset);
    auto fitted = [&](float sizePt, DWRITE_FONT_WEIGHT w, const std::wstring& t, bool raw) {
        Font f = design().font(sizePt, scale(), w, TextAlign::Center);
        const float tw = t.empty() ? 0 : raw ? design().measureRaw(f, t) : design().measure(f, t);
        if (tw > fitW) f = design().font(sizePt * std::max(d.aboutTitleMinScale, fitW / tw), scale(), w, TextAlign::Center);
        return f;
    };
    auto centered = [&](const Font& f, const std::wstring& t, float baseline, Color c, bool raw) {
        if (t.empty()) return;
        auto lay = raw ? design().layoutRaw(f, t, fitW, f.lineHeight * 2) : design().layout(f, t, fitW, f.lineHeight * 2);
        if (!lay) return;
        lay->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        ComPtr<IDWriteInlineObject> dots;
        env_.dev->dwrite->CreateEllipsisTrimmingSign(f.format.Get(), &dots);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        lay->SetTrimming(&trim, dots.Get());
        DWRITE_LINE_METRICS lm{};
        UINT32 n = 0;
        lay->GetLineMetrics(&lm, 1, &n);
        DWRITE_TEXT_METRICS tm{};
        lay->GetMetrics(&tm);
        d2d->DrawTextLayout(D2D1::Point2F(inset, baseline - (tm.top + lm.baseline)), lay.Get(), col(c, a));
    };
    const bool rawModel = model_ != L"Настольный компьютер" && model_ != L"Ноутбук";
    centered(fitted(d.aboutTitleSize, DWRITE_FONT_WEIGHT_BOLD, model_, rawModel), model_, P(d.aboutTitleBaseline), pal.label, rawModel);
    centered(fitted(d.aboutSubtitleSize, DWRITE_FONT_WEIGHT_REGULAR, subtitle_, true), subtitle_, P(d.aboutSubtitleBaseline),
             pal.tertiaryLabel, true);

    // Строки: подпись по правому краю колонки, значение — тусклее, с переносом
    Font label = design().font(d.aboutTextSize, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Trailing);
    for (const Row& r : rows_) {
        textAt(label, lang::tr(r.label), 0, P(r.baseline), P(d.aboutLabelRight), pal.label, false);
        if (auto lay = valueLayout(r))
            d2d->DrawTextLayout(D2D1::Point2F(P(d.aboutValueX), P(r.baseline) - P(d.aboutLine) * 0.8f), lay.Get(), col(pal.secondaryLabel, a));
    }

    // «Подробнее…»
    Font btn = design().font(d.aboutButtonTextSize, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
    // [M] у английского Mac — «More Info…» (не «Details…», как кнопки «Подробнее…» в настройках)
    const std::wstring more = lang::trc(L"об этом", L"Подробнее…");
    const float bw = std::ceil(design().measureRaw(btn, more)) + P(d.aboutButtonPadH) * 2;
    button_ = RectF{std::round(cx - bw / 2), P(buttonTop_), bw, P(d.aboutButtonHeight)};
    const bool dark = env_.cfg->isDark();
    const Color fill = dark ? Color{1, 1, 1, pressed_ ? 0.22f : 0.1f} : Color{0, 0, 0, pressed_ ? 0.14f : 0.06f};
    d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(button_), P(d.aboutButtonRadius), P(d.aboutButtonRadius)), col(fill, a));
    design().drawTextRaw(d2d, btn, more, toD2D(button_), col(pal.label, a));

    // Копирайт — как у Mac («™ и © 1983–2026 Apple Inc.»), у нас — Windows
    SYSTEMTIME now{};
    GetLocalTime(&now);
    Font copy = design().font(d.aboutCopyrightSize, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
    textAt(copy, lang::trf(L"™ и © 1985–{0} Microsoft Corporation.", {std::to_wstring(now.wYear)}), 0, P(copyrightTop_), width_,
           pal.tertiaryLabel, true);
    textAt(copy, L"Все права защищены.", 0, P(copyrightTop_ + d.aboutCopyrightLine), width_, pal.tertiaryLabel, false);
}

// ───────────────────────────── мышь ─────────────────────────────

bool AboutWindow::bodyMouse(UINT msg, POINT p) {
    const bool on = button_.contains((float)p.x, (float)p.y);
    switch (msg) {
    case WM_LBUTTONDOWN:
        if (!on) return false; // остальное — окно тянется за любое место
        pressed_ = true;
        invalidate();
        return true;
    case WM_MOUSEMOVE:
        return pressed_;
    case WM_LBUTTONUP: {
        if (!pressed_) return false;
        pressed_ = false;
        invalidate();
        // [M] «Подробнее…» — «Системные настройки» на странице «Описание» (окно «Об этом Mac» остаётся)
        if (on && !testMode_) openSettingsApp(L"general/about");
        return true;
    }
    default: return false;
    }
}

bool AboutWindow::testPressButton() {
    testMode_ = true;
    const POINT c{(LONG)button_.cx(), (LONG)button_.cy()};
    bodyMouse(WM_LBUTTONDOWN, c);
    const bool was = pressed_;
    bodyMouse(WM_LBUTTONUP, c);
    return was;
}

} // namespace tahoe
