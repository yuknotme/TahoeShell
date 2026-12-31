#include "platform/IconLoader.h"
#include "platform/LocalPreview.h"
#include "platform/ShelfImage.h"
#include "core/Log.h"
#include "core/Paths.h"

#include <commoncontrols.h>

namespace tahoe {

namespace {

IconImage fromHBitmap(HBITMAP hbm, bool* hadAlpha = nullptr) {
    IconImage img;
    BITMAP bm{};
    if (!GetObjectW(hbm, sizeof(bm), &bm) || bm.bmWidth <= 0 || bm.bmHeight <= 0 ||
        bm.bmWidth > 2048 || bm.bmHeight > 2048) return img;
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

IconImage loadPng(const std::wstring& path, UINT size) {
    IconImage img;
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return img;
    ComPtr<IWICBitmapDecoder> dec;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec))) return img;
    ComPtr<IWICBitmapFrameDecode> frame;
    if (FAILED(dec->GetFrame(0, &frame))) return img;
    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w,&h)) || !w || !h || uint64_t(w)*h > 48'000'000 || std::max(w,h) > 32768) return {};
    ComPtr<IWICBitmapSource> src(frame);
    if (std::max(w,h) > size) {
        const auto large = std::max(w,h);
        w = std::max(1u, (w * size + large / 2) / large);
        h = std::max(1u, (h * size + large / 2) / large);
        ComPtr<IWICBitmapScaler> scaler;
        if (FAILED(wic->CreateBitmapScaler(&scaler)) ||
            FAILED(scaler->Initialize(frame.Get(),w,h,WICBitmapInterpolationModeFant))) return {};
        src = scaler;
    }
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(src.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0,
                                WICBitmapPaletteTypeCustom))) return {};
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
    if (source.empty() || source.size() > 32768) return {};
    size = std::clamp(size, 16, 1536);
    if (source.starts_with(L"shelf:")) return shelfimage::preview(source.substr(6), size);
    // Значок типа файла по расширению («ext:.txt» — текст из буфера обмена): файла нет, поэтому простой PIDL —
    // оболочка берёт значок по расширению, на диск не обращаясь
    if (source.rfind(L"ext:", 0) == 0) {
        IconImage img;
        if (PIDLIST_ABSOLUTE pidl = SHSimpleIDListFromPath((L"C:\\TahoeShell" + source.substr(4)).c_str())) {
            ComPtr<IShellItemImageFactory> f;
            if (SUCCEEDED(SHCreateItemFromIDList(pidl, IID_PPV_ARGS(&f)))) {
                HBITMAP hbm = nullptr;
                if (SUCCEEDED(f->GetImage(SIZE{size, size}, SIIGBF_ICONONLY, &hbm)) && hbm) {
                    img = fromHBitmap(hbm);
                    DeleteObject(hbm);
                }
            }
            CoTaskMemFree(pidl);
        }
        return img;
    }
    if (source.starts_with(L"preview:") || source.starts_with(L"fileicon:")) {
        const bool photo = source.starts_with(L"preview:");
        const auto path = source.substr(photo ? 8 : 9);
        if (!preview::accessible(path)) return {};
        return loadNow(photo ? L"thumb:" + path : path, size, {});
    }
    if (source.rfind(L"thumb:", 0) == 0) {
        IconImage img;
        ComPtr<IShellItemImageFactory> f;
        if (SUCCEEDED(SHCreateItemFromParsingName(source.substr(6).c_str(), nullptr, IID_PPV_ARGS(&f)))) {
            HBITMAP hbm = nullptr;
            if (SUCCEEDED(f->GetImage(SIZE{size, size}, SIIGBF_RESIZETOFIT, &hbm)) && hbm) {
                img = fromHBitmap(hbm);
                DeleteObject(hbm);
            }
        }
        return img;
    }
    if (source == L"stock:shield" || source == L"stock:folder") {
        // Щит UAC — системный значок (у самого consent.exe значка нет: пустое окно)
        IconImage img;
        SHSTOCKICONINFO si{sizeof(si)};
        HICON icon = nullptr;
        if (SUCCEEDED(SHGetStockIconInfo(source == L"stock:folder" ? SIID_FOLDER : SIID_SHIELD, SHGSI_ICONLOCATION, &si)) &&
            SHDefExtractIconW(si.szPath, si.iIcon, 0, &icon, nullptr, MAKELONG(size, size)) == S_OK && icon) {
            img = fromIconMasked(icon, size);
            DestroyIcon(icon);
        }
        return img;
    }
    const bool isAumid = source.rfind(L"aumid:", 0) == 0;
    // Готовая картинка (например, иконки из MyDockFinder) — рисуется как есть
    std::wstring lower = toLower(source);
    if (lower.size() > 4 && lower.compare(lower.size() - 4, 4, L".png") == 0) return loadPng(source, size);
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
                IconImage img = loadPng(p, size);
                if (img.valid()) return img;
            }
        }
    }

    // 2) Шелл
    IconImage img;
    ComPtr<IShellItemImageFactory> factory;
    if (FAILED(SHCreateItemFromParsingName(parse.c_str(), nullptr, IID_PPV_ARGS(&factory)))) {
        TLOG("icons: cannot resolve item");
        return img;
    }
    HBITMAP hbm = nullptr;
    if (SUCCEEDED(factory->GetImage(SIZE{size, size}, SIIGBF_ICONONLY, &hbm)) && hbm) {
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
    stop();
    queue_ = std::make_shared<Queue>();
    queue_->notify = notifyWindow;
    queue_->pack = std::move(packDir);
    worker_ = std::make_unique<SerialJobs>();
}

