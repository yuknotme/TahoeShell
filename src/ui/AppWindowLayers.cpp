// Слои окна-приложения (ui/AppWindow.h → Spec.layeredContent; docs/architecture.md → «Каркас окна-приложения» → «Слои»):
// основа (стекло и всё, что над ним, кроме прокручиваемого) — поверхность окна, перерисовывается только когда сменилась;
// прокручиваемое — полотно с запасом по высоте в визуале DirectComposition (прокрутка — сдвиг визуала, дорисовываются
// только открывшиеся полосы); две узкие полосы — справа (полоса прокрутки, концы строк под ней) и снизу (угол окна: строки
// там обрезаны его формой, кромка) — каждый кадр прокрутки. Пиксели те же, что у полной перерисовки: те же вызовы D2D со
// сдвигом на целые пиксели, та же маска формы окна, пересчёт цвета — тем же эффектом с округлением до 8 бит
// (ColorLayer::setExact); проверка — testCompareLayers (самопроверка Finder)
#include "ui/AppWindow.h"
#include "core/Log.h"
#include "render/Draw2D.h"
#include "render/Snapshot.h"

namespace tahoe {

namespace {

bool readTexture(Device& dev, ID3D11Texture2D* tex, std::vector<uint8_t>& out, UINT& w, UINT& h) {
    if (!tex) return false;
    D3D11_TEXTURE2D_DESC d{};
    tex->GetDesc(&d);
    w = d.Width;
    h = d.Height;
    D3D11_TEXTURE2D_DESC sd = d;
    sd.MipLevels = sd.ArraySize = 1;
    sd.SampleDesc.Count = 1;
    sd.Usage = D3D11_USAGE_STAGING;
    sd.BindFlags = 0;
    sd.CPUAccessFlags = D3D11_CPU_ACCESS_READ;
    sd.MiscFlags = 0;
    ComPtr<ID3D11Texture2D> st;
    if (FAILED(dev.d3d->CreateTexture2D(&sd, nullptr, &st))) return false;
    dev.ctx->CopySubresourceRegion(st.Get(), 0, 0, 0, 0, tex, 0, nullptr);
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(dev.ctx->Map(st.Get(), 0, D3D11_MAP_READ, 0, &m))) return false;
    out.resize((size_t)w * h * 4);
    for (UINT y = 0; y < h; ++y) memcpy(out.data() + (size_t)y * w * 4, (const uint8_t*)m.pData + (size_t)y * m.RowPitch, (size_t)w * 4);
    dev.ctx->Unmap(st.Get(), 0);
    return true;
}

bool sameRect(const RectF& a, const RectF& b) { return a.x == b.x && a.y == b.y && a.w == b.w && a.h == b.h; }

} // namespace

void AppWindow::invalidateScroll() {
    if (!spec_.layeredContent) {
        invalidate();
        return;
    }
    // Кадр будет: tick увидит, что прокрутка сменилась (scrollSeen_), — у слоёв это сдвиг полотна, иначе — всё окно
    scrollDirty_ = true;
    if (env_.requestFrame) env_.requestFrame();
}

void AppWindow::invalidateScrolled(float docTop, float docBottom) {
    if (docBottom <= docTop) return;
    if (!spec_.layeredContent || !layers_.on) {
        invalidate();
        return;
    }
    // Полоса полотна — на целых пикселях документа (полотно и его нарисованная часть — тоже)
    const float a = std::floor(docTop), b = std::ceil(docBottom);
    if (layers_.dirtyBottom > layers_.dirtyTop) {
        layers_.dirtyTop = std::min(layers_.dirtyTop, a);
        layers_.dirtyBottom = std::max(layers_.dirtyBottom, b);
    } else {
        layers_.dirtyTop = a;
        layers_.dirtyBottom = b;
    }
    scrollDirty_ = true;
    if (env_.requestFrame) env_.requestFrame();
}

