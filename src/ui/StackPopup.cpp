#include "ui/StackPopup.h"
#include "platform/Launcher.h"
#include "render/Draw2D.h"

namespace tahoe {

namespace {
// [≈] размеры сетки стопки (эталона Tahoe пока нет — ориентир macOS Sequoia/Tahoe «Сетка»)
constexpr float kCols = 4, kCell = 86, kIcon = 54, kPad = 14, kHeader = 34, kMaxRows = 4, kRadius = 18;
}

void StackPopup::open(const std::wstring& folder, const std::wstring& title, POINT anchor, const MonitorInfo& monitor,
                      Backdrop* backdrop) {
    folder_ = folder;
    title_ = title;
    items_.clear();
    scroll_ = 0;
    // Файлы папки: свежие первыми (по дате создания — в «Загрузках» это дата загрузки)
    struct Entry { std::wstring name; FILETIME t; };
    std::vector<Entry> entries;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((folder + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0] == L'.' || (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))) continue;
            entries.push_back({fd.cFileName, fd.ftCreationTime});
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    std::sort(entries.begin(), entries.end(), [](const Entry& a, const Entry& b) { return CompareFileTime(&a.t, &b.t) > 0; });
    if (entries.size() > 60) entries.resize(60);

    const float scale = env_.cfg->scaleFor(monitor.scale, monitor.rect);
    int rows = std::max(1, std::min((int)kMaxRows, (int)std::ceil(entries.size() / kCols)));
    float wPt = kCols * kCell + kPad * 2, hPt = kHeader + rows * kCell + kPad;
    int w = (int)std::ceil(wPt * scale), hh = (int)std::ceil(hPt * scale);
    int x = anchor.x - w / 2;
    x = std::clamp<int>(x, monitor.work.left + 8, monitor.work.right - w - 8);
    RECT content{x, anchor.y - hh - (int)std::round(10 * scale), x + w, anchor.y - (int)std::round(10 * scale)};
    show(content, monitor, backdrop);

    width_ = pt(wPt);
    height_ = pt(hPt);
    gridTop_ = pt(kHeader);
    for (size_t i = 0; i < entries.size(); ++i) {
        Item it;
        it.path = folder + L"\\" + entries[i].name;
        it.name = entries[i].name;
        int col = (int)(i % (int)kCols), row = (int)(i / (int)kCols);
        it.rect = RectF{pt(kPad) + col * pt(kCell), gridTop_ + row * pt(kCell), pt(kCell), pt(kCell)};
        // Превью (картинки, видео, PDF) или значок файла
        if (icons_) it.request = icons_->request(L"thumb:" + it.path, (int)std::ceil(pt(kIcon) * 1.5f));
        items_.push_back(std::move(it));
    }
    contentH_ = items_.empty() ? 0 : items_.back().rect.bottom() - gridTop_;
    float lum = backdropLuminance();
    lightText_ = lum < 0 || lum < 0.62f;
    auto* dw = env_.dev->dwrite.Get();
    // Подписи файлов — в две строки с переносом: свой формат (общие форматы дизайн-системы однострочные)
    label_ = makeTextFormat(dw, env_.cfg->theme().typography.textFamilies, pt(11));
    header_ = design().font(13.0f, scale, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    button_ = design().font(12.0f, scale, DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Center);
    if (label_) {
        label_->SetTextAlignment(DWRITE_TEXT_ALIGNMENT_CENTER);
        label_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
        label_->SetWordWrapping(DWRITE_WORD_WRAPPING_EMERGENCY_BREAK);
        ComPtr<IDWriteInlineObject> ellipsis;
        dw->CreateEllipsisTrimmingSign(label_.Get(), &ellipsis);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        label_->SetTrimming(&trim, ellipsis.Get());
    }
    updateHitRegion();
    invalidate();
}

bool StackPopup::onIconReady(uint64_t id, IconImage& img) {
    for (auto& it : items_) {
        if (it.request != id) continue;
        if (img.valid())
            env_.dev->d2d->CreateBitmap(D2D1::SizeU(img.width, img.height), img.pixels.data(), img.width * 4,
                                        D2D1::BitmapProperties(D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED)),
                                        &it.icon);
        invalidate();
        return true;
    }
    return false;
}

RectF StackPopup::openButton() const {
    float bw = pt(150), bh = pt(22);
    return RectF{width_ - pt(kPad) - bw, (gridTop_ - bh) / 2, bw, bh};
}

void StackPopup::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float a) {
    const float k = (float)env_.cfg->motion().controlCenter.appearScale;
    float s = k + (1.0f - k) * a;
    // Растёт от иконки в Dock (низ по центру)
    RectF r{width_ * (1 - s) / 2, height_ * (1 - s), width_ * s, height_ * s};
    glassShape(rtv, w, h, bg, env_.cfg->menuGlass(), r, pt(kRadius) * s, a, a);
}

