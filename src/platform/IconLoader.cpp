#include "platform/IconLoader.h"
#include "platform/ShelfImage.h"
#include "core/Log.h"
#include "core/Paths.h"

#include <commoncontrols.h>

namespace tahoe {

namespace {

IconImage fromHBitmap(HBITMAP hbm, bool* hadAlpha = nullptr) {
    IconImage img;
    BITMAP bm{};
    if (!GetObjectW(hbm, sizeof(bm), &bm)) return img;
    BITMAPINFO bi{};
    bi.bmiHeader.biSize = sizeof(bi.bmiHeader);
    bi.bmiHeader.biWidth = bm.bmWidth;
    bi.bmiHeader.biHeight = -bm.bmHeight; // сверху вниз
    bi.bmiHeader.biPlanes = 1;
    bi.bmiHeader.biBitCount = 32;
    bi.bmiHeader.biCompression = BI_RGB;
    img.width = bm.bmWidth;
    img.height = bm.bmHeight;
    img.pixels.resize((size_t)img.width * img.height * 4);
    HDC dc = GetDC(nullptr);
    int lines = GetDIBits(dc, hbm, 0, bm.bmHeight, img.pixels.data(), &bi, DIB_RGB_COLORS);
    ReleaseDC(nullptr, dc);
    if (lines != bm.bmHeight) return IconImage{};

    // Шелл обычно отдаёт премультиплицированную альфу, но не всегда. Проверяем и чиним.
    bool anyAlpha = false, notPremul = false;
    for (size_t i = 0; i < img.pixels.size(); i += 4) {
        uint8_t a = img.pixels[i + 3];
        if (a) anyAlpha = true;
        if (img.pixels[i] > a || img.pixels[i + 1] > a || img.pixels[i + 2] > a) notPremul = true;
    }
    if (hadAlpha) *hadAlpha = anyAlpha;
    for (size_t i = 0; i < img.pixels.size(); i += 4) {
        if (!anyAlpha) {
            img.pixels[i + 3] = 255;
        } else if (notPremul) {
            uint8_t a = img.pixels[i + 3];
            for (int c = 0; c < 3; ++c) img.pixels[i + c] = (uint8_t)((img.pixels[i + c] * a + 127) / 255);
        }
    }
    return img;
}

IconImage loadPng(const std::wstring& path) {
    IconImage img;
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return img;
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec))) return img;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(dec->GetFrame(0, &frame))) return img;
    ComPtr<IWICFormatConverter> conv;
    wic->CreateFormatConverter(&conv);
    if (FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                WICBitmapPaletteTypeCustom)))
        return img;
    UINT w = 0, h = 0;
    conv->GetSize(&w, &h);
    img.width = (int)w;
    img.height = (int)h;
    img.pixels.resize((size_t)w * h * 4);
    if (FAILED(conv->CopyPixels(nullptr, w * 4, (UINT)img.pixels.size(), img.pixels.data()))) return IconImage{};
    img.fromPack = true;
    return img;
}

// Значок (HICON) в BGRA с честной прозрачностью — и у старых значков с маской вместо альфы: рисуем его на чёрном и на
// белом, разница даёт непрозрачность, а картинка на чёрном — это и есть цвет, умноженный на неё
IconImage fromIconMasked(HICON icon, int size) {
    IconImage img;
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), size, -size, 1, 32, BI_RGB};
    auto render = [&](uint32_t background, std::vector<uint8_t>& out) {
        void* bits = nullptr;
        HDC dc = CreateCompatibleDC(nullptr);
        HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib || !bits) {
            if (dib) DeleteObject(dib);
            DeleteDC(dc);
            return false;
        }
        HGDIOBJ old = SelectObject(dc, dib);
        std::fill_n(static_cast<uint32_t*>(bits), (size_t)size * size, background);
        DrawIconEx(dc, 0, 0, icon, size, size, 0, nullptr, DI_NORMAL);
        GdiFlush();
        out.assign(static_cast<uint8_t*>(bits), static_cast<uint8_t*>(bits) + (size_t)size * size * 4);
        SelectObject(dc, old);
        DeleteObject(dib);
        DeleteDC(dc);
        return true;
    };
    std::vector<uint8_t> onBlack, onWhite;
    if (!render(0xFF000000, onBlack) || !render(0xFFFFFFFF, onWhite)) return img;
    img.width = img.height = size;
    img.pixels.resize((size_t)size * size * 4);
    bool any = false;
    for (size_t i = 0; i < (size_t)size * size; ++i) {
        const int a = std::clamp(255 - ((int)onWhite[i * 4 + 1] - (int)onBlack[i * 4 + 1]), 0, 255);
        any |= a > 0;
        for (int c = 0; c < 3; ++c) img.pixels[i * 4 + c] = (uint8_t)std::min<int>(onBlack[i * 4 + c], a);
        img.pixels[i * 4 + 3] = (uint8_t)a;
    }
    return any ? img : IconImage{};
}

