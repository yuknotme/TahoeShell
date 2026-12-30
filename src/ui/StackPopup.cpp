#include "ui/StackPopup.h"
#include "platform/Launcher.h"
#include "render/Draw2D.h"

#include <shlwapi.h>

namespace tahoe {

void StackPopup::open(const std::wstring& folder, const std::wstring& title, POINT anchor, const MonitorInfo& monitor,
                      Backdrop* backdrop, DockEdge edge, const std::string& sort) {
    folder_ = folder;
    title_ = title;
    items_.clear();
    scroll_.jumpTo(0);
    // Файлы папки: по умолчанию свежие первыми (дата добавления — у Windows это дата создания файла в папке, в
    // «Загрузках» — дата загрузки); или по имени, дате изменения, типу (меню стопки «Сортировать»)
    struct Entry { std::wstring name; FILETIME t, modified; bool dir; };
    std::vector<Entry> entries;
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((folder + L"\\*").c_str(), &fd);
    if (h != INVALID_HANDLE_VALUE) {
        do {
            if (fd.cFileName[0] == L'.' || (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM))) continue;
            entries.push_back({fd.cFileName, fd.ftCreationTime, fd.ftLastWriteTime, (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0});
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    const auto& st = env_.cfg->theme().stack;
    const auto& pn = env_.cfg->theme().panel;
    auto ext = [](const Entry& e) {
        const size_t dot = e.name.find_last_of(L'.');
        return e.dir || dot == std::wstring::npos ? std::wstring() : e.name.substr(dot + 1);
    };
    std::sort(entries.begin(), entries.end(), [&](const Entry& a, const Entry& b) {
        if (sort == "name") return StrCmpLogicalW(a.name.c_str(), b.name.c_str()) < 0;
        if (sort == "modified") return CompareFileTime(&a.modified, &b.modified) > 0;
        if (sort == "kind") {
            if (a.dir != b.dir) return a.dir; // папки первыми
            const int k = _wcsicmp(ext(a).c_str(), ext(b).c_str());
            return k != 0 ? k < 0 : StrCmpLogicalW(a.name.c_str(), b.name.c_str()) < 0;
        }
        return CompareFileTime(&a.t, &b.t) > 0;
    });
    if ((int)entries.size() > st.maxItems) entries.resize(st.maxItems);

    const float scale = env_.cfg->scaleFor(monitor.scale);
    int rows = std::max(1, std::min(st.maxRows, ((int)entries.size() + st.columns - 1) / st.columns));
    float wPt = st.columns * st.cell + pn.padding * 2, hPt = st.headerHeight + rows * st.cell + pn.padding;
    int w = (int)std::ceil(wPt * scale), hh = (int)std::ceil(hPt * scale);
    const int margin = (int)std::round(8 * scale), gap = (int)std::round(st.gap * scale);
    RECT content{};
    if (edge == DockEdge::Bottom) {
        const int x = std::clamp<int>(anchor.x - w / 2, monitor.work.left + margin, monitor.work.right - w - margin);
        content = RECT{x, anchor.y - hh - gap, x + w, anchor.y - gap};
    } else {
        // Dock сбоку: панель рядом с иконкой, по её середине по высоте, не выходя за рабочую область
        const int y = std::clamp<int>(anchor.y - hh / 2, monitor.work.top + margin, std::max<int>(monitor.work.top + margin, monitor.work.bottom - hh - margin));
        const int x = edge == DockEdge::Left ? anchor.x + gap : anchor.x - gap - w;
        content = RECT{x, y, x + w, y + hh};
    }
    show(content, monitor, backdrop);

    width_ = pt(wPt);
    height_ = pt(hPt);
    gridTop_ = pt(st.headerHeight);
    for (size_t i = 0; i < entries.size(); ++i) {
        Item it;
        it.path = folder + L"\\" + entries[i].name;
        it.name = entries[i].name;
        int col = (int)i % st.columns, row = (int)i / st.columns;
        it.rect = RectF{pt(pn.padding) + col * pt(st.cell), gridTop_ + row * pt(st.cell), pt(st.cell), pt(st.cell)};
        // Превью (картинки, видео, PDF) или значок файла
        if (icons_) it.request = icons_->request(L"thumb:" + it.path, (int)std::ceil(pt(st.icon) * 1.5f));
        items_.push_back(std::move(it));
    }
    contentH_ = items_.empty() ? 0 : items_.back().rect.bottom() - gridTop_;
    float lum = backdropLuminance();
    lightText_ = lum < 0 || lum < 0.62f;
    auto* dw = env_.dev->dwrite.Get();
    // Подписи файлов — в две строки с переносом: свой формат (общие форматы дизайн-системы однострочные)
    label_ = makeTextFormat(dw, env_.cfg->theme().typography.textFamilies, pt(st.labelSize));
    header_ = design().font(pn.titleSize, scale, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    button_ = design().font(pn.buttonSize, scale, DWRITE_FONT_WEIGHT_MEDIUM, TextAlign::Center);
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
    // Кнопка-капсула по ширине подписи (общие правила панелей)
    const auto& pn = env_.cfg->theme().panel;
    float bw = design().measure(button_, kOpenLabel) + pt(pn.buttonPadH) * 2, bh = pt(pn.buttonHeight);
    return RectF{width_ - pt(pn.padding) - bw, (gridTop_ - bh) / 2, bw, bh};
}

void StackPopup::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float a) {
    const float k = (float)env_.cfg->motion().controlCenter.appearScale;
    float s = k + (1.0f - k) * a;
    // Растёт от иконки в Dock (низ по центру)
    RectF r{width_ * (1 - s) / 2, height_ * (1 - s), width_ * s, height_ * s};
    glassShape(rtv, w, h, bg, env_.cfg->menuGlass(), r, pt(env_.cfg->theme().stack.radius) * s, a, a);
}

void StackPopup::drawContent(ID2D1DeviceContext* d2d, float a) {
    const float k = (float)env_.cfg->motion().controlCenter.appearScale;
    float s = k + (1.0f - k) * a;
    d2d->SetTransform(D2D1::Matrix3x2F::Scale(s, s, D2D1::Point2F(width_ / 2, height_)) * D2D1::Matrix3x2F::Translation(margin(), margin()));
    const Palette& pal = env_.cfg->palette();
    const auto& st = env_.cfg->theme().stack;
    const auto& pn = env_.cfg->theme().panel;
    Color tc = pal.menuText;
    tc.a *= a;
    D2D1_COLOR_F text = toD2D(tc);
    // Заголовок: имя папки и кнопка «Открыть в Проводнике»
    brush_->SetColor(text);
    RectF ob = openButton();
    design().drawText(d2d, header_, title_, D2D1::RectF(pt(pn.padding), 0, ob.x - pt(8), gridTop_), brush_.Get());
    Color fill = pal.menuText;
    fill.a = (buttonPressed_ ? pn.pressAlpha : buttonHover_ ? pn.buttonFillAlpha + (pn.pressAlpha - pn.buttonFillAlpha) * 0.5f
                                                            : pn.buttonFillAlpha) * a;
    brush_->SetColor(toD2D(fill));
    d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(ob), ob.h / 2, ob.h / 2), brush_.Get());
    brush_->SetColor(text);
    design().drawText(d2d, button_, kOpenLabel, toD2D(ob), brush_.Get());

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
        RectF r{it.rect.x, it.rect.y - scroll_.value(), it.rect.w, it.rect.h};
        if (r.bottom() < gridTop_ || r.y > height_) continue;
        if ((int)i == hover_ || (int)i == pressed_) {
            Color hl = pal.menuText;
            hl.a = ((int)i == pressed_ ? pn.pressAlpha : pn.hoverAlpha) * a;
            brush_->SetColor(toD2D(hl));
            const float rad = pt(pn.cellRadius);
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(r.x + pt(2), r.y + pt(2), r.right() - pt(2), r.bottom() - pt(2)), rad, rad),
                                      brush_.Get());
        }
        float icon = pt(st.icon);
        D2D1_RECT_F ir = D2D1::RectF(r.cx() - icon / 2, r.y + pt(6), r.cx() + icon / 2, r.y + pt(6) + icon);
        if (it.icon) {
            D2D1_SIZE_F sz = it.icon->GetSize();
            float fit = std::min(icon / std::max(1.0f, sz.width), icon / std::max(1.0f, sz.height));
            float w = sz.width * fit, h = sz.height * fit;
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
        r.y -= scroll_.value();
        if (r.contains((float)p.x, (float)p.y)) return (int)i;
    }
    return -1;
}

