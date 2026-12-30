#include "ui/ViewOptionsWindow.h"
#include "core/Lang.h"
#include "design/Design.h"
#include "platform/ShellOps.h"
#include "render/Draw2D.h"
#include "ui/Slider.h"

#include <propkey.h>

#include <thread>

namespace tahoe {

namespace {
constexpr int kMinIcon = 16, kMaxIcon = 256;
desk::SortKey kSorts[] = {desk::SortKey::None,       desk::SortKey::Name,        desk::SortKey::Kind, desk::SortKey::DateOpened,
                          desk::SortKey::DateModified, desk::SortKey::DateCreated, desk::SortKey::Size};
} // namespace

// ───────────────────────────── «Параметры вида» ─────────────────────────────

void ViewOptionsWindow::openNear(const MonitorInfo& monitor, POINT at) {
    const auto& d = env_.cfg->theme().desktopWindows;
    if (isOpen()) {
        SetForegroundWindow(inputWindow());
        return;
    }
    openWindow(monitor, SIZE{(LONG)d.viewWidth, 220}, at);
    layout();
}

void ViewOptionsWindow::setInfo(const desk::ViewInfo& vi) {
    info_ = vi;
    if (!drag_.held()) iconSize_ = vi.iconSize;
    invalidate();
}

void ViewOptionsWindow::layout() {
    const auto& d = env_.cfg->theme().desktopWindows;
    auto P = [&](float v) { return pt(v); };
    const float x0 = P(d.viewPad), right = width_ - P(d.viewPad);
    float y = titleHeight() + P(10);
    sortBox_ = RectF{P(d.viewPopupX), y + (P(d.viewPopupRow) - P(22)) / 2, right - P(d.viewPopupX), P(22)};
    y += P(d.viewPopupRow) + P(12);
    // Ползунок: подпись сверху, полоса между маленьким и большим значком
    slider_ = RectF{P(d.viewSliderLeft), y + P(24), width_ - P(d.viewSliderRight) - P(d.viewSliderLeft), P(16)};
    y += P(d.viewSliderRow) + P(12);
    snapBox_ = RectF{x0, y, right - x0, P(d.viewCheckRow)};
    y += P(d.viewCheckRow);
    iconsBox_ = RectF{x0, y, right - x0, P(d.viewCheckRow)};
    y += P(d.viewCheckRow) + P(d.viewPad);
    setHeightPt(y / scale());
}

SliderTrack ViewOptionsWindow::knobTrack() const {
    const float kw = pt(env_.cfg->theme().desktopWindows.viewKnobWidth);
    return SliderTrack{slider_.x - kw / 2, slider_.right() + kw / 2, kw};
}

// Общий ползунок (ui/Slider.h): за ручку — без прыжка, по полосе — ручка под курсор; размер — шагами по 4 px, ручка
// встаёт на шаг
void ViewOptionsWindow::dragSlider(float x, bool press) {
    const SliderTrack tr = knobTrack();
    const float t0 = (float)(iconSize_ - kMinIcon) / (kMaxIcon - kMinIcon);
    const float t = press ? drag_.press(tr, x, t0, pt(env_.cfg->theme().slider.grabSlop)) : drag_.drag(tr, x);
    const int v = std::clamp(kMinIcon + (int)std::lround(t * (kMaxIcon - kMinIcon) / 4.0f) * 4, kMinIcon, kMaxIcon);
    drag_.show((float)(v - kMinIcon) / (kMaxIcon - kMinIcon));
    if (v != iconSize_ || press) {
        iconSize_ = v;
        sendPending_ = true;
        invalidate();
    }
}

void ViewOptionsWindow::drawBody(ID2D1DeviceContext* d2d, float a) {
    const auto& d = env_.cfg->theme().desktopWindows;
    const Palette& pal = env_.cfg->palette();
    auto P = [&](float v) { return pt(v); };
    const float x0 = P(d.viewPad), right = width_ - P(d.viewPad);
    Font text = design().font(d.viewTextSize, scale());
    Font bold = design().font(d.viewTextSize, scale(), DWRITE_FONT_WEIGHT_SEMI_BOLD);
    const Color sep = env_.cfg->isDark() ? Color{1, 1, 1, 0.08f} : Color{0, 0, 0, 0.08f};
    const Color field = env_.cfg->isDark() ? Color{1, 1, 1, 0.08f} : Color{0, 0, 0, 0.05f};

    // «Сортировать:» и кнопка выбора с ⌃⌄
    design().drawText(d2d, bold, L"Сортировать:", D2D1::RectF(x0, sortBox_.y, sortBox_.x - P(8), sortBox_.bottom()), col(pal.label, a));
    d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(sortBox_), P(6), P(6)), col(pressed_ == 0 ? sep : field, a));
    const std::wstring sort = info_.autoArrange ? desk::sortKeyTitle(info_.sort) : L"не выбрано";
    design().drawText(d2d, text, sort, D2D1::RectF(sortBox_.x + P(10), sortBox_.y, sortBox_.right() - P(22), sortBox_.bottom()), col(pal.label, a));
    design().drawSymbol(d2d, "chevron.up.chevron.down", D2D1::Point2F(sortBox_.right() - P(12), sortBox_.cy()), P(9), col(pal.secondaryLabel, a),
                        DWRITE_FONT_WEIGHT_BOLD);
    float lineY = sortBox_.bottom() + (P(d.viewPopupRow) - P(22)) / 2 + P(6);
    d2d->FillRectangle(D2D1::RectF(0, lineY, width_, lineY + std::max(1.0f, P(0.5f))), col(sep, a));

    // «Размер значка: 48 × 48» и ползунок с делениями, как в Tahoe [M] rec17: ручка — вертикальная «таблетка», дорожка
    // слева от неё светлее (в активном окне — цвет акцента), точки-деления сразу под дорожкой
    const bool dark = env_.cfg->isDark();
    const std::wstring label = lang::trf(L"Размер значка:  {0} × {0}", {std::to_wstring(iconSize_)});
    design().drawText(d2d, bold, label, D2D1::RectF(x0, slider_.y - P(24), right, slider_.y - P(4)), col(pal.label, a));
    design().drawSymbol(d2d, "doc.fill", D2D1::Point2F(P(d.viewSmallDocX), slider_.cy()), P(d.viewSmallDoc), col(pal.secondaryLabel, a));
    design().drawSymbol(d2d, "doc.fill", D2D1::Point2F(width_ - P(d.viewBigDocRight), slider_.cy()), P(d.viewBigDoc), col(pal.secondaryLabel, a));
    const float th = P(4), ty = slider_.cy();
    const Color trackOff = dark ? Color{1, 1, 1, 0.09f} : Color{0, 0, 0, 0.08f};
    const Color trackOn = active_ ? pal.accent : (dark ? Color{1, 1, 1, 0.22f} : Color{0, 0, 0, 0.22f});
    d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(slider_.x, ty - th / 2, slider_.right(), ty + th / 2), th / 2, th / 2), col(trackOff, a));
    const int ticks = (int)d.viewTicks;
    for (int i = 0; i < ticks; ++i) {
        const float tx = slider_.x + slider_.w * i / (float)(ticks - 1);
        d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(tx, ty + P(d.viewTickOffset)), P(0.8f), P(0.8f)),
                         col(dark ? Color{1, 1, 1, 0.26f} : Color{0, 0, 0, 0.25f}, a));
    }
    const float t = (float)(iconSize_ - kMinIcon) / (kMaxIcon - kMinIcon);
    const float kx = knobTrack().knobX(drag_.shown(t));
    d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(slider_.x, ty - th / 2, kx, ty + th / 2), th / 2, th / 2), col(trackOn, a));
    // Ручка — вертикальная «таблетка» с тенью; зажатая — стекло, общее для всех ползунков оболочки (ui/Slider.h), тень
    // уходит вместе с таблеткой
    const float kw = P(d.viewKnobWidth), kh = P(d.viewKnobHeight), sh = P(0.5f);
    const float g = (float)std::clamp(knobGlass_.value(), 0.0, 1.0);
    if (g < 0.999f)
        d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(kx - kw / 2 - sh, ty - kh / 2, kx + kw / 2 + sh, ty + kh / 2 + sh * 2), kw / 2 + sh, kw / 2 + sh),
                                  col(Color{0, 0, 0, dark ? 0.35f : 0.16f}, a * (1.0f - g))); // тень
    const Color knob = dark ? Color{0.86f, 0.855f, 0.87f, 1} : Color{1, 1, 1, 1};
    const GlassKnobStyle st = sliderGlassStyle(pal, P(d.viewKnobPressWidth), P(d.viewKnobPressHeight), P(d.viewKnobPressRadius), P(d.viewKnobGlowDy));
    drawGlassKnob(d2d, D2D1::Point2F(kx, ty), kw, kh, g, a, st, D2D1::ColorF(knob.r, knob.g, knob.b, knob.a), col(Color{1, 1, 1, 1}, 1));
    lineY = slider_.bottom() + P(12);
    d2d->FillRectangle(D2D1::RectF(0, lineY, width_, lineY + std::max(1.0f, P(0.5f))), col(sep, a));

    // Флажки
    auto check = [&](const RectF& r, const std::wstring& title, bool on, int id) {
        const float s = P(14);
        const RectF b{r.x, r.cy() - s / 2, s, s};
        // В неактивном окне отмеченный флажок — серый с галочкой цвета текста, как у Mac
        Color fill = on && active_ ? pal.accent : field;
        if (pressed_ == id) fill.a = std::min(1.0f, fill.a + 0.1f);
        d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(b), P(3.5f), P(3.5f)), col(fill, a));
        if (on)
            design().drawSymbol(d2d, "checkmark", D2D1::Point2F(b.cx(), b.cy()), P(9), col(active_ ? pal.accentText : pal.label, a),
                                DWRITE_FONT_WEIGHT_BOLD);
        design().drawText(d2d, text, title, D2D1::RectF(b.right() + P(7), r.y, r.right(), r.bottom()), col(pal.label, a));
    };
    check(snapBox_, L"Привязывать к сетке", info_.snapToGrid, 2);
    check(iconsBox_, L"Показывать значки рабочего стола", !info_.iconsHidden, 3);
}