bool AppWindow::layeredWanted() const {
    if (!spec_.layeredContent || forceFull_ || !snapshotPath_.empty() || !sheets_.empty() || resizing_ || drag_ == Drag::Resize) return false;
    if (layers_.failedAt && GetTickCount64() - layers_.failedAt < kLayersRetryMs) return false;
    // Эффект края под панелью инструментов (содержимое без неподвижной шапки) рисует только полная перерисовка
    if (heroLine_ < 0 || edgeShown_.value() > 0.0005) return false;
    // Край колонки — на целом пикселе (дробный масштаб интерфейса — полной перерисовкой: сдвиг визуала на дробь размыл бы
    // строки)
    const auto& t = T();
    const float colW = pt(t.sidebarInset + t.sidebarWidth);
    if (colW != std::floor(colW)) return false;
    const RectF a = scrollArea();
    if (a.w < 2 || a.h < 2 || scroll_.max() <= 0) return false;
    RectF tr, rr, br;
    layersGeometry(tr, rr, br);
    return tr.w >= 1 && tr.h >= 1 && rr.w >= 1 && rr.h >= 1;
}

void AppWindow::layersGeometry(RectF& tile, RectF& right, RectF& bottom) const {
    const auto& t = T();
    const RectF a = scrollArea();
    const float colW = pt(t.sidebarInset + t.sidebarWidth);
    const float top = std::floor(a.y);
    // Справа — полоса прокрутки (с запасом на сглаживание), концы строк под ней и правый нижний угол окна (форма окна
    // обрезает там строки, по ней — кромка). Левее угла низ окна прямой: строки там кончаются выше кромки (scrollArea), и
    // всё в области прокручиваемого — внутри формы окна целиком: полотну ни маска, ни кромка не нужны. Полоса снизу не
    // нужна (bottom — пустая), пока угол окна уже правой полосы
    const float rx = std::min(std::floor(width_ - pt(t.scrollbarInset + t.scrollbarWidth + toolbarTheme().layerBandPad)),
                              std::floor(width_ - std::ceil(pt(t.windowRadius)) - 1));
    const float by = std::ceil(a.bottom());
    tile = RectF{colW, top, std::max(0.0f, rx - colW), std::max(0.0f, by - top)};
    right = RectF{rx, top, std::max(0.0f, width_ - rx), std::max(0.0f, height_ - top)};
    bottom = RectF{colW, by, 0, 0};
}

bool AppWindow::layersScratch(UINT w, UINT h) {
    auto* d2d = env_.dev->d2d.Get();
    const D2D1_BITMAP_PROPERTIES1 props =
        D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    for (ComPtr<ID2D1Bitmap1>* b : {std::addressof(layers_.scratchA), std::addressof(layers_.scratchB)}) {
        if (*b && (*b)->GetPixelSize().width >= w && (*b)->GetPixelSize().height >= h) continue;
        UINT ow = *b ? (*b)->GetPixelSize().width : 0, oh = *b ? (*b)->GetPixelSize().height : 0;
        b->Reset();
        if (FAILED(d2d->CreateBitmap(D2D1::SizeU(std::max(w, ow), std::max(h, oh)), nullptr, 0, &props, b->GetAddressOf()))) return false;
    }
    return true;
}

void AppWindow::hideLayers() {
    if (!layers_.on) return;
    Device& dev = *env_.dev;
    {
        std::lock_guard lock(dev.dcompLock);
        if (IDCompositionVisual* root = surface_.visual()) {
            if (layers_.clip) root->RemoveVisual(layers_.clip.Get());
            if (layers_.bottom.visual()) root->RemoveVisual(layers_.bottom.visual());
            if (layers_.right.visual()) root->RemoveVisual(layers_.right.visual());
        }
    }
    layers_.on = false;
    layers_.validTop = layers_.validBottom = layers_.tileTop;
    layers_.dirtyTop = layers_.dirtyBottom = 0;
    dev.deferCommit();
}