void StackPopup::drawContent(ID2D1DeviceContext* d2d, float a) {
    const float k = (float)env_.cfg->motion().controlCenter.appearScale;
    float s = k + (1.0f - k) * a;
    d2d->SetTransform(D2D1::Matrix3x2F::Scale(s, s, D2D1::Point2F(width_ / 2, height_)) * D2D1::Matrix3x2F::Translation(margin(), margin()));
    const Palette& pal = env_.cfg->palette();
    Color tc = pal.menuText;
    tc.a *= a;
    D2D1_COLOR_F text = toD2D(tc);
    // Заголовок: имя папки и кнопка «Открыть в Проводнике»
    brush_->SetColor(text);
    design().drawText(d2d, header_, title_, D2D1::RectF(pt(kPad), 0, width_ / 2, gridTop_), brush_.Get());
    RectF ob = openButton();
    Color fill = pal.menuText;
    fill.a = 0.10f * a;
    brush_->SetColor(toD2D(fill));
    d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(ob), ob.h / 2, ob.h / 2), brush_.Get());
    brush_->SetColor(text);
    const wchar_t open[] = L"Открыть в Проводнике";
    design().drawText(d2d, button_, open, toD2D(ob), brush_.Get());

    if (items_.empty()) {
        const wchar_t empty[] = L"Нет объектов";
        Color sc = pal.menuSecondary;
        sc.a *= a;
        brush_->SetColor(toD2D(sc));
        design().drawText(d2d, button_, empty, D2D1::RectF(0, gridTop_, width_, height_), brush_.Get());
        return;
    }
    // Сетка (с прокруткой и обрезкой по области сетки)
    d2d->PushAxisAlignedClip(D2D1::RectF(0, gridTop_, width_, height_ - pt(4)), D2D1_ANTIALIAS_MODE_ALIASED);
    for (size_t i = 0; i < items_.size(); ++i) {
        const Item& it = items_[i];
        RectF r{it.rect.x, it.rect.y - scroll_, it.rect.w, it.rect.h};
        if (r.bottom() < gridTop_ || r.y > height_) continue;
        if ((int)i == hover_ || (int)i == pressed_) {
            Color hl = pal.menuText;
            hl.a = ((int)i == pressed_ ? 0.16f : 0.08f) * a;
            brush_->SetColor(toD2D(hl));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.x + pt(4), r.y + pt(2), r.right() - pt(4), r.bottom() - pt(2)), pt(8), pt(8)),
                                      brush_.Get());
        }
        float icon = pt(kIcon);
        D2D1_RECT_F ir = D2D1::RectF(r.cx() - icon / 2, r.y + pt(6), r.cx() + icon / 2, r.y + pt(6) + icon);
        if (it.icon) {
            D2D1_SIZE_F sz = it.icon->GetSize();
            float k = std::min(icon / std::max(1.0f, sz.width), icon / std::max(1.0f, sz.height));
            float w = sz.width * k, h = sz.height * k;
            d2d->DrawBitmap(it.icon.Get(), D2D1::RectF(r.cx() - w / 2, ir.bottom - h, r.cx() + w / 2, ir.bottom), a,
                            D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        }
        brush_->SetColor(text);
        if (label_)
            d2d->DrawTextW(it.name.c_str(), (UINT32)it.name.size(), label_.Get(),
                           D2D1::RectF(r.x + pt(4), ir.bottom + pt(4), r.right() - pt(4), r.bottom() - pt(2)), brush_.Get(),
                           D2D1_DRAW_TEXT_OPTIONS_CLIP);
    }
    d2d->PopAxisAlignedClip();
}

std::vector<RECT> StackPopup::hitRects() { return {RECT{0, 0, (LONG)std::ceil(width_), (LONG)std::ceil(height_)}}; }

int StackPopup::itemAt(POINT p) const {
    if (p.y < gridTop_) return -1;
    for (size_t i = 0; i < items_.size(); ++i) {
        RectF r = items_[i].rect;
        r.y -= scroll_;
        if (r.contains((float)p.x, (float)p.y)) return (int)i;
    }
    return -1;
}

void StackPopup::onMouse(UINT msg, POINT p) {
    switch (msg) {
    case WM_MOUSEMOVE: {
        int h = itemAt(p);
        if (h != hover_) {
            hover_ = h;
            invalidate();
        }
        break;
    }
    case WM_LBUTTONDOWN:
        pressed_ = itemAt(p);
        invalidate();
        break;
    case WM_LBUTTONUP: {
        int idx = itemAt(p);
        if (openButton().contains((float)p.x, (float)p.y)) {
            hide();
            openShellPath(folder_);
        } else if (idx >= 0 && idx == pressed_) {
            hide();
            openShellPath(items_[idx].path);
        }
        pressed_ = -1;
        invalidate();
        break;
    }
    case WM_MOUSEWHEEL: {
        float visible = height_ - gridTop_ - pt(4);
        float maxScroll = std::max(0.0f, contentH_ - visible);
        scroll_ = std::clamp(scroll_ - (p.x > 0 ? 1 : -1) * pt(kCell) * 0.5f, 0.0f, maxScroll);
        invalidate();
        break;
    }
    }
}

} // namespace tahoe