bool ViewOptionsWindow::bodyMouse(UINT msg, POINT p) {
    const float fx = (float)p.x, fy = (float)p.y;
    const RectF sliderHit{slider_.x - pt(10), slider_.y - pt(8), slider_.w + pt(20), slider_.h + pt(16)};
    switch (msg) {
    case WM_LBUTTONDOWN:
        if (sliderHit.contains(fx, fy)) {
            knobGlass_.setTarget(1.0, env_.cfg->motion().slider.knobGlass); // [M] зажатая ручка — стекло, как у всех ползунков
            dragSlider(fx, true);
            return true;
        }
        pressed_ = sortBox_.contains(fx, fy) ? 0 : snapBox_.contains(fx, fy) ? 2 : iconsBox_.contains(fx, fy) ? 3 : -1;
        invalidate();
        return pressed_ >= 0;
    case WM_MOUSEMOVE:
        if (drag_.held()) {
            dragSlider(fx, false);
            return true;
        }
        return false;
    case WM_LBUTTONUP: {
        if (drag_.held()) {
            drag_.release();
            knobGlass_.setTarget(0.0, env_.cfg->motion().slider.knobGlass);
            invalidate();
            if (onIconSize && !testMode()) onIconSize(iconSize_); // самопроверка рабочий стол не трогает
            sendPending_ = false;
            info_.iconSize = iconSize_;
            return true;
        }
        const int was = pressed_;
        pressed_ = -1;
        invalidate();
        if (was == 0 && sortBox_.contains(fx, fy) && onPopupMenu) {
            std::vector<MenuItem> items;
            for (desk::SortKey k : kSorts) {
                MenuItem it;
                it.title = desk::sortKeyTitle(k);
                it.checked = k == desk::SortKey::None ? !info_.autoArrange : info_.autoArrange && info_.sort == k;
                it.action = [this, k] {
                    if (onSort) onSort(k);
                    info_.autoArrange = k != desk::SortKey::None;
                    if (k != desk::SortKey::None) info_.sort = k;
                    invalidate();
                };
                items.push_back(std::move(it));
                if (k == desk::SortKey::None) items.push_back(MenuItem::sep());
            }
            const RECT& cr = contentRect();
            onPopupMenu(std::move(items), POINT{cr.left + (LONG)sortBox_.x, cr.top + (LONG)sortBox_.bottom() + (LONG)pt(2)});
        } else if (was == 2 && snapBox_.contains(fx, fy)) {
            info_.snapToGrid = !info_.snapToGrid;
            if (onSnap) onSnap(info_.snapToGrid);
        } else if (was == 3 && iconsBox_.contains(fx, fy)) {
            info_.iconsHidden = !info_.iconsHidden;
            if (onIconsHidden) onIconsHidden(info_.iconsHidden);
        }
        return was >= 0;
    }
    default: return false;
    }
}