// Старый значок — только маленькие картинки (часто с маской вместо альфы): оболочка отдаёт его крошечным в тонкой
// рамке посреди прозрачного холста или чёрным квадратом. Такой узнаётся по системному
// списку: в большом (256 px) у него — маленькая картинка в левом верхнем углу пустого поля (7-Zip: 2,7–45,40, а у
// Telegram — 13,13–242,243). Тогда берём сам значок (48 px) с прозрачностью по маске.
// force — у картинки оболочки нет альфы вовсе: значок из списка берётся в любом случае
IconImage legacyShellIcon(IShellItem* item, bool force) {
    IconImage img;
    PIDLIST_ABSOLUTE pidl = nullptr;
    if (!item || FAILED(SHGetIDListFromObject(item, &pidl)) || !pidl) return img;
    SHFILEINFOW sfi{};
    const bool found = SHGetFileInfoW(reinterpret_cast<LPCWSTR>(pidl), 0, &sfi, sizeof(sfi), SHGFI_PIDL | SHGFI_SYSICONINDEX) != 0;
    CoTaskMemFree(pidl);
    if (!found) return img;
    auto listIcon = [&](int which) {
        IconImage out;
        ComPtr<IImageList> list;
        if (FAILED(SHGetImageList(which, IID_PPV_ARGS(&list)))) return out;
        HICON icon = nullptr;
        if (FAILED(list->GetIcon(sfi.iIcon, ILD_TRANSPARENT, &icon)) || !icon) return out;
        int cx = 0, cy = 0;
        list->GetIconSize(&cx, &cy);
        if (cx > 0 && cy > 0) out = fromIconMasked(icon, std::min(cx, cy));
        DestroyIcon(icon);
        return out;
    };
    IconImage jumbo = listIcon(SHIL_JUMBO);
    int right = -1, bottom = -1;
    for (int y = 0; y < jumbo.height; ++y)
        for (int x = 0; x < jumbo.width; ++x)
            if (jumbo.pixels[((size_t)y * jumbo.width + x) * 4 + 3] > 16) {
                right = std::max(right, x);
                bottom = std::max(bottom, y);
            }
    if (jumbo.valid() && right < 64 && bottom < 64) return listIcon(SHIL_EXTRALARGE);
    return force ? jumbo : IconImage{};
}

std::wstring sanitize(std::wstring s) {
    for (auto& c : s)
        if (c == L'\\' || c == L'/' || c == L':' || c == L'*' || c == L'?' || c == L'"' || c == L'<' || c == L'>' || c == L'|') c = L'_';
    return s;
}

} // namespace