bool AppWindow::layersPrepare() {
    Device& dev = *env_.dev;
    RectF tr, rr, br;
    layersGeometry(tr, rr, br);
    // Полотно: ширина — как его место, высота — вдвое больше видимого (запас на прокрутку в обе стороны)
    const UINT tileW = (UINT)tr.w, tileH = (UINT)std::ceil(tr.h * 2);
    bool ok = surface_.visual() != nullptr;
    if (ok && (!layers_.tile.ready() || layers_.tile.width() != tileW || layers_.tile.height() != tileH)) {
        ok = layers_.tile.ensure(dev, tileW, tileH);
        layers_.tileNew = true; // и при неудаче: прежней текстуры уже нет
    }
    ok = ok && layers_.right.ensure(dev, (UINT)rr.w, (UINT)rr.h);
    if (ok && br.w >= 1 && br.h >= 1) ok = layers_.bottom.ensure(dev, (UINT)br.w, (UINT)br.h);
    if (ok && !layers_.clip) {
        std::lock_guard lock(dev.dcompLock);
        ok = SUCCEEDED(dev.dcomp->CreateVisual(&layers_.clip));
    }
    if (!ok) {
        // Основа выводится со всем, слои — прочь тем же кадром (render); снова слоями — первый кадр после kLayersRetryMs
        TLOG("%s: layers unavailable, full redraw for %llu ms", spec_.logTag, (unsigned long long)kLayersRetryMs);
        layers_.failedAt = GetTickCount64();
        return false;
    }
    layers_.failedAt = 0;
    return true;
}

void AppWindow::renderTileStrip(float docTop, float docBottom) {
    Device& dev = *env_.dev;
    auto* d2d = dev.d2d.Get();
    const UINT w = layers_.tile.width(), h = (UINT)(docBottom - docTop);
    if (!w || !h || !layersScratch(w, h)) return;
    // Строки полосы — в промежуточную картинку, как в слой содержимого (x — от края колонки, обрезка — область прокрутки)
    d2d->SetTarget(layers_.scratchA.Get());
    d2d->BeginDraw();
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    d2d->PushAxisAlignedClip(D2D1::RectF(0, 0, (float)w, (float)h), D2D1_ANTIALIAS_MODE_ALIASED);
    d2d->Clear(D2D1::ColorF(0, 0, 0, 0));
    drawScrolled(d2d, RectF{0, docTop, (float)w, docBottom - docTop}, -docTop);
    d2d->PopAxisAlignedClip();
    d2d->EndDraw();
    // Пересчёт цвета — сразу в полотно (8 бит; как основа, ColorLayer::setExact)
    const float ty = docTop - layers_.tileTop;
    d2d->SetTarget(layers_.tile.target());
    d2d->BeginDraw();
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    ID2D1Effect* fx = colorLayer_.effect();
    const D2D1_RECT_F src = D2D1::RectF(0, 0, (float)w, (float)h);
    // [M] SOURCE_COPY у DrawImage — «безграничный» режим: без обрезки он стирает всё полотно вне картинки (первая проверка
    // слоёв, 03.12.2026: после сдвига на полосу полотно оставалось пустым, кроме неё)
    d2d->PushAxisAlignedClip(D2D1::RectF(0, ty, (float)w, ty + h), D2D1_ANTIALIAS_MODE_ALIASED);
    if (fx) {
        fx->SetInput(0, layers_.scratchA.Get());
        d2d->DrawImage(fx, D2D1::Point2F(0, ty), src, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_COMPOSITE_MODE_SOURCE_COPY);
        fx->SetInput(0, nullptr);
    } else {
        d2d->DrawImage(layers_.scratchA.Get(), D2D1::Point2F(0, ty), src, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_COMPOSITE_MODE_SOURCE_COPY);
    }
    d2d->PopAxisAlignedClip();
    d2d->EndDraw();
    d2d->SetTarget(nullptr);
    const RECT rc{0, (LONG)ty, (LONG)w, (LONG)(ty + h)};
    layers_.tile.deliver(&rc);
}

