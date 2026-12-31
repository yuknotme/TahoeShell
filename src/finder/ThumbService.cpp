// Значки строк Finder (finder/ThumbService.h)
#include "finder/ThumbService.h"
#include "core/Log.h"
#include "platform/AppleIcons.h"
#include "platform/LocalPreview.h"

#include <commoncontrols.h>

namespace tahoe::finder {

namespace {

// Какие значки типов уже приготовлены (на весь процесс; потоки обхода разных окон — одновременно). Намеренно не
// освобождается: брошенный поток обхода может дожить до выхода процесса
struct Prepared {
    std::mutex m;
    std::set<std::wstring> keys;
    // Номер «эпохи» значков: releaseAll (окон не осталось — картинки отпущены) начинает новую. Обход, начатый в прошлой,
    // ключи не занимает — его ответ мог уйти уже закрытому окну, и ключ остался бы без картинки
    uint64_t epoch = 1;
};
Prepared& prepared() {
    static Prepared* p = new Prepared;
    return *p;
}

// Значок (HICON) в BGRA с честной прозрачностью — и у старых значков с маской вместо альфы: рисуем на чёрном и на
// белом, разница даёт непрозрачность (как AppWindow::fileIconPixels)
bool iconToPixels(HICON icon, int size, IconPixels& out) {
    if (!icon || size <= 0) return false;
    BITMAPINFO bi{};
    bi.bmiHeader = {sizeof(BITMAPINFOHEADER), size, -size, 1, 32, BI_RGB};
    auto render = [&](uint32_t background, std::vector<uint8_t>& px) {
        void* bits = nullptr;
        HDC dc = CreateCompatibleDC(nullptr);
        HBITMAP dib = CreateDIBSection(dc, &bi, DIB_RGB_COLORS, &bits, nullptr, 0);
        if (!dib || !bits) {
            DeleteDC(dc);
            return false;
        }
        HGDIOBJ old = SelectObject(dc, dib);
        std::fill_n(static_cast<uint32_t*>(bits), (size_t)size * size, background);
        DrawIconEx(dc, 0, 0, icon, size, size, 0, nullptr, DI_NORMAL);
        GdiFlush();
        px.assign(static_cast<uint8_t*>(bits), static_cast<uint8_t*>(bits) + (size_t)size * size * 4);
        SelectObject(dc, old);
        DeleteObject(dib);
        DeleteDC(dc);
        return true;
    };
    std::vector<uint8_t> onBlack, onWhite;
    if (!render(0xFF000000, onBlack) || !render(0xFFFFFFFF, onWhite)) return false;
    out.w = out.h = size;
    out.bgra.resize((size_t)size * size * 4);
    bool any = false;
    for (size_t i = 0; i < (size_t)size * size; ++i) {
        const int a = std::clamp(255 - ((int)onWhite[i * 4 + 1] - (int)onBlack[i * 4 + 1]), 0, 255);
        any |= a > 0;
        for (int c = 0; c < 3; ++c) out.bgra[i * 4 + c] = a ? (uint8_t)std::min(255, onBlack[i * 4 + c] * 255 / a) : 0;
        out.bgra[i * 4 + 3] = (uint8_t)a;
    }
    if (!any) out.bgra.clear();
    return any;
}

// Системный список значков нужного размера: px ≤ 16 — маленький (рисован под 16), ≤ 32 — большой, иначе 48. Рисуем в
// его родном размере — уменьшает D2D (высоким качеством), а не GDI
bool systemIcon(int index, int px, IconPixels& out) {
    const int list = px <= 16 ? SHIL_SMALL : px <= 32 ? SHIL_LARGE : SHIL_EXTRALARGE;
    ComPtr<IImageList> il;
    if (index < 0 || FAILED(SHGetImageList(list, IID_PPV_ARGS(&il)))) return false;
    int cx = 0, cy = 0;
    il->GetIconSize(&cx, &cy);
    HICON icon = nullptr;
    if (FAILED(il->GetIcon(index, ILD_TRANSPARENT, &icon)) || !icon) return false;
    const bool ok = iconToPixels(icon, std::max(cx, cy), out);
    DestroyIcon(icon);
    return ok;
}

// PNG (значок папки Mac) → BGRA без умножения на альфу
bool pngPixels(const std::wstring& path, IconPixels& out) {
    ComPtr<IWICImagingFactory> wic;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnLoad, &dec)) ||
        FAILED(dec->GetFrame(0, &frame)) || FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(frame.Get(), GUID_WICPixelFormat32bppBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return false;
    UINT w = 0, h = 0;
    if(FAILED(conv->GetSize(&w,&h)) || !w || !h || w>512 || h>512) return false;
    out.w = (int)w;
    out.h = (int)h;
    out.bgra.resize((size_t)w * h * 4);
    return SUCCEEDED(conv->CopyPixels(nullptr, w * 4, (UINT)out.bgra.size(), out.bgra.data()));
}

std::wstring pxSuffix(int px) { return L"@" + std::to_wstring(px); }

} // namespace