void StackPopup::onMouse(UINT msg, POINT p) {
    const bool onButton = openButton().contains((float)p.x, (float)p.y);
    switch (msg) {
    case WM_MOUSELEAVE:
        if ((hover_ >= 0 || buttonHover_) && pressed_ < 0 && !buttonPressed_) {
            hover_ = -1;
            buttonHover_ = false;
            invalidate();
        }
        break;
    case WM_MOUSEMOVE: {
        int h = itemAt(p);
        if (h != hover_ || onButton != buttonHover_) {
            hover_ = h;
            buttonHover_ = onButton;
            invalidate();
        }
        break;
    }
    case WM_LBUTTONDOWN:
        pressed_ = itemAt(p);
        buttonPressed_ = onButton;
        invalidate();
        break;
    case WM_LBUTTONUP: {
        int idx = itemAt(p);
        const bool wasButton = buttonPressed_;
        buttonPressed_ = false;
        if (onButton && wasButton) {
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
        const float visible = height_ - gridTop_ - pt(4);
        scroll_.setMax(contentH_ - visible);
        if (scroll_.scrollBy(wheelPixels(p.x, pt(env_.cfg->theme().scrollLine), visible * 0.9f), env_.cfg->motion().scroll)) invalidate();
        break;
    }
    }
}

} // namespace tahoe