void AppWindow::renderBand(LayerSurface& L, const RectF& rect) {
    Device& dev = *env_.dev;
    auto* d2d = dev.d2d.Get();
    const UINT w = (UINT)rect.w, h = (UINT)rect.h;
    if (!w || !h || !L.ensure(dev, w, h) || !layersScratch(w, h)) return;
    const auto& t = T();
    const float colW = pt(t.sidebarInset + t.sidebarWidth);
    const float S = drawScroll();
    // 1) Что под полосой в слое содержимого — теми же вызовами и в тех же координатах, что у слоя содержимого полной
    // перерисовки (x — от края колонки, без сдвига): прокручиваемое (в своей области) и полоса прокрутки — без обрезки, как
    // в drawContent. [M] Со сдвигом на целые пиксели (прежде — к началу полосы) и под обрезкой полосой скруглённый край
    // ползунка сглаживался иначе: 1 из 255 в пикселе его верхнего края (самопроверка 03.12.2026, прокрутка на 100 pt).
    // Промежуточные A и B — размером с окно, из A берётся только полоса
    std::optional<ProfScope> prof(std::in_place, this, kProfBandContent);
    if (!layersScratch(std::max(w, (UINT)std::ceil(width_)), std::max(h, (UINT)std::ceil(height_)))) return;
    const D2D1_RECT_F inContent = D2D1::RectF(rect.x - colW, rect.y, rect.right() - colW, rect.bottom());
    d2d->SetTarget(layers_.scratchA.Get());
    d2d->BeginDraw();
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    d2d->PushAxisAlignedClip(inContent, D2D1_ANTIALIAS_MODE_ALIASED); // стереть только полосу
    d2d->Clear(D2D1::ColorF(0, 0, 0, 0));
    d2d->PopAxisAlignedClip();
    const RectF a = scrollArea();
    const float x0 = std::max(a.x, rect.x), x1 = std::min(a.right(), rect.right()), y0 = std::max(a.y, rect.y), y1 = std::min(a.bottom(), rect.bottom());
    if (x1 > x0 && y1 > y0) {
        d2d->PushAxisAlignedClip(D2D1::RectF(x0 - colW, y0, x1 - colW, y1), D2D1_ANTIALIAS_MODE_ALIASED);
        drawScrolled(d2d, RectF{x0 - colW, y0 + S, x1 - x0, y1 - y0}, -S);
        d2d->PopAxisAlignedClip();
    }
    // Полоса прокрутки — целиком в полосе слоя (правее её левого края на layerBandPad, ниже верха прокручиваемого)
    RectF track = contentScrollTrack();
    track.x -= colW;
    drawScrollbar(d2d, track, scroll_.value(), scroll_.max(), height_, contentBar_);
    d2d->EndDraw();
    // 2) Как в drawChrome: содержимое под маской формы окна, линия шапки, кромка (панели инструментов и боковой панели в
    // полосах нет — они выше и левее). [M] В координатах окна, без сдвига: маска и кромка — кривые, и их сглаживание со
    // сдвигом на целые пиксели разошлось с полной перерисовкой на 2 из 255 в пикселе угла (тёмное оформление, 03.12.2026) —
    // промежуточная B размером с окно, рисуется только полоса (обрезка и границы слоя)
    prof.emplace(this, kProfBandMask);
    const D2D1_RECT_F inWin = toD2D(rect);
    d2d->SetTarget(layers_.scratchB.Get());
    d2d->BeginDraw();
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    // [M] Без обрезки и с границами слоя, как в drawChrome: с обрезкой по полосе пиксель кромки в углу окна выходил на 2 из
    // 255 темнее (тёмное оформление). Вне полосы в B — что угодно: в слой берётся только полоса
    d2d->PushAxisAlignedClip(inWin, D2D1_ANTIALIAS_MODE_ALIASED);
    d2d->Clear(D2D1::ColorF(0, 0, 0, 0));
    d2d->PopAxisAlignedClip();
    {
        ComPtr<ID2D1Layer> layer;
        d2d->CreateLayer(&layer);
        d2d->PushLayer(D2D1::LayerParameters(D2D1::InfiniteRect(), windowShape()), layer.Get());
        d2d->DrawBitmap(layers_.scratchA.Get(), inWin, 1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR, inContent);
        if (heroLine_ >= 0)
            d2d->FillRectangle(D2D1::RectF(colW, heroLine_, width_, heroLine_ + std::max(1.0f, std::round(pt(1)))), brush(C().heroSeparator));
        d2d->PopLayer();
    }
    drawRim(d2d);
    d2d->EndDraw();
    // 3) Пересчёт цвета — в текстуру слоя (8 бит, как основа: ColorLayer::setExact). У DrawImage левый верхний угол
    // imageRectangle ложится в targetOffset — участок окна inWin встаёт в (0, 0) слоя
    prof.emplace(this, kProfBandEffect);
    d2d->SetTarget(L.target());
    d2d->BeginDraw();
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    ID2D1Effect* fx = colorLayer_.effect();
    if (fx) {
        fx->SetInput(0, layers_.scratchB.Get());
        d2d->DrawImage(fx, D2D1::Point2F(0, 0), inWin, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_COMPOSITE_MODE_SOURCE_COPY);
        fx->SetInput(0, nullptr);
    } else {
        d2d->DrawImage(layers_.scratchB.Get(), D2D1::Point2F(0, 0), inWin, D2D1_INTERPOLATION_MODE_NEAREST_NEIGHBOR, D2D1_COMPOSITE_MODE_SOURCE_COPY);
    }
    d2d->EndDraw();
    d2d->SetTarget(nullptr);
    prof.emplace(this, kProfBandDeliver);
    L.deliver();
}