std::wstring ownIconKey(const Item& it, int px) { return L"file:" + it.path + L"|" + std::to_wstring(it.modified.dwHighDateTime) + L"." +
    std::to_wstring(it.modified.dwLowDateTime) + L"." + std::to_wstring(it.size) + pxSuffix(px); }

std::wstring typeIconKey(const Item& it, int px) {
    if (it.folder) return L"dir:" + std::wstring(it.folderKind.begin(), it.folderKind.end()) + pxSuffix(px);
    return L"ext:" + it.ext + pxSuffix(px);
}

uint64_t typeIconEpoch() {
    Prepared& p = prepared();
    std::lock_guard lock(p.m);
    return p.epoch;
}

void prepareTypeIcons(const std::vector<Item>& items, int px, const std::string& folderColor, std::vector<IconPixels>& out, uint64_t epoch) {
    // Каких типов ещё нет — по одному на тип; ключ занимается сразу (другой поток обхода не будет готовить тот же).
    // Обход прошлой эпохи (начат до releaseAll) готовит свои значки, не занимая ключей
    std::vector<const Item*> todo;
    {
        Prepared& p = prepared();
        std::lock_guard lock(p.m);
        std::set<std::wstring> mine;
        for (const Item& it : items) {
            const std::wstring key = typeIconKey(it, px);
            if (epoch!=p.epoch || todo.size()>=96) break;
            if (!p.keys.count(key) && mine.insert(key).second) todo.push_back(&it);
        }
    }
    for (const Item* it : todo) {
        IconPixels pix;
        pix.key = typeIconKey(*it, px);
        bool ok = false;
        if (it->folder) {
            // Папка Mac из выгрузки (у «Документов», «Загрузок», «Рабочего стола», домашней — свои); нет — папка Windows
            const std::wstring png = appleicons::folder(it->folderKind, folderColor, px);
            ok = !png.empty() && pngPixels(png, pix);
        }
        if (!ok) {
            // Значок типа без чтения файла: «такой файл» по расширению (или «папка») — индекс системного списка
            SHFILEINFOW sfi{};
            const std::wstring probe = it->folder ? L"folder" : L"file" + it->ext;
            if (SHGetFileInfoW(probe.c_str(), it->folder ? FILE_ATTRIBUTE_DIRECTORY : FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi),
                               SHGFI_SYSICONINDEX | SHGFI_USEFILEATTRIBUTES))
                ok = systemIcon(sfi.iIcon, px, pix);
        }
        if (ok) out.push_back(std::move(pix));
        else TLOG("finder: no type icon for %s", narrow(pix.key).c_str());
    }
}