void ViewOptionsWindow::onCaptureLost() {
    // Мышь отняли посреди нажатия (Win, Alt+Tab): ползунок отпускается как при отпускании кнопки (последний размер —
    // рабочему столу), иначе потом ездил за курсором без кнопки; нажатый флажок или «Сортировать» — без действия
    if (drag_.held()) {
        drag_.release();
        knobGlass_.setTarget(0.0, env_.cfg->motion().slider.knobGlass);
        if (onIconSize && !testMode()) onIconSize(iconSize_);
        sendPending_ = false;
        info_.iconSize = iconSize_;
        invalidate();
    }
    if (pressed_ >= 0) {
        pressed_ = -1;
        invalidate();
    }
    TahoeWindow::onCaptureLost();
}

bool ViewOptionsWindow::bodyTick(double dt) {
    const bool glass = knobGlass_.step(dt); // зажатая ручка становится стеклом и обратно
    if (!sendPending_ || !drag_.held()) return glass;
    // Пока тянут — размер уходит рабочему столу не чаще 10 раз в секунду (Проводник перестраивает все значки)
    sendWait_ -= dt;
    if (sendWait_ <= 0) {
        sendWait_ = 0.1;
        sendPending_ = false;
        if (onIconSize && !testMode()) onIconSize(iconSize_);
    }
    return true;
}