void AppWindow::renderLayers(bool baseNew) {
    Device& dev = *env_.dev;
    RectF tr, rr, br;
    layersGeometry(tr, rr, br);
    const float S = drawScroll();
    ++layers_.frames;
    LARGE_INTEGER tp;
    QueryPerformanceCounter(&tp);
    // 1) Полотно и полосы — уже этого размера (layersPrepare, до основы: здесь ничего не создаётся и не может не выйти).
    // Полотно: ширина — как его место, высота — вдвое больше видимого (запас на прокрутку в обе стороны)
    const UINT tileW = layers_.tile.width(), tileH = layers_.tile.height();
    const bool resized = layers_.tileNew;
    if (resized) {
        layers_.tileNew = false;
        layers_.tileH = tileH;
        layers_.validTop = layers_.validBottom = layers_.tileTop;
        layers_.tileTmp.Reset();
    }
    const bool bottomBand = br.w >= 1 && br.h >= 1 && layers_.bottom.ready();
    {
        std::lock_guard lock(dev.dcompLock);
        if (!layers_.on) {
            // Над основой: контейнер полотна, над ним — нижняя полоса, выше всех — правая (полоса прокрутки)
            IDCompositionVisual* root = surface_.visual();
            if (!root || !layers_.clip) {
                // Не бывает (layersPrepare проверил) — но и тогда без строк окно не остаётся: следующий кадр полностью
                layers_.failedAt = GetTickCount64();
                invalidate();
                return;
            }
            root->AddVisual(layers_.clip.Get(), FALSE, nullptr);
            layers_.clip->AddVisual(layers_.tile.visual(), FALSE, nullptr);
            root->AddVisual(layers_.right.visual(), TRUE, layers_.clip.Get());
            if (bottomBand) root->AddVisual(layers_.bottom.visual(), TRUE, layers_.clip.Get());
            layers_.on = true;
        }
        if (!sameRect(tr, layers_.tileRect)) layers_.clip->SetClip(D2D_RECT_F{tr.x, tr.y, tr.right(), tr.bottom()});
        if (!sameRect(rr, layers_.rightRect)) {
            layers_.right.visual()->SetOffsetX(rr.x);
            layers_.right.visual()->SetOffsetY(rr.y);
        }
        if (bottomBand && !sameRect(br, layers_.bottomRect)) {
            layers_.bottom.visual()->SetOffsetX(br.x);
            layers_.bottom.visual()->SetOffsetY(br.y);
        }
    }
    layers_.tileRect = tr;
    layers_.rightRect = rr;
    layers_.bottomRect = br;
    // Сменилось ли прокручиваемое (выделение, вид — scrolledVersion наследника; фокус, масштаб, оформление) — тогда полотно
    // заново. Сверка — в каждом кадре, и в кадре одной прокрутки: версия, сменившаяся без invalidate, иначе была бы принята
    // молча, и полотно осталось бы со старыми строками. Наследник версию не ведёт (0) — заново при каждой перерисовке основы
    {
        const uint64_t own = scrolledVersion();
        uint64_t v = own * 0x9E3779B97F4A7C15ull;
        // Полосы прокрутки поверх строк или нет — от этого столбцы наследника (где кончаются строки); в «Автоматически» это
        // ещё и признак мыши (SM_MOUSEPRESENT), который меняется без перечитывания настроек
        v ^= (uint64_t)active_ | ((uint64_t)sideFocus_ << 1) | ((uint64_t)env_.cfg->isDark() << 2) | ((uint64_t)std::lround(scale_ * 1000) << 3) |
             ((uint64_t)overlayScrollbars() << 16);
        v ^= std::hash<std::wstring>()(monitor_.device) << 20; // другой монитор — другой пересчёт цвета
        if ((baseNew && own == 0) || v != layers_.version) {
            layers_.validTop = layers_.validBottom = layers_.tileTop;
            layers_.dirtyTop = layers_.dirtyBottom = 0;
        }
        layers_.version = v;
    }
    // 2) Видимая часть полотна
    const float needTop = S + tr.y, needBottom = S + tr.bottom();
    bool all = resized;
    if (needTop < layers_.tileTop || needBottom > layers_.tileTop + (float)tileH) {
        // Запас кончился — полотно заново вокруг видимого; что уже нарисовано и попадает в новое — переносится копией
        const float margin = std::floor(((float)tileH - (needBottom - needTop)) / 2);
        const float newTop = needTop - margin;
        const float o0 = std::max(layers_.validTop, newTop), o1 = std::min(layers_.validBottom, newTop + (float)tileH);
        if (o1 > o0) {
            D3D11_TEXTURE2D_DESC d{};
            layers_.tile.texture()->GetDesc(&d);
            if (!layers_.tileTmp) {
                d.BindFlags = 0;
                dev.d3d->CreateTexture2D(&d, nullptr, &layers_.tileTmp);
            }
            if (layers_.tileTmp) {
                const D3D11_BOX from{0, (UINT)(o0 - layers_.tileTop), 0, tileW, (UINT)(o1 - layers_.tileTop), 1};
                dev.ctx->CopySubresourceRegion(layers_.tileTmp.Get(), 0, 0, 0, 0, layers_.tile.texture(), 0, &from);
                const D3D11_BOX back{0, 0, 0, tileW, (UINT)(o1 - o0), 1};
                dev.ctx->CopySubresourceRegion(layers_.tile.texture(), 0, 0, (UINT)(o0 - newTop), 0, layers_.tileTmp.Get(), 0, &back);
                layers_.validTop = o0;
                layers_.validBottom = o1;
            } else {
                layers_.validTop = layers_.validBottom = newTop;
            }
        } else {
            layers_.validTop = layers_.validBottom = newTop;
        }
        layers_.tileTop = newTop;
        ++layers_.recenters;
        all = true;
    }
    // Часть, которую наследник просил нарисовать заново (invalidateScrolled: пришёл значок строки), — только её, в пределах
    // нарисованного (остальное и так нарисуется новым)
    if (layers_.dirtyBottom > layers_.dirtyTop) {
        const float a = std::max(layers_.dirtyTop, layers_.validTop), b = std::min(layers_.dirtyBottom, layers_.validBottom);
        if (b > a) {
            renderTileStrip(a, b);
            ++layers_.patches;
        }
        layers_.dirtyTop = layers_.dirtyBottom = 0;
    }
    if (layers_.validBottom <= layers_.validTop || needBottom <= layers_.validTop || needTop >= layers_.validBottom) {
        renderTileStrip(needTop, needBottom);
        layers_.validTop = needTop;
        layers_.validBottom = needBottom;
        ++layers_.redraws;
    } else {
        if (needTop < layers_.validTop) {
            renderTileStrip(needTop, layers_.validTop);
            layers_.validTop = needTop;
            ++layers_.strips;
        }
        if (needBottom > layers_.validBottom) {
            renderTileStrip(layers_.validBottom, needBottom);
            layers_.validBottom = needBottom;
            ++layers_.strips;
        }
    }
    if (all) layers_.tile.deliver(nullptr);
    {
        std::lock_guard lock(dev.dcompLock);
        layers_.tile.visual()->SetOffsetX(tr.x);
        layers_.tile.visual()->SetOffsetY(layers_.tileTop - S);
    }
    dev.deferCommit();
    profAdd(kProfStrips, tp);
    gpuMark(kProfStrips);
    // 3) Полосы — каждый кадр
    QueryPerformanceCounter(&tp);
    renderBand(layers_.right, rr);
    if (bottomBand) renderBand(layers_.bottom, br);
    profAdd(kProfBand, tp);
    gpuMark(kProfBand);
    layers_.shownScroll = S;
}