IconImage IconLoader::loadNow(const std::wstring& source, int size, const std::wstring& packDir) {
    if (source.starts_with(L"shelf:")) return shelfimage::preview(source.substr(6), size);
    // Значок типа файла по расширению («ext:.txt» — текст из буфера обмена): файла нет, поэтому простой PIDL —
    // оболочка берёт значок по расширению, на диск не обращаясь
    if (source.rfind(L"ext:", 0) == 0) {
        IconImage img;
        if (PIDLIST_ABSOLUTE pidl = SHSimpleIDListFromPath((L"C:\\TahoeShell" + source.substr(4)).c_str())) {
            ComPtr<IShellItemImageFactory> f;
            if (SUCCEEDED(SHCreateItemFromIDList(pidl, IID_PPV_ARGS(&f)))) {
                HBITMAP hbm = nullptr;
                if (SUCCEEDED(f->GetImage(SIZE{size, size}, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hbm)) && hbm) {
                    img = fromHBitmap(hbm);
                    DeleteObject(hbm);
                }
            }
            CoTaskMemFree(pidl);
        }
        return img;
    }
    if (source.rfind(L"thumb:", 0) == 0) {
        IconImage img;
        ComPtr<IShellItemImageFactory> f;
        if (SUCCEEDED(SHCreateItemFromParsingName(source.substr(6).c_str(), nullptr, IID_PPV_ARGS(&f)))) {
            HBITMAP hbm = nullptr;
            if (SUCCEEDED(f->GetImage(SIZE{size, size}, SIIGBF_RESIZETOFIT | SIIGBF_BIGGERSIZEOK, &hbm)) && hbm) {
                img = fromHBitmap(hbm);
                DeleteObject(hbm);
            }
        }
        return img;
    }
    if (source == L"stock:shield") {
        // Щит UAC — системный значок (у самого consent.exe значка нет: пустое окно)
        IconImage img;
        SHSTOCKICONINFO si{sizeof(si)};
        HICON icon = nullptr;
        if (SUCCEEDED(SHGetStockIconInfo(SIID_SHIELD, SHGSI_ICONLOCATION, &si)) &&
            SHDefExtractIconW(si.szPath, si.iIcon, 0, &icon, nullptr, MAKELONG(size, size)) == S_OK && icon) {
            img = fromIconMasked(icon, size);
            DestroyIcon(icon);
        }
        return img;
    }
    const bool isAumid = source.rfind(L"aumid:", 0) == 0;
    // Готовая картинка (например, иконки из MyDockFinder) — рисуется как есть
    std::wstring lower = toLower(source);
    if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, L".png") == 0) return loadPng(source);
    std::wstring parse = isAumid ? L"shell:AppsFolder\\" + source.substr(6) : source;

    // 1) Пак пользователя
    if (!packDir.empty()) {
        std::vector<std::wstring> names;
        if (isAumid) {
            names.push_back(sanitize(source.substr(6)));
        } else {
            size_t slash = source.find_last_of(L"\\/");
            std::wstring file = slash == std::wstring::npos ? source : source.substr(slash + 1);
            size_t dot = file.find_last_of(L'.');
            names.push_back(dot == std::wstring::npos ? file : file.substr(0, dot));
        }
        for (auto& n : names) {
            std::wstring p = packDir + L"\\" + n + L".png";
            if (fileExists(p)) {
                IconImage img = loadPng(p);
                if (img.valid()) return img;
            }
        }
    }

    // 2) Шелл
    IconImage img;
    ComPtr<IShellItemImageFactory> factory;
    if (FAILED(SHCreateItemFromParsingName(parse.c_str(), nullptr, IID_PPV_ARGS(&factory)))) {
        TLOG("icons: cannot resolve %s", narrow(parse).c_str());
        return img;
    }
    HBITMAP hbm = nullptr;
    if (SUCCEEDED(factory->GetImage(SIZE{size, size}, SIIGBF_ICONONLY | SIIGBF_BIGGERSIZEOK, &hbm)) && hbm) {
        bool alpha = true;
        img = fromHBitmap(hbm, &alpha);
        DeleteObject(hbm);
        // Старый значок (только маленькие картинки): оболочка рисует его крошечным в тонкой рамке посреди пустого холста
        // или чёрным квадратом — тогда берём сам значок; решает системный список значков (legacyShellIcon)
        ComPtr<IShellItem> item;
        if (SUCCEEDED(factory.As(&item)))
            if (IconImage legacy = legacyShellIcon(item.Get(), !alpha); legacy.valid()) img = std::move(legacy);
    }
    return img;
}

void IconLoader::start(HWND notifyWindow, std::wstring packDir) {
    notify_ = notifyWindow;
    packDir_ = std::move(packDir);
    quit_ = false;
    thread_ = std::thread([this] { worker(); });
}

void IconLoader::stop() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    cv_.notify_all();
    if (thread_.joinable()) thread_.join();
}

uint64_t IconLoader::request(const std::wstring& source, int size) {
    std::lock_guard lock(mutex_);
    uint64_t id = nextId_++;
    jobs_.push_back({id, source, size});
    cv_.notify_one();
    return id;
}

void IconLoader::deliver(const Callback& cb) {
    std::vector<std::pair<uint64_t, IconImage>> done;
    {
        std::lock_guard lock(mutex_);
        done.swap(done_);
    }
    for (auto& [id, img] : done) cb(id, std::move(img));
}

void IconLoader::worker() {
    CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
    for (;;) {
        Job job;
        {
            std::unique_lock lock(mutex_);
            cv_.wait(lock, [&] { return quit_ || !jobs_.empty(); });
            if (quit_) break;
            job = std::move(jobs_.front());
            jobs_.pop_front();
        }
        IconImage img = loadNow(job.source, job.size, packDir_);
        {
            std::lock_guard lock(mutex_);
            done_.emplace_back(job.id, std::move(img));
        }
        PostMessageW(notify_, WM_APP_ICON_READY, 0, 0);
    }
    CoUninitialize();
}

} // namespace tahoe