// ───────────────────────────── «Быстрый просмотр» ─────────────────────────────

void QuickLookWindow::newRequest() {
    ++requests_->generation;
    work_.cancelPending();
    std::lock_guard lock(requests_->mutex);
    requests_->ready.reset();
}

void QuickLookWindow::stopJobs() {
    newRequest();
    {
        std::lock_guard lock(requests_->mutex);
        requests_->notify = nullptr;
    }
    work_.close();
    openJobs_.close();
    cache_.clear();
    retained_ = 0;
    image_.Reset();
    noteLayout_.Reset();note_.clear();
    items_.clear();
}

void QuickLookWindow::openFor(std::vector<std::wstring> parsing, const MonitorInfo& monitor, IconLoader* photos, std::wstring photoName,std::wstring note) {
    if (parsing.empty()) return;
    items_ = std::move(parsing);
    index_ = 0;
    shelfPhoto_ = photos && items_.size()==1;
    photoName_ = std::move(photoName);
    note_=items_.size()==1?std::move(note):std::wstring{};
    noteLayout_.Reset();noteScroll_=noteMax_=noteWidth_=0;
    cache_.clear();
    retained_ = 0;
    const auto& d = env_.cfg->theme().desktopWindows;
    const float s = std::max(0.1f,env_.cfg->scaleFor(monitor.scale));
    const float maxW = (monitor.work.right - monitor.work.left) * d.quickLookScreen / s;
    const float maxH = (monitor.work.bottom - monitor.work.top) * d.quickLookScreen / s;
    const float side = std::max(90.f,std::min({d.quickLook, maxW, maxH - d.titleHeight - 44}));
    openWindow(monitor, SIZE{(LONG)side, (LONG)(side + d.titleHeight + 44)});
    pressed_ = -1;
    load();
}