AppWindow::LayerCompare AppWindow::testCompareLayers(const std::wstring& dump) {
    LayerCompare res;
    if (!spec_.layeredContent || !hwnd_) return res;
    Device& dev = *env_.dev;
    auto* d2d = dev.d2d.Get();
    // Обе картинки — с одним средним цветом фона (с ожиданием GPU). Копия без ожидания ещё в пути или фон сменился — основа
    // заново уже с ним: иначе копия, пришедшая между картинками, меняла оттенок всего окна на 1–3 из 255, а от него — и
    // кольца тени капсул панели инструментов (±1 в отдельных пикселях; проверка ревью 03.12.2026, масштаб 1.25 и 1.5)
    struct Restore {
        AppWindow* w;
        ~Restore() {
            w->avgSync_ = w->noPace_ = w->forceFull_ = false;
        }
    } restore{this};
    avgSync_ = noPace_ = true;
    if (windowAveragePending() || avg_.dirty) dirty_ = true;
    // 1) Слоями — что накопилось (прокрутка: сдвиг полотна и полосы, без перерисовки основы)
    if (needsRender()) render();
    if (!layers_.on) return res;
    res.strips = layers_.strips;
    res.redraws = layers_.redraws;
    res.recenters = layers_.recenters;
    ID3D11Texture2D* baseTex = surface_.frameTexture();
    if (!baseTex) return res;
    D3D11_TEXTURE2D_DESC bd{};
    baseTex->GetDesc(&bd);
    ComPtr<ID3D11Texture2D> comp;
    ComPtr<ID2D1Bitmap1> compBmp;
    {
        D3D11_TEXTURE2D_DESC d = bd;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        d.MiscFlags = 0;
        ComPtr<IDXGISurface> s;
        const D2D1_BITMAP_PROPERTIES1 props =
            D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_TARGET, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
        if (FAILED(dev.d3d->CreateTexture2D(&d, nullptr, &comp)) || FAILED(comp.As(&s)) || FAILED(d2d->CreateBitmapFromDxgiSurface(s.Get(), &props, &compBmp)))
            return res;
    }
    dev.ctx->CopyResource(comp.Get(), baseTex);
    // Слои — поверх основы так, как их кладёт композитор: полотно в обрезке контейнера, полосы на своих местах
    const float S = drawScroll();
    d2d->SetTarget(compBmp.Get());
    d2d->BeginDraw();
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    {
        const RectF& tr = layers_.tileRect;
        const float sy = tr.y - (layers_.tileTop - S);
        d2d->DrawBitmap(layers_.tile.target(), D2D1::RectF(tr.x, tr.y, tr.right(), tr.bottom()), 1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR,
                        D2D1::RectF(0, sy, tr.w, sy + tr.h));
        for (const auto* L : {&layers_.bottom, &layers_.right}) {
            const RectF& r = L == &layers_.bottom ? layers_.bottomRect : layers_.rightRect;
            if (r.w < 1 || r.h < 1 || !L->target()) continue;
            d2d->DrawBitmap(L->target(), D2D1::RectF(r.x, r.y, r.right(), r.bottom()), 1, D2D1_BITMAP_INTERPOLATION_MODE_NEAREST_NEIGHBOR,
                            D2D1::RectF(0, 0, r.w, r.h));
        }
    }
    d2d->EndDraw();
    d2d->SetTarget(nullptr);
    std::vector<uint8_t> a, b;
    UINT aw = 0, ah = 0, bw = 0, bh = 0;
    readTexture(dev, comp.Get(), a, aw, ah);
    // 2) Полностью — в том же положении (слои убираются, основа — целиком)
    forceFull_ = true;
    dirty_ = true;
    render();
    forceFull_ = false;
    readTexture(dev, surface_.frameTexture(), b, bw, bh);
    // Назад к слоям — следующим кадром
    invalidate();
    if (a.empty() || b.empty() || aw != bw || ah != bh) return res;
    const UINT W = std::min<UINT>(aw, (UINT)width_), H = std::min<UINT>(ah, (UINT)height_);
    res.pixels = res.sidePixels = 0;
    res.box = RECT{LONG_MAX, LONG_MAX, -1, -1};
    std::vector<uint8_t> diff;
    if (!dump.empty()) diff.assign((size_t)W * H * 4, 0);
    // Колонка боковой панели — отдельно: слоёв там нет, а стекло панели видит фон под окном (Backdrop), который
    // обновляется сам, без кадра окна (тени окон-слоёв после щелчка, смены активного окна) — две полные перерисовки подряд
    // расходились там на 1 из 255 в пикселе (отладка 03.12.2026, масштаб 1.25)
    const UINT sideW = (UINT)std::max(0.0f, std::floor(pt(T().sidebarInset + T().sidebarWidth)));
    for (UINT y = 0; y < H; ++y)
        for (UINT x = 0; x < W; ++x) {
            const size_t i = ((size_t)y * aw + x) * 4;
            int m = 0;
            for (int c = 0; c < 4; ++c) m = std::max(m, std::abs((int)a[i + c] - (int)b[i + c]));
            if (!m) continue;
            if (x < sideW) {
                ++res.sidePixels;
                res.sideMax = std::max(res.sideMax, m);
                continue;
            }
            ++res.pixels;
            res.maxDiff = std::max(res.maxDiff, m);
            res.box.left = std::min<LONG>(res.box.left, x);
            res.box.top = std::min<LONG>(res.box.top, y);
            res.box.right = std::max<LONG>(res.box.right, x + 1);
            res.box.bottom = std::max<LONG>(res.box.bottom, y + 1);
            if (!diff.empty()) {
                const size_t j = ((size_t)y * W + x) * 4;
                diff[j] = diff[j + 2] = 255;
                diff[j + 3] = 255;
            }
        }
    if (!res.pixels) res.box = RECT{};
    if (!dump.empty() && (res.pixels > 0 || res.sideMax > 1)) {
        auto crop = [&](const std::vector<uint8_t>& src, UINT sw) {
            std::vector<uint8_t> out((size_t)W * H * 4);
            for (UINT y = 0; y < H; ++y) memcpy(out.data() + (size_t)y * W * 4, src.data() + (size_t)y * sw * 4, (size_t)W * 4);
            for (size_t k = 3; k < out.size(); k += 4) out[k] = 255;
            return out;
        };
        writePngFile(dev, crop(a, aw), W, H, dump + L"-layers.png");
        writePngFile(dev, crop(b, bw), W, H, dump + L"-full.png");
        writePngFile(dev, diff, W, H, dump + L"-diff.png");
    }
    return res;
}