void ThumbService::start(HWND notify,ID2D1DeviceContext* d2d) {
    stop();d2d_=d2d;
    if(notify && d2d_) loader_.start(notify,{});
}
void ThumbService::stop() {
    loader_.stop();releaseAll();d2d_=nullptr;
}
ID2D1Bitmap* ThumbService::bitmap(const std::wstring& key) {
    auto it=bitmaps_.find(key);
    if(it==bitmaps_.end()) return nullptr;
    it->second.used=++age_;
    return it->second.value.Get();
}
void ThumbService::add(const std::wstring& key,int w,int h,const std::vector<uint8_t>& pixels,bool type) {
    if(!d2d_ || key.empty() || w<1 || h<1 || w>1536 || h>1536 || pixels.size()!=size_t(w)*h*4 || bitmap(key)) return;
    ComPtr<ID2D1Bitmap> bmp;
    if(FAILED(d2d_->CreateBitmap(D2D1::SizeU(w,h),pixels.data(),w*4,
        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM,D2D1_ALPHA_MODE_PREMULTIPLIED)),&bmp))) return;
    while(!bitmaps_.empty() && (bytes_+pixels.size()>budget || bitmaps_.size()>=limit)) {
        auto cold=std::min_element(bitmaps_.begin(),bitmaps_.end(),[](const auto& a,const auto& b){return a.second.used<b.second.used;});
        bytes_-=cold->second.bytes;
        {auto& p=prepared();std::lock_guard lock(p.m);p.keys.erase(cold->first);}
        bitmaps_.erase(cold);
    }
    bitmaps_[key]={std::move(bmp),pixels.size(),++age_};
    bytes_+=pixels.size();
    if(type) {auto& p=prepared();std::lock_guard lock(p.m);p.keys.insert(key);}
    const auto listeners=listeners_;
    for(const auto& [who,fn]:listeners) if(fn) fn(key);
}
void ThumbService::request(std::wstring key,std::wstring source,int px,const void* owner,uint64_t generation) {
    if(!d2d_ || source.empty()) return;
    if(auto wait=pending_.find(key);wait!=pending_.end()) {
        requests_.at(wait->second).subscribers[owner]=generation;
        return;
    }
    if(auto it=failed_.find(key);it!=failed_.end() && it->second>GetTickCount64()) return;
    if(requests_.size()>=maxPending) return;
    auto id=loader_.request(source,px);
    if(!id) return;
    pending_[key]=id;
    requests_[id]={std::move(key),{{owner,generation}}};
}
ID2D1Bitmap* ThumbService::iconFor(const Item& it,int px,const void* owner,uint64_t generation) {
    if(it.ownIcon) {
        auto key=ownIconKey(it,px);
        if(auto bmp=bitmap(key)) return bmp;
        request(key,L"fileicon:"+it.path,px,owner,generation);
    }
    auto key=typeIconKey(it,px);
    if(auto bmp=bitmap(key)) return bmp;
    request(key,it.folder?L"stock:folder":L"ext:"+(it.ext.empty()?std::wstring(L".file"):it.ext),px,owner,generation);
    return nullptr;
}
ID2D1Bitmap* ThumbService::imageFor(const Item& it,int px,const void* owner,uint64_t generation) {
    if(it.folder || it.link || it.path.empty() || !preview::present(it.attrs) || it.path.starts_with(L"\\\\")) return nullptr;
    px=std::clamp(px,64,1280);
    auto key=L"photo:"+ownIconKey(it,px);
    if(auto bmp=bitmap(key)) return bmp;
    request(key,L"preview:"+it.path,px,owner,generation);
    return nullptr;
}
void ThumbService::cancel(const void* owner,uint64_t keep) {
    for(auto it=requests_.begin();it!=requests_.end();) {
        auto& map=it->second.subscribers;
        if(auto who=map.find(owner);who!=map.end() && (!keep || who->second!=keep)) map.erase(who);
        if(map.empty()) {
            loader_.cancel(it->first);pending_.erase(it->second.key);
            it=requests_.erase(it);
        } else ++it;
    }
}
void ThumbService::deliver() {
    loader_.deliver([&](uint64_t id,IconImage image) {
        auto it=requests_.find(id);
        if(it==requests_.end()) return;
        auto key=std::move(it->second.key);
        pending_.erase(key);requests_.erase(it);
        if(!image.valid()) {
            if(failed_.size()>=256) failed_.erase(failed_.begin());
            failed_[key]=GetTickCount64()+30000;
            return;
        }
        failed_.erase(key);
        add(key,image.width,image.height,image.pixels,key.starts_with(L"ext:") || key.starts_with(L"dir:"));
    });
}
void ThumbService::listen(const void* who,std::function<void(const std::wstring&)> fn) {
    unlisten(who);listeners_.emplace_back(who,std::move(fn));
}
void ThumbService::unlisten(const void* who) {
    cancel(who,0);
    std::erase_if(listeners_,[who](const auto& l){return l.first==who;});
}
void ThumbService::addPrepared(std::vector<IconPixels>& icons) {
    for(auto& p:icons) {
        if(p.w<=0 || p.h<=0 || p.w>512 || p.h>512 || p.bgra.size()!=size_t(p.w)*p.h*4) continue;
        for(size_t i=0;i<p.bgra.size();i+=4)
            for(size_t c=0;c<3;++c) p.bgra[i+c]=uint8_t((unsigned(p.bgra[i+c])*p.bgra[i+3]+127)/255);
        add(p.key,p.w,p.h,p.bgra,true);
    }
    icons.clear();
}
void ThumbService::releaseAll() {
    for(auto& [id,_]:requests_) loader_.cancel(id);
    requests_.clear();pending_.clear();failed_.clear();bitmaps_.clear();
    bytes_=age_=0;
    Prepared& p=prepared();std::lock_guard lock(p.m);p.keys.clear();++p.epoch;
}
} // namespace tahoe::finder