void QuickLookWindow::releaseIfClosed() {
    if (items_.empty() || visible() || !appear_.resting()) return;
    newRequest();
    image_.Reset();
    cache_.clear();
    retained_ = 0;
    items_.clear();
    photoName_.clear();
    note_.clear();noteLayout_.Reset();noteScroll_=noteMax_=0;
    title_.clear();
    info_.clear();
    destroy();
}

void QuickLookWindow::load() {
    if (index_ >= items_.size()) return;
    newRequest();
    const auto state=requests_;
    const uint64_t gen=state->generation.load();
    const std::wstring p = items_[index_];
    const size_t slash = p.find_last_of(L"\\/");
    const auto suffix = items_.size()>1 ? L"  (" + lang::trf(L"{0} из {1}",{std::to_wstring(index_+1),std::to_wstring(items_.size())}) + L")" : L"";
    title_ = (shelfPhoto_ && !photoName_.empty() ? photoName_ : slash==p.npos ? p : p.substr(slash+1)) + suffix;
    image_.Reset();
    info_.clear();
    if(!note_.empty()) {
        title_=photoName_;
        info_=lang::tr(L"Текст с полки");
        invalidate();
        return;
    }
    if (shelfPhoto_) {
        const size_t dot = p.find_last_of(L'.');
        info_ = dot == p.npos ? L"" : p.substr(dot+1);
        if (!info_.empty()) CharUpperBuffW(info_.data(),(DWORD)info_.size());
    }
    const int px = (int)std::clamp(std::ceil(width_*1.5f),64.f,1536.f);
    for (auto it=cache_.begin();it!=cache_.end();++it) {
        if (it->index!=index_ || it->px!=px) continue;
        image_=it->image;
        info_=it->info;
        title_=it->title;
        std::rotate(cache_.begin(),it,it+1);
        invalidate();
        return;
    }
    invalidate();
    // Никогда не захватывать this. Результат на поколение один, сообщение не содержит указателей.
    if (!work_.submit([state,gen,p,px,shelf=shelfPhoto_]{
        if (gen!=state->generation) return;
        Result result{};
        result.gen=gen;
        result.px=px;
        try {
            result.image=IconLoader::loadNow((shelf?L"shelf:":L"thumb:")+p,px,{});
            if (gen!=state->generation) return;
            if (!shelf && !result.image.valid()) result.image=IconLoader::loadNow(p,256,{});
            ComPtr<IShellItem2> si;
            if (!shelf && gen==state->generation && SUCCEEDED(SHCreateItemFromParsingName(p.c_str(),nullptr,IID_PPV_ARGS(&si)))) {
                PWSTR raw=nullptr;
                if (SUCCEEDED(si->GetDisplayName(SIGDN_NORMALDISPLAY,&raw)) && raw) {
                    result.name=raw;
                    CoTaskMemFree(raw);
                    raw=nullptr;
                }
                if (SUCCEEDED(si->GetString(PKEY_ItemTypeText,&raw)) && raw) {
                    result.type=raw;
                    CoTaskMemFree(raw);
                }
                si->GetUInt64(PKEY_Size,&result.bytes);
            }
        } catch (...) {}
        std::lock_guard lock(state->mutex);
        if (gen!=state->generation || !state->notify) return;
        state->ready=std::move(result);
        if (!state->posted) state->posted=!!PostMessageW(state->notify,WM_APP_QUICKLOOK,0,0);
        if (!state->posted) state->ready.reset();
    })) {
        info_=lang::tr(L"Не удалось получить фото");
    }
}