AppWindow::LayerSwitch AppWindow::testLayersOffSwitch() {
    LayerSwitch r;
    if (!spec_.layeredContent || !hwnd_) return r;
    // Кадр основы со слоями — сейчас (как такт анимации основы)
    noPace_ = true;
    dirty_ = true;
    render();
    noPace_ = false;
    r.layersBefore = layers_.on;
    // Сразу — нужна полная перерисовка (как reserveForResize: тянут край). Такт — с темпом монитора: основа выведена только
    // что, и новый кадр поверхность ещё не пускает
    const uint64_t p0 = presented_;
    forceFull_ = true;
    dirty_ = true;
    render();
    r.paced = presented_ == p0;
    r.layersPaced = layers_.on;
    r.barePaced = layers_.bareBase;
    // Следующий такт
    noPace_ = true;
    render();
    noPace_ = false;
    r.layersAfter = layers_.on;
    r.bareAfter = layers_.bareBase;
    forceFull_ = false;
    invalidate(); // назад к слоям
    return r;
}

AppWindow::SameScroll AppWindow::testSameScrollWithoutLayers() {
    SameScroll r;
    if (!spec_.layeredContent || !hwnd_) return r;
    // Полный кадр: слои убраны (forceFull_ — для ветки рендера то же, что «не нужны»)
    noPace_ = true;
    forceFull_ = true;
    dirty_ = true;
    render();
    r.layersAfterFull = layers_.on;
    // Прокрутка в то же значение, обычный такт и кадр
    const uint64_t base0 = baseFrames_;
    scroll_.jumpTo(scroll_.value());
    invalidateScroll();
    tick(0);
    render();
    r.layersAfter = layers_.on;
    r.bareAfter = layers_.bareBase;
    r.baseFramesAdded = baseFrames_ - base0;
    noPace_ = false;
    forceFull_ = false;
    invalidate(); // назад к слоям
    return r;
}

} // namespace tahoe