void IconLoader::stop() {
    auto q = std::move(queue_);
    if (!q) return;
    {
        std::lock_guard lock(q->mutex);
        q->quit = true;
        q->notify = nullptr;
        q->jobs.clear();
        q->done.clear();
        q->cv.notify_all();
    }
    worker_.reset();
}

uint64_t IconLoader::request(const std::wstring& source, int size) {
    auto q = queue_;
    if (!q || source.empty() || source.size() > 32768) return 0;
    size = std::clamp(size,16,1536);
    std::lock_guard lock(q->mutex);
    if (q->quit || q->outstanding >= 1024) return 0;
    const uint64_t id = nextId_++;
    // Один путь/размер запрашивают одновременно панель, несколько Dock и поиск.
    // Декодируем единожды, но каждое окно получит собственный номер ответа.
    auto match = [&](const Entry& e) {
        if (!e || e->ids.empty() || size != e->size || source != e->source) return false;
        e->ids.push_back(id);
        ++q->outstanding;
        return true;
    };
    if (match(q->active)) return id;
    for (const auto& e : q->done) if (match(e)) return id;
    for (const auto& e : q->jobs) if (match(e)) return id;
    if (!q->busy) {
        if (!worker_->submit([q]{ pump(q); })) return 0;
        q->busy = true;
    }
    q->jobs.push_back(std::make_shared<Job>(Job{source,size,{id},{}}));
    ++q->outstanding;
    return id;
}

void IconLoader::cancel(uint64_t id) {
    auto q = queue_;
    if (!q || !id) return;
    std::lock_guard lock(q->mutex);
    auto remove = [&](const Entry& job) {
        if (!job) return false;
        auto pos = std::find(job->ids.begin(), job->ids.end(), id);
        if (pos == job->ids.end()) return false;
        job->ids.erase(pos);
        --q->outstanding;
        return true;
    };
    // The worker may be decoding q->active outside this lock. Never touch its pixels here.
    if (remove(q->active)) return;
    for (auto* queue : { &q->jobs, &q->done }) {
        for (auto it = queue->begin(); it != queue->end(); ++it) {
            if (!remove(*it)) continue;
            if ((*it)->ids.empty()) {
                if (queue == &q->done) q->bytes -= (*it)->image.pixels.size();
                queue->erase(it);
                q->cv.notify_one();
            }
            return;
        }
    }
}

void IconLoader::deliver(const Callback& cb) {
    auto q = queue_;
    if (!q) return;
    std::deque<Entry> batch;
    {
        std::lock_guard lock(q->mutex);
        batch.swap(q->done);
        q->bytes = 0;
        for (const auto& e : batch) q->outstanding -= e->ids.size();
        q->cv.notify_one();
    }
    for (auto& e : batch) {
        for (uint64_t id : e->ids) {
            if (id == e->ids.back()) cb(id,std::move(e->image));
            else cb(id,e->image); // Dock может оставить себе исходные пиксели
        }
    }
}

void IconLoader::pump(const std::shared_ptr<Queue>& q) {
    std::unique_lock lock(q->mutex);
    while (!q->quit && !q->jobs.empty()) {
        q->cv.wait(lock,[&] { return q->quit || q->jobs.empty() || (q->bytes < (8u<<20) && q->done.size() < 64); });
        if (q->quit || q->jobs.empty()) break;
        auto job = q->active = std::move(q->jobs.front());
        q->jobs.pop_front();
        lock.unlock();
        try { job->image = loadNow(job->source,job->size,q->pack); } catch (...) {}
        lock.lock();
        q->active.reset();
        if (q->quit) break;
        if (job->ids.empty()) continue;
        q->bytes += job->image.pixels.size();
        q->done.push_back(job);
        // Только одно сообщение для всей партии. Если очередь Windows заполнена,
        // ждём место, сохраняя возможность остановиться даже без UI.
        if (q->done.size() == 1) {
            while (!q->quit && !q->done.empty() && q->notify && !PostMessageW(q->notify,WM_APP_ICON_READY,0,0)) {
                if (!IsWindow(q->notify)) { q->quit = true; break; }
                q->cv.wait_for(lock,std::chrono::milliseconds(30));
            }
        }
    }
    q->busy = false;
}

} // namespace tahoe