void QuickLookWindow::deliver() {
    std::optional<Result> result;
    {
        std::lock_guard lock(requests_->mutex);
        requests_->posted=false;
        requests_->ready.swap(result);
    }
    if (!result || result->gen!=requests_->generation || !isOpen() || index_>=items_.size()) return;
    image_=makeBitmap(result->image);
    if (!shelfPhoto_) {
        info_=result->type;
        if (!result->name.empty()) title_=result->name+(items_.size()>1 ?
            L"  (" + lang::trf(L"{0} из {1}",{std::to_wstring(index_+1),std::to_wstring(items_.size())}) + L")" : L"");
        const auto bytes=result->bytes;
        if (bytes) {
            const double v=bytes>=1000000000 ? bytes/1e9 : bytes>=1000000 ? bytes/1e6 : bytes/1e3;
            info_+=(info_.empty()?L"":L" — ")+lang::number(v,1)+L" "+lang::tr(bytes>=1000000000?L"ГБ":bytes>=1000000?L"МБ":L"КБ");
        }
    }
    if (!image_) info_=lang::tr(L"Не удалось получить фото");
    const auto bytes=result->image.pixels.size();
    constexpr size_t limit=12u<<20;
    if (image_ && items_.size()>1 && bytes<=limit) {
        while (!cache_.empty() && (cache_.size()>=6 || retained_+bytes>limit)) {
            retained_-=cache_.back().bytes;
            cache_.pop_back();
        }
        cache_.push_front({index_,bytes,result->px,title_,info_,image_});
        retained_+=bytes;
    }
    invalidate();
}

void QuickLookWindow::drawBody(ID2D1DeviceContext* d2d, float a) {
    const Palette& pal = env_.cfg->palette();
    auto P = [&](float v) { return pt(v); };
    const float top = titleHeight(), bottom = height_ - P(44);
    if(!note_.empty()) {
        const float x=P(22),y=top+P(14),w=std::max(1.f,width_-2*x),h=std::max(1.f,bottom-y-P(10));
        if(!noteLayout_ || noteWidth_!=w) {
            noteWidth_=w;
            noteLayout_=design().layoutRaw(design().font(15,scale()),note_,w,5000000.f);
            if(noteLayout_) {
                noteLayout_->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
                noteLayout_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR);
                DWRITE_TEXT_METRICS metrics{};
                noteLayout_->GetMetrics(&metrics);
                noteMax_=std::max(0.f,metrics.height-h);
                noteScroll_=std::clamp(noteScroll_,0.f,noteMax_);
            }
        }
        if(noteLayout_) {
            d2d->PushAxisAlignedClip(D2D1::RectF(x,y,x+w,y+h),D2D1_ANTIALIAS_MODE_ALIASED);
            d2d->DrawTextLayout(D2D1::Point2F(x,y-noteScroll_),noteLayout_.Get(),col(pal.label,a));
            d2d->PopAxisAlignedClip();
            if(noteMax_>0) {
                const float thumb=std::min(h,std::max(P(18),h*h/(h+noteMax_)));
                const float at=y+(h-thumb)*noteScroll_/noteMax_;
                d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(width_-P(10),at,width_-P(6),at+thumb),P(2),P(2)),col(pal.secondaryLabel,.55f*a));
            }
        }
    } else if (image_) {
        const D2D1_SIZE_F bs = image_->GetSize();
        const float bw = width_ - P(24), bh = bottom - top - P(12);
        const float k = std::min({bw / std::max(1.0f, bs.width), bh / std::max(1.0f, bs.height), 2.0f});
        const float w = bs.width * k, h = bs.height * k, cx = width_ / 2, cy = (top + bottom) / 2;
        d2d->DrawBitmap(image_.Get(), D2D1::RectF(cx - w / 2, cy - h / 2, cx + w / 2, cy + h / 2), a, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
    }
    Font text = design().font(12, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
    design().drawText(d2d, text, info_, D2D1::RectF(P(12), bottom, width_ - P(12), bottom + P(20)), col(pal.secondaryLabel, a));
    // «Открыть» — справа внизу; «‹ ›» — если объектов несколько
    Font btn = design().font(12, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
    const float bw = design().measure(btn, L"Открыть") + P(24);
    openBox_ = RectF{(width_ - bw) / 2, bottom + P(18), bw, P(22)};
    d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(openBox_), P(11), P(11)), col(pressed_ == 0 ? pal.accent : pal.toolbarButton, a));
    design().drawText(d2d, btn, L"Открыть", toD2D(openBox_), col(pressed_ == 0 ? pal.accentText : pal.label, a));
    prevBox_ = nextBox_ = RectF{};
    if (items_.size() > 1) {
        prevBox_ = RectF{openBox_.x - P(34), openBox_.y, P(26), P(22)};
        nextBox_ = RectF{openBox_.right() + P(8), openBox_.y, P(26), P(22)};
        for (int i = 0; i < 2; ++i) {
            const RectF& r = i ? nextBox_ : prevBox_;
            d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(r), P(11), P(11)), col(pal.toolbarButton, a));
            design().drawSymbol(d2d, i ? "chevron.right" : "chevron.left", D2D1::Point2F(r.cx(), r.cy()), P(10), col(pal.label, a),
                                DWRITE_FONT_WEIGHT_BOLD);
        }
    }
}

bool QuickLookWindow::bodyMouse(UINT msg, POINT p) {
    if(msg==WM_MOUSEWHEEL && !note_.empty()) {
        noteScroll_=std::clamp(noteScroll_-pt(60)*float(p.x)/WHEEL_DELTA,0.f,noteMax_);
        invalidate();
        return true;
    }
    const float fx = (float)p.x, fy = (float)p.y;
    if (msg == WM_LBUTTONDOWN) {
        pressed_ = openBox_.contains(fx, fy) ? 0 : prevBox_.contains(fx, fy) ? 1 : nextBox_.contains(fx, fy) ? 2 : -1;
        invalidate();
        return pressed_ >= 0;
    }
    if (msg == WM_LBUTTONUP && pressed_ >= 0) {
        const int was = pressed_;
        pressed_ = -1;
        invalidate();
        if (was == 0 && openBox_.contains(fx, fy)) {
            const std::wstring item = items_[index_];
            if (openJobs_.submit([item]{shellops::open({item});},2,false)) hide(true);
        } else if (was == 1 && prevBox_.contains(fx, fy)) {
            index_ = (index_ + items_.size() - 1) % items_.size();
            load();
        } else if (was == 2 && nextBox_.contains(fx, fy)) {
            index_ = (index_ + 1) % items_.size();
            load();
        }
        return true;
    }
    return false;
}

bool QuickLookWindow::bodyKey(UINT msg, WPARAM wp) {
    if (msg != WM_KEYDOWN) return false;
    if(!note_.empty() && (wp==VK_UP || wp==VK_DOWN || wp==VK_PRIOR || wp==VK_NEXT || wp==VK_HOME || wp==VK_END)) {
        const auto delta=wp==VK_UP || wp==VK_DOWN?pt(24):std::max(pt(24),height_-titleHeight()-pt(84));
        noteScroll_=wp==VK_HOME?0:wp==VK_END?noteMax_:std::clamp(noteScroll_+(wp==VK_UP || wp==VK_PRIOR?-delta:delta),0.f,noteMax_);
        invalidate();return true;
    }
    if (wp == VK_SPACE) {
        hide(true); // пробел снова — закрыть, как в Finder
        return true;
    }
    if ((wp == VK_RIGHT || wp == VK_LEFT) && items_.size() > 1) {
        index_ = wp == VK_RIGHT ? (index_ + 1) % items_.size() : (index_ + items_.size() - 1) % items_.size();
        load();
        return true;
    }
    return false;
}

} // namespace tahoe
