// «Остров»: рисование видов, стекло кнопок, раскладка и попадания (ui/Island.h)
#include "ui/Island.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "core/WatchMotion.h"
#include "design/Design.h"
#include "platform/AppleIcons.h"
#include "render/Draw2D.h"
#include "render/IconTile.h"

#include <chrono>
#include <d2d1effects.h>

namespace tahoe {

namespace {

float smooth(float a, float b, float x) {
    const float t = clamp01((x - a) / (b - a));
    return t * t * (3 - 2 * t);
}

float lerp(float a, float b, float t) { return a + (b - a) * t; }

D2D1_COLOR_F white(float a) { return D2D1::ColorF(1, 1, 1, a); }
D2D1_COLOR_F withAlpha(const Color& c, float a) { return D2D1::ColorF(c.r, c.g, c.b, c.a * a); }

std::wstring clockText(double seconds) {
    const int s = (int)std::max(0.0, std::floor(seconds));
    wchar_t buf[40];
    if (s >= 3600) swprintf_s(buf, L"%d:%02d:%02d", s / 3600, s / 60 % 60, s % 60);
    else swprintf_s(buf, L"%d:%02d", s / 60, s % 60);
    return buf;
}

// Обратный отсчёт и «сколько осталось» — с округлением вверх, как у «Часов» и плеера Apple: минутный таймер начинается с «1:00»,
// последняя секунда — «0:01», и на нуле сразу сигнал (с округлением вниз «0:00» стояло секунду до сигнала [M живая запись
// 03.11]); прошло и осталось у песни в сумме — её длина
std::wstring countdownText(double seconds) { return clockText(std::ceil(std::max(0.0, seconds) - 0.001)); }

std::wstring sizeText(uint64_t bytes) {
    wchar_t buf[40];
    const double mb = bytes / 1048576.0;
    if (mb >= 1024) swprintf_s(buf, L"%.1f %s", mb / 1024, lang::tr(L"ГБ").c_str());
    else if (mb >= 10) swprintf_s(buf, L"%.0f %s", mb, lang::tr(L"МБ").c_str());
    else if (mb >= 0.1) swprintf_s(buf, L"%.1f %s", mb, lang::tr(L"МБ").c_str());
    else swprintf_s(buf, L"%.0f %s", bytes / 1024.0, lang::tr(L"КБ").c_str());
    std::wstring s = buf;
    if (!lang::en())
        for (auto& c : s)
            if (c == L'.') c = L',';
    return s;
}

std::wstring agoText(int64_t time) {
    const int64_t now = std::chrono::duration_cast<std::chrono::milliseconds>(std::chrono::system_clock::now().time_since_epoch()).count();
    const int64_t m = std::max<int64_t>(0, (now - time) / 60000);
    if (m < 1) return lang::tr(L"сейчас");
    if (m < 60) return lang::trf(L"{0} мин", {std::to_wstring(m)});
    if (m < 24 * 60) return lang::trf(L"{0} ч", {std::to_wstring(m / 60)});
    return lang::trf(L"{0} дн.", {std::to_wstring(m / (24 * 60))});
}

} // namespace

// ───────────────────────── мелочи ─────────────────────────

float Island::stage(float q, int index) const {
    // Каскад: каждый следующий элемент — на cascade позже (в долях пути содержимого)
    const auto& mo = env_.cfg->motion().island;
    // Задержка не больше 0.7 пути: последнему элементу всегда остаётся хотя бы 0.3 пути, и к концу он виден полностью
    // (иначе при быстром contentIn дальние элементы — «Снять» в панели снимка — не появлялись вовсе)
    const float c = (float)(mo.cascade / std::max(0.05, mo.contentIn.response));
    const float start = std::min(index * c, 0.7f);
    return clamp01((q - start) / (1.0f - start));
}

ComPtr<ID2D1Bitmap1> Island::bitmap(const std::vector<uint8_t>& px_, UINT w, UINT h) {
    ComPtr<ID2D1Bitmap1> b;
    if (px_.size() < (size_t)w * h * 4 || !w || !h) return b;
    const D2D1_BITMAP_PROPERTIES1 props =
        D2D1::BitmapProperties1(D2D1_BITMAP_OPTIONS_NONE, D2D1::PixelFormat(DXGI_FORMAT_B8G8R8A8_UNORM, D2D1_ALPHA_MODE_PREMULTIPLIED));
    env_.dev->d2d->CreateBitmap(D2D1::SizeU(w, h), px_.data(), w * 4, &props, &b);
    return b;
}

ComPtr<ID2D1Bitmap1> Island::bitmap(const IconImage& img) { return img.valid() ? bitmap(img.pixels, (UINT)img.width, (UINT)img.height) : nullptr; }

void Island::text(ID2D1DeviceContext* d2d, const std::wstring& s, float x, float y, float w, float size, DWRITE_FONT_WEIGHT weight, D2D1_COLOR_F c,
                  bool raw, TextAlign align, bool tabular, float marquee) {
    if (s.empty() || w <= 1 || c.a <= 0.003f) return;
    const float sc = scale() * env_.cfg->theme().island.sizeScale();
    Font f = design().font(size, sc, weight, align);
    const bool scroll = marquee >= 0;
    std::wstring key = s;
    key += L'\x1f' + std::to_wstring((int)(size * 10)) + L'/' + std::to_wstring((int)weight) + L'/' + std::to_wstring((int)w) + L'/' +
           std::to_wstring((int)align) + (tabular ? L"t" : L"") + (raw ? L"r" : L"") + (scroll ? L"m" : L"");
    auto it = textCache_.find(key);
    if (it == textCache_.end()) {
        if (textCache_.size() > 400) textCache_.clear();
        ComPtr<IDWriteTextLayout> lay = raw ? design().layoutRaw(f, s, scroll ? 10000.0f : w, f.lineHeight) : design().layout(f, s, scroll ? 10000.0f : w, f.lineHeight);
        if (!lay) return;
        if (!scroll) {
            ComPtr<IDWriteInlineObject> dots;
            env_.dev->dwrite->CreateEllipsisTrimmingSign(f.format.Get(), &dots);
            DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
            lay->SetTrimming(&trim, dots.Get());
            lay->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        }
        if (tabular) {
            ComPtr<IDWriteTypography> typo;
            if (SUCCEEDED(env_.dev->dwrite->CreateTypography(&typo)) &&
                SUCCEEDED(typo->AddFontFeature(DWRITE_FONT_FEATURE{DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES, 1})))
                lay->SetTypography(typo.Get(), DWRITE_TEXT_RANGE{0, (UINT32)s.size()});
        }
        it = textCache_.emplace(key, lay).first;
    }
    brush_->SetColor(c);
    if (scroll) {
        DWRITE_TEXT_METRICS tm{};
        it->second->GetMetrics(&tm);
        const float overflow = tm.widthIncludingTrailingWhitespace - w;
        if (overflow > 1) {
            // Бегущая строка [A «Музыка» Apple]: пауза, пока начало на месте, — влево с постоянной скоростью; за концом, через
            // промежуток, — снова начало; оно приходит на место — круг замкнулся, пауза (было «туда-обратно»)
            const auto& mo = env_.cfg->motion().island;
            const float textW = tm.widthIncludingTrailingWhitespace;
            const float loop = textW + px(env_.cfg->theme().island.marqueeGap);
            const float speed = std::max(1.0f, px((float)mo.marqueeSpeed));
            const float pause = (float)mo.marqueePause;
            const float t = std::fmod(marquee, pause + loop / speed);
            const float shift = t < pause ? 0.0f : std::min(loop, (t - pause) * speed);
            // Едет — кадры подряд; на паузе — ни одного, до её конца (tick ставит таймер)
            if (t < pause) marqueeWait_ = marqueeWait_ > 0 ? std::min(marqueeWait_, (double)(pause - t)) : (double)(pause - t);
            else marqueeLive_ = true;
            // Края тают [A iOS], а не режутся: правый — пока за ним текст, левый — пока за ним спрятано начало (у конца круга
            // начало подходит к краю — левый край снова чёткий, как у обычной строки)
            const D2D1_RECT_F box = D2D1::RectF(x, y - 2, x + w, y + f.lineHeight + 2);
            const float fw = std::min(px(env_.cfg->theme().island.titleFade), w * 0.25f);
            const float lf = clamp01(std::min(shift, loop - shift) / std::max(1.0f, fw)), rf = 1.0f;
            // Строка едет — картинкой с дробным сдвигом (текст Direct2D встаёт на целые пиксели — ступеньки); стоит — текстом
            ComPtr<ID2D1Bitmap> strip;
            if (shift > 0.01f) {
                const std::wstring bkey = key + L'#' + std::to_wstring((int)(c.r * 255)) + L',' + std::to_wstring((int)(c.g * 255)) + L',' +
                                          std::to_wstring((int)(c.b * 255));
                auto bt = marqueeCache_.find(bkey);
                if (bt == marqueeCache_.end()) {
                    if (marqueeCache_.size() > 8) marqueeCache_.clear();
                    ComPtr<ID2D1BitmapRenderTarget> rt;
                    if (SUCCEEDED(d2d->CreateCompatibleRenderTarget(D2D1::SizeF(std::ceil(textW) + 4, std::ceil(f.lineHeight) + 4), &rt))) {
                        ComPtr<IDWriteRenderingParams> params;
                        d2d->GetTextRenderingParams(&params);
                        rt->SetTextRenderingParams(params.Get());
                        rt->SetTextAntialiasMode(D2D1_TEXT_ANTIALIAS_MODE_GRAYSCALE);
                        rt->BeginDraw();
                        rt->Clear(D2D1::ColorF(0, 0, 0, 0));
                        brush_->SetColor(D2D1::ColorF(c.r, c.g, c.b, 1));
                        rt->DrawTextLayout(D2D1::Point2F(2, 2), it->second.Get(), brush_.Get());
                        ComPtr<ID2D1Bitmap> b;
                        if (SUCCEEDED(rt->EndDraw()) && SUCCEEDED(rt->GetBitmap(&b))) bt = marqueeCache_.emplace(bkey, b).first;
                        brush_->SetColor(c);
                    }
                }
                if (bt != marqueeCache_.end()) strip = bt->second;
            }
            auto draw = [&](float dx) {
                if (strip) {
                    const D2D1_SIZE_F sz = strip->GetSize();
                    d2d->DrawBitmap(strip.Get(), D2D1::RectF(dx - 2, y - 2, dx - 2 + sz.width, y - 2 + sz.height), c.a, D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                } else {
                    d2d->DrawTextLayout(D2D1::Point2F(dx, y), it->second.Get(), brush_.Get());
                }
            };
            const D2D1_GRADIENT_STOP stops[4] = {{0, D2D1::ColorF(0, 0, 0, 1 - lf)}, {fw / w, D2D1::ColorF(0, 0, 0, 1)},
                                                 {1 - fw / w, D2D1::ColorF(0, 0, 0, 1)}, {1, D2D1::ColorF(0, 0, 0, 1 - rf)}};
            ComPtr<ID2D1GradientStopCollection> stopList;
            ComPtr<ID2D1LinearGradientBrush> mask;
            if (fw > 1 && SUCCEEDED(d2d->CreateGradientStopCollection(stops, 4, &stopList)) &&
                SUCCEEDED(d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(x, 0), D2D1::Point2F(x + w, 0)),
                                                         stopList.Get(), &mask))) {
                d2d->PushLayer(D2D1::LayerParameters1(box, nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), 1.0f, mask.Get()),
                               nullptr);
                draw(x - shift);
                if (shift > 0.01f) draw(x - shift + loop);
                d2d->PopLayer();
            } else {
                d2d->PushAxisAlignedClip(box, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE);
                draw(x - shift);
                if (shift > 0.01f) draw(x - shift + loop);
                d2d->PopAxisAlignedClip();
            }
            return;
        }
    }
    d2d->DrawTextLayout(D2D1::Point2F(x, y), it->second.Get(), brush_.Get(),
        tabular && s.size()==1?D2D1_DRAW_TEXT_OPTIONS_NO_SNAP:D2D1_DRAW_TEXT_OPTIONS_NONE);
}

float Island::baselineOf(float size, DWRITE_FONT_WEIGHT weight) const {
    // Как раскладывает text(): строка посередине своей высоты — от её верха до базовой линии (по раскладке «0»)
    const int key = (int)std::lround(px(size) * 100) * 16 + (int)weight / 100;
    if (auto it = baselines_.find(key); it != baselines_.end()) return it->second;
    Font f = design().font(size, scale() * env_.cfg->theme().island.sizeScale(), weight);
    float b = px(size) * 0.955f;
    if (ComPtr<IDWriteTextLayout> lay = design().layoutRaw(f, L"0", 1000.0f, f.lineHeight)) {
        DWRITE_TEXT_METRICS tm{};
        DWRITE_LINE_METRICS lm{};
        UINT32 n = 0;
        if (SUCCEEDED(lay->GetMetrics(&tm)) && SUCCEEDED(lay->GetLineMetrics(&lm, 1, &n)) && n) b = tm.top + lm.baseline;
    }
    if (baselines_.size() > 64) baselines_.clear();
    baselines_[key] = b;
    return b;
}

void Island::textAt(ID2D1DeviceContext* d2d, const std::wstring& s, float x, float baseline, float w, float size, DWRITE_FONT_WEIGHT weight,
                    D2D1_COLOR_F c, TextAlign align, bool tabular, float marquee) {
    text(d2d, s, x, baseline - baselineOf(size, weight), w, size, weight, c, true, align, tabular, marquee);
}

void Island::blurredText(ID2D1DeviceContext* d2d, const std::wstring& s, float x, float y, float w, float size, DWRITE_FONT_WEIGHT weight,
                         D2D1_COLOR_F c, float sigma) {
    if (c.a <= 0.003f) return;
    ComPtr<ID2D1CommandList> list;
    ComPtr<ID2D1Image> old;
    ComPtr<ID2D1Effect> fx;
    if (sigma < 0.3f || FAILED(d2d->CreateCommandList(&list)) || FAILED(d2d->CreateEffect(CLSID_D2D1GaussianBlur, &fx))) {
        text(d2d, s, x, y, w, size, weight, c, true, TextAlign::Leading, true);
        return;
    }
    // Как размытие слоя (paint в drawContent): записать с нынешним переносом, нарисовать размытое без него
    D2D1_MATRIX_3X2_F m;
    d2d->GetTransform(&m);
    d2d->GetTarget(&old);
    d2d->SetTarget(list.Get());
    text(d2d, s, x, y, w, size, weight, c, true, TextAlign::Leading, true);
    d2d->SetTarget(old.Get());
    list->Close();
    fx->SetInput(0, list.Get());
    fx->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, sigma);
    fx->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_SOFT);
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    d2d->DrawImage(fx.Get());
    d2d->SetTransform(m);
}

float Island::rollText(ID2D1DeviceContext* d2d, int id, const std::wstring& s, float right, float baseline, float size, DWRITE_FONT_WEIGHT weight,
                       D2D1_COLOR_F c, bool roll) {
    if (s.empty()) return 0;
    Roll& r = rolls_[id];
    const ULONGLONG now = GetTickCount64();
    // [M запись пользователя 04.11: идущий таймер появлялся с «15:58» прошлого таймера и прокручивал его к «25:00»] Место,
    // которого не было на экране, встаёт сразу
    const bool fresh = !r.drawn || (double)(now - r.drawn) > env_.cfg->motion().island.rollFresh * 1000.0;
    r.drawn = now;
    if (r.cur != s) {
        if (!r.cur.empty() && roll && !fresh && !reducedMotion()) {
            r.prev = r.cur;
            r.at = now;
            const auto& mo = env_.cfg->motion().island;
            rollUntil_ = std::max(rollUntil_, now + (ULONGLONG)((mo.rollInDelay + mo.rollIn) * 1000) + 50);
        } else {
            r.prev.clear();
        }
        r.cur = s;
    }
    if (!roll) r.prev.clear();
    // [M IMG_3027 по кадрам] прежняя цифра за rollOut (≈ 0.08 с) уходит вниз, размываясь и тая; новая с rollInDelay приходит
    // сверху из размытия и встаёт за rollIn (к ≈ 0.27 с). Кривые — по кадрам Mac, не пружина: у цифры нет «перелёта»
    const auto& mo = env_.cfg->motion().island;
    const float tms = r.prev.empty() ? 1e9f : (float)(now - r.at);
    if (tms >= (float)((mo.rollInDelay + mo.rollIn) * 1000) + 30.0f) r.prev.clear();
    const float uo = clamp01(tms / (float)(mo.rollOut * 1000)), un = clamp01((tms - (float)(mo.rollInDelay * 1000)) / (float)(mo.rollIn * 1000));
    const float eo = uo * uo, en = 1.0f - (1.0f - un) * (1.0f - un) * (1.0f - un);
    Font f = design().font(size, scale() * env_.cfg->theme().island.sizeScale(), weight);
    // Места знаков — по раскладке всей строки с моноширинными цифрами: соседние не сдвигаются, когда меняется одна
    auto layoutOf = [&](const std::wstring& str, std::vector<float>& xs) -> float {
        xs.clear();
        ComPtr<IDWriteTextLayout> lay = design().layoutRaw(f, str, 10000.0f, f.lineHeight);
        if (!lay) return 0;
        ComPtr<IDWriteTypography> typo;
        if (SUCCEEDED(env_.dev->dwrite->CreateTypography(&typo)) && SUCCEEDED(typo->AddFontFeature(DWRITE_FONT_FEATURE{DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES, 1})))
            lay->SetTypography(typo.Get(), DWRITE_TEXT_RANGE{0, (UINT32)str.size()});
        for (UINT32 i = 0; i < (UINT32)str.size(); ++i) {
            FLOAT hx = 0, hy = 0;
            DWRITE_HIT_TEST_METRICS hm{};
            lay->HitTestTextPosition(i, FALSE, &hx, &hy, &hm);
            xs.push_back(hx);
        }
        DWRITE_TEXT_METRICS tm{};
        lay->GetMetrics(&tm);
        return tm.widthIncludingTrailingWhitespace;
    };
    std::vector<float> xs;
    const float width = layoutOf(s, xs);
    const float x0 = right - width, y = baseline - baselineOf(size, weight);
    auto glyph = [&](wchar_t ch, float x, float yy, float a) {
        if (a <= 0.003f) return;
        D2D1_COLOR_F cc = c;
        cc.a *= a;
        text(d2d, std::wstring(1, ch), x, yy, px(size) * 1.2f, size, weight, cc, true, TextAlign::Leading, true);
    };
    if (r.prev.empty()) {
        text(d2d, s, x0, y, width + px(2), size, weight, c, true, TextAlign::Leading, true);
        return width;
    }
    const float dy = px(size) * env_.cfg->theme().island.rollDrop, blurMax = px(size) * env_.cfg->theme().island.rollBlur;
    D2D1_COLOR_F co = c, cn = c;
    co.a *= 1.0f - uo;
    cn.a *= clamp01(un * 2.5f);
    if (r.prev.size() != s.size() || xs.size() != s.size()) {
        // Другая длина («10:00» → «9:59»): строки сменяются целиком
        std::vector<float> xp;
        const float wp = layoutOf(r.prev, xp);
        if (uo < 1.0f) blurredText(d2d, r.prev, right - wp, y + dy * eo, wp + px(2), size, weight, co, blurMax * uo);
        blurredText(d2d, s, x0, y - dy * (1 - en), width + px(2), size, weight, cn, blurMax * (1 - en));
        return width;
    }
    for (size_t i = 0; i < s.size(); ++i) {
        if (s[i] == r.prev[i]) {
            glyph(s[i], x0 + xs[i], y, 1);
        } else {
            const std::wstring was(1, r.prev[i]), now1(1, s[i]);
            if (uo < 1.0f) blurredText(d2d, was, x0 + xs[i], y + dy * eo, px(size) * 1.2f, size, weight, co, blurMax * uo);
            blurredText(d2d, now1, x0 + xs[i], y - dy * (1 - en), px(size) * 1.2f, size, weight, cn, blurMax * (1 - en));
        }
    }
    return width;
}

float Island::textWidth(const std::wstring& s, float size, DWRITE_FONT_WEIGHT weight, bool raw) const {
    // Замер — из кэша (сбрасывается с textCache_: настройки, язык, масштаб)
    std::wstring key = s;
    key += L'\x1f';
    key += std::to_wstring((int)std::lround(size * 100)) + L'.' + std::to_wstring((int)weight) + (raw ? L"r" : L"m");
    if (auto it = widthCache_.find(key); it != widthCache_.end()) return it->second;
    if (widthCache_.size() > 600) widthCache_.clear();
    Font f = design().font(size, scale() * env_.cfg->theme().island.sizeScale(), weight);
    const float w = raw ? design().measureRaw(f, s) : design().measure(f, s);
    widthCache_.emplace(std::move(key), w);
    return w;
}

void Island::roundedDigits(ID2D1DeviceContext* d2d, const std::wstring& s, float x, float y, float w, float size, D2D1_COLOR_F c,
                           DWRITE_FONT_WEIGHT weight, TextAlign align) {
    if (s.empty() || c.a <= 0.003f) return;
    const float fs = px(size);
    if (!roundedFormat_ || std::abs(roundedSize_ - fs) > 0.01f || roundedWeight_ != (int)weight) {
        roundedFormat_.Reset();
        roundedSize_ = fs;
        roundedWeight_ = (int)weight;
        // SF Pro Rounded (шрифты с Mac); нет — обычный SF Pro (Design), тоже с моноширинными цифрами
        IDWriteFontCollection* fonts = appFontCollection(env_.dev->dwrite.Get());
        UINT32 index = 0;
        BOOL exists = FALSE;
        if (fonts && SUCCEEDED(fonts->FindFamilyName(L"SF Pro Rounded", &index, &exists)) && exists &&
            FAILED(env_.dev->dwrite->CreateTextFormat(L"SF Pro Rounded", fonts, weight, DWRITE_FONT_STYLE_NORMAL,
                                                      DWRITE_FONT_STRETCH_NORMAL, fs, L"en-us", &roundedFormat_)))
            roundedFormat_.Reset();
        if (roundedFormat_) {
            roundedFormat_->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            roundedFormat_->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
        }
    }
    if (!roundedFormat_) {
        text(d2d, s, x, y, w, size, weight, c, true, align, true);
        return;
    }
    ComPtr<IDWriteTextLayout> lay;
    if (FAILED(env_.dev->dwrite->CreateTextLayout(s.c_str(), (UINT32)s.size(), roundedFormat_.Get(), w, fs * 1.2f, &lay))) return;
    lay->SetTextAlignment(align == TextAlign::Center ? DWRITE_TEXT_ALIGNMENT_CENTER : align == TextAlign::Trailing ? DWRITE_TEXT_ALIGNMENT_TRAILING
                                                                                                                    : DWRITE_TEXT_ALIGNMENT_LEADING);
    ComPtr<IDWriteTypography> typo;
    if (SUCCEEDED(env_.dev->dwrite->CreateTypography(&typo)) && SUCCEEDED(typo->AddFontFeature(DWRITE_FONT_FEATURE{DWRITE_FONT_FEATURE_TAG_TABULAR_FIGURES, 1})))
        lay->SetTypography(typo.Get(), DWRITE_TEXT_RANGE{0, (UINT32)s.size()});
    brush_->SetColor(c);
    d2d->DrawTextLayout(D2D1::Point2F(x, y), lay.Get(), brush_.Get());
}

void Island::icon(ID2D1DeviceContext* d2d, IslandIcon i, float x, float y, float size, D2D1_COLOR_F c, float level, float weight) {
    if (c.a <= 0.003f) return;
    brush_->SetColor(c);
    drawIslandIcon(d2d, env_.dev->d2dFactory.Get(), i, D2D1::Point2F(x, y), size, brush_.Get(), level, weight);
}

void Island::art(ID2D1DeviceContext* d2d, ID2D1Bitmap* bmp, const RectF& r, float radius, float alpha, IslandIcon fallback) {
    if (alpha <= 0.003f || r.w < 1) return;
    // Углы — «непрерывные», как у карточек острова (Apple: не дуга окружности, а squircle); круг (радиус — половина) —
    // обычный круг: непрерывной кривой некуда «разойтись»
    const float half = std::min(r.w, r.h) * 0.5f;
    const float ex = env_.cfg->theme().cornerExponent;
    const float n = 2.0f + (ex - 2.0f) * clamp01((half - radius) / std::max(1.0f, px(4)));
    ComPtr<ID2D1PathGeometry> shape = makeContinuousRect(env_.dev->d2dFactory.Get(), D2D1::RectF(r.x, r.y, r.right(), r.bottom()), std::min(radius, half), n);
    if (!shape) return;
    if (!bmp) {
        brush_->SetColor(white(0.12f * alpha));
        d2d->FillGeometry(shape.Get(), brush_.Get());
        icon(d2d, fallback, r.cx(), r.cy(), r.h * 0.5f, white(0.75f * alpha));
        return;
    }
    // Картинка — DrawBitmap с высококачественным уменьшением (обложка 224 px → 22 px в капсуле: кисть-картинка уменьшала без
    // предварительного сглаживания — «каша»), по форме — слоем с геометрией
    d2d->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), shape.Get()), nullptr);
    d2d->DrawBitmap(bmp, D2D1::RectF(r.x, r.y, r.right(), r.bottom()), alpha, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
    d2d->PopLayer();
    // Тонкая светлая кромка (artRim; у Apple её нет [M IMG_3028] — по умолчанию 0)
    const float rim = env_.cfg->theme().island.artRim;
    if (rim > 0.001f) {
        ComPtr<ID2D1PathGeometry> edge = makeContinuousRect(env_.dev->d2dFactory.Get(), D2D1::RectF(r.x + 0.5f, r.y + 0.5f, r.right() - 0.5f, r.bottom() - 0.5f),
                                                            std::max(0.0f, std::min(radius, half) - 0.5f), n);
        if (edge) {
            brush_->SetColor(white(rim * alpha));
            d2d->DrawGeometry(edge.Get(), brush_.Get(), 1.0f);
        }
    }
}

ComPtr<ID2D1PathGeometry> Island::artShape(const RectF& r, float radius) const {
    // Как в art(): «непрерывные» углы, у круга — дуга
    const float half = std::min(r.w, r.h) * 0.5f;
    const float ex = env_.cfg->theme().cornerExponent;
    const float n = 2.0f + (ex - 2.0f) * clamp01((half - radius) / std::max(1.0f, px(4)));
    return makeContinuousRect(env_.dev->d2dFactory.Get(), D2D1::RectF(r.x, r.y, r.right(), r.bottom()), std::min(radius, half), n);
}

void Island::artSoft(ID2D1DeviceContext* d2d, ID2D1Bitmap* bmp, const RectF& r, float radius, float alpha, float blurPx, float wash) {
    if (alpha <= 0.003f || r.w < 1) return;
    if (!bmp || (blurPx < 0.3f && wash < 0.003f)) {
        art(d2d, bmp, r, radius, alpha);
        return;
    }
    ComPtr<ID2D1PathGeometry> shape = artShape(r, radius);
    if (!shape) return;
    if (!flipBorder_ && SUCCEEDED(d2d->CreateEffect(CLSID_D2D1Border, &flipBorder_))) {
        flipBorder_->SetValue(D2D1_BORDER_PROP_EDGE_MODE_X, D2D1_BORDER_EDGE_MODE_CLAMP);
        flipBorder_->SetValue(D2D1_BORDER_PROP_EDGE_MODE_Y, D2D1_BORDER_EDGE_MODE_CLAMP);
        if (SUCCEEDED(d2d->CreateEffect(CLSID_D2D1GaussianBlur, &flipBlur_))) flipBlur_->SetInputEffect(0, flipBorder_.Get());
    }
    // [M IMG_3036] у Apple размыто только внутри обложки, края чёткие: картинка продолжена за края (Border), размыта и
    // обрезана формой; свет — прибавкой поверх, внутри той же формы
    d2d->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), shape.Get(), D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), alpha), nullptr);
    const D2D1_SIZE_F bs = bmp->GetSize();
    if (blurPx >= 0.3f && flipBlur_ && bs.width > 0 && bs.height > 0) {
        D2D1_MATRIX_3X2_F base;
        d2d->GetTransform(&base);
        flipBorder_->SetInput(0, bmp);
        flipBlur_->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, blurPx * bs.width / r.w); // в точках картинки (рисуется уменьшенной)
        d2d->SetTransform(D2D1::Matrix3x2F::Scale(r.w / bs.width, r.h / bs.height) * D2D1::Matrix3x2F::Translation(r.x, r.y) * base);
        const D2D1_RECT_F src = D2D1::RectF(0, 0, bs.width, bs.height);
        d2d->DrawImage(flipBlur_.Get(), nullptr, &src, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        d2d->SetTransform(base);
        // Вход не отвязывать: список команд переворота ссылается на эффект и рисуется позже (отвязанный — «неверная схема
        // эффектов», кадр не рисовался весь) — отвязывает drawArtFlip
    } else {
        d2d->DrawBitmap(bmp, D2D1::RectF(r.x, r.y, r.right(), r.bottom()), 1.0f, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
    }
    if (wash >= 0.003f) {
        brush_->SetColor(white(wash));
        d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_ADD);
        d2d->FillRectangle(D2D1::RectF(r.x, r.y, r.right(), r.bottom()), brush_.Get());
        d2d->SetPrimitiveBlend(D2D1_PRIMITIVE_BLEND_SOURCE_OVER);
    }
    d2d->PopLayer();
}

void Island::drawArtFlip(ID2D1DeviceContext* d2d, const RectF& r, float radius, float alpha) {
    // [M IMG_3036 по кадрам] видимая сторона: до середины — прежняя (от 0 к ребру, к ребру чуть размывается), за серединой —
    // новая (от ребра к 0 и чуть дальше): из размытия и света, они уходят по времени с середины (flipBackAt_)
    const auto& t = env_.cfg->theme().island;
    const auto& mo = env_.cfg->motion().island;
    const double v = artFlip_.value();
    const bool back = v >= 0.5;
    const float deg = (float)(180.0 * (back ? v - 1.0 : v)) * (float)flipDir_;
    ID2D1Bitmap* bmp = back ? art_.Get() : flipFrom_.Get();
    float blurPx = 0, wash = 0;
    if (!back) {
        blurPx = px(t.flipBlurOld) * std::abs(std::sin(deg * 3.14159265f / 180.0f));
    } else {
        const float u = flipBackAt_ ? (float)((double)(GetTickCount64() - flipBackAt_) / 1000.0) : 0.0f;
        blurPx = px(t.flipBlurNew) * (1.0f - smooth((float)mo.flipBlurHold, (float)(mo.flipBlurHold + mo.flipBlurFade), u));
        wash = t.flipWash * (1.0f - smooth(0.0f, (float)mo.flipWashFade, u));
    }
    if (!flipPersp_) d2d->CreateEffect(CLSID_D2D13DPerspectiveTransform, &flipPersp_);
    ComPtr<ID2D1CommandList> list;
    ComPtr<ID2D1Image> target;
    if (std::abs(deg) < 0.05f || !flipPersp_ || FAILED(d2d->CreateCommandList(&list))) {
        artSoft(d2d, bmp, r, radius, alpha, blurPx, wash);
        return;
    }
    // Сторона — в список команд (в точках экрана), потом поворот вокруг её вертикали с перспективой: «вперёд» — к вам идёт
    // правый край, «назад» — левый [M: ближний край выше дальнего на ≈ 3 % — глубина flipDepth сторон обложки]
    D2D1_MATRIX_3X2_F base;
    d2d->GetTransform(&base);
    d2d->GetTarget(&target);
    d2d->SetTarget(list.Get());
    artSoft(d2d, bmp, r, radius, alpha, blurPx, wash);
    d2d->SetTarget(target.Get());
    list->Close();
    const float cx = r.cx() * base._11 + r.cy() * base._21 + base._31, cy = r.cx() * base._12 + r.cy() * base._22 + base._32;
    const float side = r.w * std::hypot(base._11, base._12);
    flipPersp_->SetInput(0, list.Get());
    flipPersp_->SetValue(D2D1_3DPERSPECTIVETRANSFORM_PROP_INTERPOLATION_MODE, D2D1_3DPERSPECTIVETRANSFORM_INTERPOLATION_MODE_ANISOTROPIC);
    flipPersp_->SetValue(D2D1_3DPERSPECTIVETRANSFORM_PROP_DEPTH, std::max(1.0f, side * t.flipDepth));
    flipPersp_->SetValue(D2D1_3DPERSPECTIVETRANSFORM_PROP_PERSPECTIVE_ORIGIN, D2D1::Vector2F(cx, cy));
    flipPersp_->SetValue(D2D1_3DPERSPECTIVETRANSFORM_PROP_ROTATION_ORIGIN, D2D1::Vector3F(cx, cy, 0));
    // Знак: у эффекта положительный угол уводит правый край от вас (проверено по кадрам записи)
    flipPersp_->SetValue(D2D1_3DPERSPECTIVETRANSFORM_PROP_ROTATION, D2D1::Vector3F(0, -deg, 0));
    d2d->SetTransform(D2D1::Matrix3x2F::Identity());
    d2d->DrawImage(flipPersp_.Get());
    d2d->SetTransform(base);
    flipPersp_->SetInput(0, nullptr);
    if (flipBorder_) flipBorder_->SetInput(0, nullptr);
}

void Island::drawSkip(ID2D1DeviceContext* d2d, int button, float x, float y, float size, D2D1_COLOR_F c) {
    // [M IMG_3036 по кадрам] «назад/вперёд», когда отпустили: передний треугольник сжимается к своему острию и гаснет, задний
    // переезжает на его место (u^1.2 — разгон в начале), сзади вырастает новый — от точки чуть за своим основанием, тусклее, к
    // концу разгорается; потом символ подпрыгивает (skipBounce_). Треугольники — половины символа SF (по середине «чернил»)
    const int k = button == 0 ? 0 : 1;
    const IslandIcon ic = button == 0 ? IslandIcon::Backward : IslandIcon::Forward;
    const auto& mo = env_.cfg->motion().island;
    size *= 1.0f + (float)skipBounce_[k].value();
    const double el = skipAt_[k] ? (double)(GetTickCount64() - skipAt_[k]) / 1000.0 : 1e9;
    const float u = (float)(el / std::max(0.01, mo.skipShift));
    // Новый треугольник встаёт на место тусклее (skipDim) и разгорается (skipGlow)
    const float glow = u < 1.0f ? 1.0f - (float)mo.skipDim : 1.0f - (float)mo.skipDim * (float)std::exp(-(el - mo.skipShift) / std::max(0.01, mo.skipGlow));
    const char* sym = islandSymbol(ic);
    if ((u >= 1.0f && glow > 0.995f) || reducedMotion() || !sym || !design().hasSymbols()) {
        icon(d2d, ic, x, y, size, c);
        return;
    }
    const D2D1_RECT_F ink = design().symbolInk(sym, D2D1::Point2F(x, y), size * kIslandSymbolScale, DWRITE_FONT_WEIGHT_MEDIUM, true);
    const float d = button == 2 ? 1.0f : -1.0f; // куда смотрят острия
    const float mid = (ink.left + ink.right) * 0.5f, tri = (ink.right - ink.left) * 0.5f, cy = (ink.top + ink.bottom) * 0.5f;
    // Разрез — чуть ближе к заднему: основание переднего начинается на волос раньше середины, иначе его полоска уезжала с задним
    const float cut = mid - d * 0.06f * tri, top = ink.top - size, bottom = ink.bottom + size;
    const D2D1_RECT_F front = d > 0 ? D2D1::RectF(cut, top, ink.right + size, bottom) : D2D1::RectF(ink.left - size, top, cut, bottom);
    const D2D1_RECT_F rear = d > 0 ? D2D1::RectF(ink.left - size, top, cut, bottom) : D2D1::RectF(cut, top, ink.right + size, bottom);
    D2D1_MATRIX_3X2_F base;
    d2d->GetTransform(&base);
    auto piece = [&](const D2D1_RECT_F& clip, const D2D1_MATRIX_3X2_F& m, float a) {
        if (a <= 0.003f) return;
        d2d->SetTransform(m * base);
        d2d->PushAxisAlignedClip(clip, D2D1_ANTIALIAS_MODE_ALIASED);
        D2D1_COLOR_F cc = c;
        cc.a *= a;
        icon(d2d, ic, x, y, size, cc);
        d2d->PopAxisAlignedClip();
        d2d->SetTransform(base);
    };
    if (u >= 1.0f) { // переехали: передний — на месте, новый сзади разгорается
        piece(front, D2D1::IdentityMatrix(), 1.0f);
        piece(rear, D2D1::IdentityMatrix(), glow);
        return;
    }
    const float out = std::pow(clamp01(1.0f - u / (float)mo.skipOut), 1.1f);
    if (out > 0.12f) piece(front, D2D1::Matrix3x2F::Scale(out, out, D2D1::Point2F(d > 0 ? ink.right : ink.left, cy)), out);
    piece(rear, D2D1::Matrix3x2F::Translation(d * tri * std::pow(u, 1.2f), 0), 1.0f);
    const float in = clamp01((u - (float)mo.skipIn) / (1.0f - (float)mo.skipIn));
    const float ax = (d > 0 ? ink.left : ink.right) - d * (float)mo.skipFrom * tri;
    if (in > 0.01f) piece(rear, D2D1::Matrix3x2F::Scale(in, in, D2D1::Point2F(ax, cy)), in * (1.0f - (float)mo.skipDim * in));
}

void Island::wave(ID2D1DeviceContext* d2d, float right, float cy, float maxH, float bar, float gap, float alpha) {
    const int n = std::clamp((int)env_.cfg->theme().island.waveBars, 1, kMaxBars);
    float x = right - ((float)n * bar + (float)(n - 1) * gap);
    // [M iOS 27, IMG_3028] столбики — сверху цвет верха обложки, снизу — её низа (одна заливка на всю высоту волны)
    D2D1_COLOR_F c0 = tint_, c1 = tint2_;
    c0.a = c1.a = alpha * (media_.playing ? 1.0f : 0.55f);
    ComPtr<ID2D1GradientStopCollection> stops;
    ComPtr<ID2D1LinearGradientBrush> grad;
    const D2D1_GRADIENT_STOP g[2] = {{0, c0}, {1, c1}};
    ID2D1Brush* fill = brush_.Get();
    if (SUCCEEDED(d2d->CreateGradientStopCollection(g, 2, &stops)) &&
        SUCCEEDED(d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, cy - maxH * 0.5f), D2D1::Point2F(0, cy + maxH * 0.5f)),
                                                 stops.Get(), &grad)))
        fill = grad.Get();
    else
        brush_->SetColor(c0);
    for (int i = 0; i < n; ++i, x += bar + gap) {
        const float h = std::max(bar, maxH * clamp01(barLevel_[i]));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x, cy - h * 0.5f, x + bar, cy + h * 0.5f), bar * 0.5f, bar * 0.5f), fill);
    }
}

void Island::ring(ID2D1DeviceContext* d2d, float cx, float cy, float r, float width, float progress, D2D1_COLOR_F c, float alpha, bool spin) {
    D2D1_COLOR_F track = c;
    track.a *= 0.25f * alpha;
    brush_->SetColor(track);
    d2d->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), r, r), brush_.Get(), width);
    float a0 = -3.14159265f / 2, sweep = clamp01(progress) * 6.2831853f;
    if (spin) {
        a0 += (float)std::fmod(spin_, 1.0) * 6.2831853f;
        sweep = 6.2831853f * 0.28f;
    }
    if (sweep < 0.01f) return;
    ComPtr<ID2D1PathGeometry> geo;
    ComPtr<ID2D1GeometrySink> sink;
    if (FAILED(env_.dev->d2dFactory->CreatePathGeometry(&geo)) || FAILED(geo->Open(&sink))) return;
    sink->BeginFigure(D2D1::Point2F(cx + r * std::cos(a0), cy + r * std::sin(a0)), D2D1_FIGURE_BEGIN_HOLLOW);
    if (sweep >= 6.28f) {
        sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx - r * std::cos(a0), cy - r * std::sin(a0)), D2D1::SizeF(r, r), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE,
                                      D2D1_ARC_SIZE_SMALL));
        sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx + r * std::cos(a0), cy + r * std::sin(a0)), D2D1::SizeF(r, r), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE,
                                      D2D1_ARC_SIZE_SMALL));
    } else {
        const float a1 = a0 + sweep;
        sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx + r * std::cos(a1), cy + r * std::sin(a1)), D2D1::SizeF(r, r), 0, D2D1_SWEEP_DIRECTION_CLOCKWISE,
                                      sweep > 3.14159265f ? D2D1_ARC_SIZE_LARGE : D2D1_ARC_SIZE_SMALL));
    }
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    sink->Close();
    static ComPtr<ID2D1StrokeStyle> round;
    if (!round)
        env_.dev->d2dFactory->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND), nullptr, 0,
                                                &round);
    c.a *= alpha;
    brush_->SetColor(c);
    d2d->DrawGeometry(geo.Get(), brush_.Get(), width, round.Get());
}

// ───────────────────────── значки ─────────────────────────

void Island::trimIcons() {
    // В истории могут смениться тысячи программ и файлов. На экране — лишь
    // последние строки. Плитки строятся до 128 px (около 6 МиБ на 96 плиток).
    while (iconCache_.size() > 96) {
        auto old = std::min_element(iconCache_.begin(),iconCache_.end(),[&](auto& a, auto& b){
            return iconUsed_.at(a.first) < iconUsed_.at(b.first);
        });
        iconTile_.erase(old->first);
        iconUsed_.erase(old->first);
        iconCache_.erase(old);
    }
}

ID2D1Bitmap1* Island::appIcon(const Notice& n) {
    const std::wstring key = L"app:" + n.aumid + L"|" + n.app;
    if (auto it = iconCache_.find(key); it != iconCache_.end()) { iconUsed_[key] = ++iconClock_; return it->second.Get(); }
    if (iconTile_.count(key) || !svc_.icons) return nullptr; // уже ждём
    // Как в Dock: двойник на Mac — значок Apple из выгрузки; иначе — значок Windows на подложке Tahoe
    const auto style = appleicons::styleFrom(env_.cfg->theme().iconAppearance, env_.cfg->isDark());
    std::wstring src;
    int kind = (int)windowsIconKind(*env_.cfg);
    if (appleicons::available()) {
        const std::wstring apple = appleicons::forWindowsApp(n.app, std::wstring(), n.aumid, style, 128);
        if (!apple.empty()) {
            src = apple;
            kind = (int)IconTileKind::Apple;
        }
    }
    if (src.empty() && !n.logo.empty()) {
        // Плитка — не здесь: appIcon зовут посреди рисования острова, а renderIconTile рисует на том же контексте D2D своими
        // BeginDraw/EndDraw (вложенный BeginDraw запрещён, а её EndDraw закрывал рисование острова — первый кадр баннера
        // рисовался битым) [аудит 09.11]. Строится сразу после кадра (kTimerLogo → buildLogoTiles), этот кадр — без значка
        IconImage img;
        img.width = img.height = (int)n.logoSide;
        img.pixels = n.logo.get();
        logoWait_[key] = std::move(img);
        iconTile_[key] = (int)IconTileKind::Plate;
        if (HWND hit = inputWindow()) SetTimer(hit, kTimerLogo, USER_TIMER_MINIMUM, nullptr);
        return nullptr;
    }
    if (src.empty()) src = L"aumid:" + n.aumid;
    iconTile_[key] = kind;
    if (auto id = svc_.icons->request(src,128)) iconWait_[id] = key;
    else iconTile_.erase(key);
    return nullptr;
}

bool Island::drawPhoto(ID2D1DeviceContext* d2d, const Notice& n, ID2D1Bitmap1* app, const RectF& ir, float fill, float alpha) {
    if (!env_.cfg->theme().island.notifyPreview || n.photo.empty() || !n.photoSide) return false;
    auto it = photoCache_.find(n.id);
    if (it == photoCache_.end()) {
        if (photoCache_.size() > 48) photoCache_.clear(); // нужны только видимым: баннер и строки списка
        it = photoCache_.emplace(n.id, bitmap(n.photo.get(), n.photoSide, n.photoSide)).first;
    }
    if (!it->second) return false;
    const auto& t = env_.cfg->theme().island;
    auto* f = env_.dev->d2dFactory.Get();
    const float k = ir.w / px(t.iconBanner); // значок в списке меньше — всё пропорционально
    const float radius = n.photoRound ? ir.w * 0.5f : px(t.iconRadius) * k;
    ComPtr<ID2D1RoundedRectangleGeometry> frame;
    f->CreateRoundedRectangleGeometry(D2D1::RoundedRect(D2D1::RectF(ir.x, ir.y, ir.right(), ir.bottom()), radius, radius), &frame);
    ComPtr<ID2D1Geometry> shape = frame;
    RectF br{};
    if (app) {
        // Значок программы — в правом нижнем углу, чуть за краем; под ним в фото прорезь шириной gap
        const float bs = ir.w * t.photoBadge, out = px(t.photoBadgeOut) * k, gap = px(t.photoBadgeGap) * k;
        br = {ir.right() - bs + out, ir.bottom() - bs + out, bs, bs};
        const float hr = px(t.iconRadius) * bs / px(t.iconBanner) + gap;
        ComPtr<ID2D1RoundedRectangleGeometry> hole;
        ComPtr<ID2D1PathGeometry> cut;
        ComPtr<ID2D1GeometrySink> sink;
        if (frame && SUCCEEDED(f->CreateRoundedRectangleGeometry(D2D1::RoundedRect(D2D1::RectF(br.x - gap, br.y - gap, br.right() + gap, br.bottom() + gap), hr, hr), &hole)) &&
            SUCCEEDED(f->CreatePathGeometry(&cut)) && SUCCEEDED(cut->Open(&sink)) &&
            SUCCEEDED(frame->CombineWithGeometry(hole.Get(), D2D1_COMBINE_MODE_EXCLUDE, nullptr, sink.Get())) && SUCCEEDED(sink->Close()))
            shape = cut;
    }
    d2d->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), shape.Get()), nullptr);
    d2d->DrawBitmap(it->second.Get(), D2D1::RectF(ir.x, ir.y, ir.right(), ir.bottom()), alpha, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
    d2d->PopLayer();
    if (app) {
        const float fs = br.w * fill;
        d2d->DrawBitmap(app, D2D1::RectF(br.cx() - fs * 0.5f, br.cy() - fs * 0.5f, br.cx() + fs * 0.5f, br.cy() + fs * 0.5f), alpha,
                        D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
    }
    return true;
}

ID2D1Bitmap1* Island::pictureBitmap(const Notice& n) {
    if (!env_.cfg->theme().island.notifyPreview || n.picture.empty() || !n.pictureW || !n.pictureH || n.picture.size() < (size_t)n.pictureW * n.pictureH * 4) return nullptr;
    auto it = pictureCache_.find(n.id);
    if (it == pictureCache_.end()) {
        if (pictureCache_.size() > 24) pictureCache_.clear(); // нужны только видимым
        it = pictureCache_.emplace(n.id, bitmap(n.picture.get(), n.pictureW, n.pictureH)).first;
    }
    return it->second.Get();
}

void Island::drawPicture(ID2D1DeviceContext* d2d, const Notice& n, const RectF& r, float radius, float alpha) {
    ID2D1Bitmap1* bmp = pictureBitmap(n);
    if (!bmp || r.w < 1 || r.h < 1) return;
    ComPtr<ID2D1RoundedRectangleGeometry> frame;
    env_.dev->d2dFactory->CreateRoundedRectangleGeometry(D2D1::RoundedRect(D2D1::RectF(r.x, r.y, r.right(), r.bottom()), radius, radius), &frame);
    const D2D1_SIZE_F sz = bmp->GetSize();
    const float fit = std::max(r.w / sz.width, r.h / sz.height); // заполняя рамку, лишнее по краям — за ней
    d2d->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), frame.Get()), nullptr);
    d2d->DrawBitmap(bmp, D2D1::RectF(r.cx() - sz.width * fit * 0.5f, r.cy() - sz.height * fit * 0.5f, r.cx() + sz.width * fit * 0.5f, r.cy() + sz.height * fit * 0.5f),
                    alpha, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
    d2d->PopLayer();
}

ID2D1Bitmap1* Island::fileIcon(const std::wstring& path, bool photo) {
    const std::wstring key = L"file:" + path;
    if (auto it = iconCache_.find(key); it != iconCache_.end()) { iconUsed_[key] = ++iconClock_; return it->second.Get(); }
    if (iconTile_.count(key) || !svc_.icons) return nullptr;
    std::wstring src = (photo ? L"shelf:" : L"thumb:") + path;
    const DWORD attr = remotePath(path) ? INVALID_FILE_ATTRIBUTES : GetFileAttributesW(path.c_str()); // сетевой — без проверки: без сети ждала бы минутами
    if (attr != INVALID_FILE_ATTRIBUTES && (attr & FILE_ATTRIBUTE_DIRECTORY) && appleicons::available()) {
        const auto& th = env_.cfg->theme();
        const std::wstring folder = appleicons::folder(appleicons::folderKind(path), appleicons::folderColor(th.folderColor, th.accent), 128);
        if (!folder.empty()) src = folder;
    }
    iconTile_[key] = (int)IconTileKind::Original;
    if (auto id = svc_.icons->request(src,128)) iconWait_[id] = key;
    else iconTile_.erase(key);
    return nullptr;
}

void Island::buildLogoTiles() {
    // Вне рисования (по таймеру): renderIconTile ставит контексту D2D свою цель и рисует сама
    if (logoWait_.empty()) return;
    for (const auto& [key, img] : logoWait_) {
        iconCache_[key] = renderIconTile(*env_.dev, *env_.cfg, img, IconTileKind::Plate, 96);
        iconUsed_[key] = ++iconClock_;
    }
    trimIcons();
    logoWait_.clear();
    if (view_ != View::None) invalidate();
}

bool Island::iconReady(uint64_t id, const IconImage& img) {
    auto it = iconWait_.find(id);
    if (it == iconWait_.end()) return false;
    const std::wstring key = it->second;
    iconWait_.erase(it);
    if (key == L"shot") {
        shotBitmap_ = bitmap(img);
    } else {
        const int kind = iconTile_.count(key) ? iconTile_[key] : (int)IconTileKind::Original;
        iconCache_[key] = kind == (int)IconTileKind::Original ? bitmap(img) : renderIconTile(*env_.dev, *env_.cfg, img, (IconTileKind)kind, 128);
        iconUsed_[key] = ++iconClock_;
        trimIcons();
    }
    if (view_ != View::None) invalidate();
    return true;
}

// ───────────────────────── раскладка ─────────────────────────
// Раскрытый остров: одна страница; сверху — шапка (03.11, вместо точек страниц): слева переключатель страниц значками, справа
// «Очистить» — обе капсулы высотой tabHeight в tabInset от углов (угол карточки 28 − 14 = 14: концентрично), содержимое — ниже
// шапки (pageTop). Всё в px содержимого; r — прямоугольник вида (designRect), его верх — верх формы

RectF Island::clearRect(const RectF& r, Page page) const {
    // [M пользователь 03.11: «Очистить» не должна быть подсвечена, пока на неё не навести] — подпись в шапке справа; стекло
    // капсулы — только под курсором. Та же высота и тот же отступ от угла, что у переключателя слева: шапка симметрична
    const auto& t = env_.cfg->theme().island;
    if (!((page == Page::Shelf && std::any_of(shelf_.begin(),shelf_.end(),[](const auto& i){return !i.pinned;})) || (page == Page::Notices && !history_.empty()) ||
          (page==Page::Downloads && !finished_.empty()))) return RectF{};
    const float w = std::ceil(textWidth(lang::trc(L"остров", L"Очистить"), t.clearText, DWRITE_FONT_WEIGHT_SEMI_BOLD, true)) + px(2) + 2 * px(t.clearPad);
    return RectF{r.right() - px(t.tabInset) - w, px(t.tabInset), w, px(t.tabHeight)};
}

RectF Island::tilePlate(const RectF& tile) const {
    const auto& t = env_.cfg->theme().island;
    const float s = px(t.tileIcon + 2 * t.tilePad);
    return RectF{tile.cx() - s * 0.5f, tile.y, s, s};
}

RectF Island::shelfArrowRect(const RectF& r, int side) const {
    // У краёв ряда, по высоте — посередине значков; поверх тающего края
    const auto& t = env_.cfg->theme().island;
    const float d = px(t.shelfArrow);
    const float cy = pageTop() + px(t.tileIcon + 2 * t.tilePad) * 0.5f;
    const float cx = side == 0 ? r.x + px(t.margin) * 0.5f + d * 0.5f : r.right() - px(t.margin) * 0.5f - d * 0.5f;
    return RectF{cx - d * 0.5f, cy - d * 0.5f, d, d};
}

RectF Island::tileCloseRect(const RectF& tile) const {
    // [M макет пользователя 03.11] «×» — кружок на правом верхнем углу подложки, середина — на 4 внутрь по диагонали
    const auto& t = env_.cfg->theme().island;
    const RectF p = tilePlate(tile);
    const float d = px(t.tileClose);
    return RectF{p.right() - px(4) - d * 0.5f, p.y + px(4) - d * 0.5f, d, d};
}

ComPtr<ID2D1PathGeometry> Island::innerPlate(const RectF& p, const RectF& card, float cardRadius, float inner) const {
    const float R = std::min(cardRadius, std::min(card.w, card.h) * 0.5f);
    const float gl = p.x - card.x, gr = card.right() - p.right(), gt = p.y - card.y, gb = card.bottom() - p.bottom();
    auto at = [&](float gx, float gy) { return std::max(inner, R - std::max(gx, gy)); };
    const float radii[4] = {at(gl, gt), at(gr, gt), at(gr, gb), at(gl, gb)};
    return makeContinuousRect(env_.dev->d2dFactory.Get(), D2D1::RectF(p.x, p.y, p.right(), p.bottom()), radii, env_.cfg->theme().cornerExponent);
}

RectF Island::rowCloseRect(const RectF& row) const {
    // «×» строки — на месте «когда», на строке заголовка (посередине строки он наезжал на текст под заголовком)
    const auto& t = env_.cfg->theme().island;
    const float d = px(t.tileClose);
    return RectF{row.right() - px(10) - d, row.cy() - px(9) - d * 0.5f, d, d};
}

RectF Island::rowAt(const RectF& r, float slot) const {
    const auto& t = env_.cfg->theme().island;
    return RectF{r.x + px(8), pageTop() + slot * px(t.notesRow) - (float)noticeScrollShown_.value(), r.w - 2 * px(8), px(t.notesRow)};
}

RectF Island::rowRect(const RectF& r, int i) const {
    const auto& t = env_.cfg->theme().island;
    const float at = i >= 0 && i < (int)history_.size() && history_[i].placed ? (float)history_[i].slot.value() : (float)i;
    return RectF{r.x + px(8), pageTop() + at * px(t.notesRow) - (float)noticeScrollShown_.value(), r.w - 2 * px(8), px(t.notesRow)};
}

const Island::Banner* Island::bannerById(int id) const {
    id %= kStageStride; // ступень раскрытия уведомления — в старших разрядах номера вида
    for (const Banner& b : banners_)
        if (b.id == id) return &b;
    return nullptr;
}

std::wstring Island::noticeFullBody(const Notice& n) const {
    return !env_.cfg->theme().island.notifyPreview ? lang::tr(L"Новое уведомление") : n.body.empty() ? n.app : n.body;
}

// Ширина содержимого раскрытого уведомления: вся карточка без полей (текст, картинка, поле ответа — под шапкой, не в
// колонке справа от значка: под значком оставалась пустая чёрная полоса [пользователь 16.11])
static float noticeOpenWidth(float cardW, float margin) { return 2.0f * std::round(cardW * 0.5f) - 2 * margin; }

// Верх текста раскрытого уведомления — под шапкой (значок 40 на месте баннера) через noticeOpenGap
static float noticeOpenTop(float bannerH, float icon, float gap) { return std::round(bannerH) * 0.5f + icon * 0.5f + gap; }

float Island::noticeBodyHeight(const Notice& n) const {
    // Текст с переносами по словам, не больше noticeLines строк — во всю ширину карточки
    const auto& t = env_.cfg->theme().island;
    const float sc = scale() * t.sizeScale();
    Font f = design().font(t.bannerBody, sc, DWRITE_FONT_WEIGHT_REGULAR);
    const float tw = noticeOpenWidth(px(t.cardWidth), px(t.margin));
    ComPtr<IDWriteTextLayout> lay = design().layoutRaw(f, noticeFullBody(n), tw, f.lineHeight);
    if (!lay) return f.lineHeight;
    lay->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    DWRITE_TEXT_METRICS tm{};
    lay->GetMetrics(&tm);
    const int lines = std::clamp((int)tm.lineCount, 1, std::max(1, (int)t.noticeLines));
    return lines * f.lineHeight;
}

float Island::noticePictureHeight(const Notice& n) const {
    if (!env_.cfg->theme().island.notifyPreview || n.picture.empty() || !n.pictureW || !n.pictureH) return 0;
    const auto& t = env_.cfg->theme().island;
    const float tw = noticeOpenWidth(px(t.cardWidth), px(t.margin));
    return std::round(std::min(tw * n.pictureH / (float)n.pictureW, px(t.noticePictureMaxHeight)));
}

float Island::noticeFullHeight(const Notice& n, int stage) const {
    // Шапка — как у баннера (значок на том же месте), под ней текст во всю ширину, ниже — картинка сообщения; снизу
    // поле — как сверху у значка
    const auto& t = env_.cfg->theme().island;
    const float bh = std::round(px(t.bannerHeight));
    const float pad = (bh - px(t.iconBanner)) * 0.5f;
    const float pic = noticePictureHeight(n);
    float h = noticeOpenTop(px(t.bannerHeight), px(t.iconBanner), px(t.noticeOpenGap)) + noticeBodyHeight(n) +
              (pic > 0 ? px(t.noticePictureGap) + pic : 0.0f) + pad;
    if (stage >= 2) h += px(t.replyGap) + px(t.replyHeight);
    return std::max(bh, h);
}

RectF Island::replyFieldRect(const RectF& r, const Notice& n) const {
    const auto& t = env_.cfg->theme().island;
    const float m = px(t.margin);
    const float pic = noticePictureHeight(n);
    const float y = noticeOpenTop(px(t.bannerHeight), px(t.iconBanner), px(t.noticeOpenGap)) + noticeBodyHeight(n) +
                    (pic > 0 ? px(t.noticePictureGap) + pic : 0.0f) + px(t.replyGap);
    return RectF{r.x + m, y, r.w - 2 * m, px(t.replyHeight)};
}

std::vector<RectF> Island::buttonRects(const RectF& r, Page page) const {
    std::vector<RectF> out;
    if ((page==Page::Timer && timerTotal_>0) || (page==Page::Stopwatch && stopwatchOn_)) {
        const auto run = runButtons(r);
        out.assign(run.begin(), run.end());
    }
    return out;
}

std::array<RectF, 2> Island::runButtons(const RectF& r) const {
    // [M iOS 27] таймер идёт — слева два круга: пауза (оранжевым) и отмена (серым), посередине капсулы по высоте. Рисуются и у
    // уходящей капсулы отменённого таймера (нажимать их тогда нельзя — buttonRects пуст)
    const auto& t = env_.cfg->theme().island;
    const float d = px(t.runButton), cy = pageY0() + px(t.timerHeight) * 0.5f, x0 = r.x + px(t.runFirstX);
    return {RectF{x0 - d * 0.5f, cy - d * 0.5f, d, d}, RectF{x0 + d + px(t.runGap) - d * 0.5f, cy - d * 0.5f, d, d}};
}

float Island::pageY0() const { return (float)header_.value() * headerExtra(); }

Island::MediaGeom Island::mediaGeom(const RectF& r) const {
    // [M iOS 27, IMG_3028, pt × 0.8] обложка в углу на полях mediaInset / mediaTop; название и исполнитель — по базовым линиям
    // от середины обложки; волна — у правого поля, выше середины обложки; полоса и время — под обложкой; кнопки — ниже
    const auto& t = env_.cfg->theme().island;
    MediaGeom g;
    const float y0 = pageY0(), in = px(t.mediaInset), as = px(t.art);
    g.art = RectF{r.x + in, y0 + px(t.mediaTop), as, as};
    const int n = std::clamp((int)t.waveBars, 1, kMaxBars);
    const float waveW = n * px(t.waveBar) + (n - 1) * px(t.waveGap);
    g.waveRight = r.right() - in - px(5);
    g.waveCy = g.art.cy() - px(7);
    g.textX = g.art.right() + px(t.mediaTextGap);
    g.textW = g.waveRight - waveW - px(10) - g.textX;
    g.titleBase = g.art.cy() - px(5);
    g.artistBase = g.art.cy() + px(12);
    g.progressY = g.art.bottom() + px(t.progressGap);
    g.timeLeftX = r.x + in;
    g.timeRightX = r.right() - in;
    g.trackX0 = g.timeLeftX + px(t.timeWidth + t.timeGap);
    g.trackX1 = g.timeRightX - px(t.timeWidth + t.timeGap);
    g.controlsY = g.progressY + px(t.controlsGap);
    return g;
}

RectF Island::rulerRect(const RectF& r) const {
    const auto& t = env_.cfg->theme().island;
    const float y0 = pageY0(), top = y0 + px(t.rulerLabelY) - px(t.rulerLabelSize);
    return RectF{r.x + px(t.margin), top, r.w - 2 * px(t.margin), y0 + px(t.rulerPointerY + t.rulerPointerH) + px(4) - top};
}

std::vector<RectF> Island::bannerButtons(const RectF& r, const Banner& b) const {
    const auto& t = env_.cfg->theme().island;
    std::vector<RectF> out;
    if (b.kind != BannerKind::Download && b.kind != BannerKind::Screenshot) return out;
    // Концентрично торцу капсулы — на одном поле от края со всех сторон, как «стоп» записи и значок слева [дизайн-ревью
    // 05.11: у загрузки и снимка кнопки были прижаты к торцу, сверху и снизу оставалось больше]
    const float bs = px(t.button), e = (r.h - bs) * 0.5f;
    for (int i = 0; i < 2; ++i) out.push_back(RectF{r.right() - e - (2 - i) * bs - (1 - i) * px(8), e, bs, bs});
    return out;
}

float Island::chargeFit(const Banner& b) const {
    // Те же шрифты и отступы, что в drawBanner; у текста — запас 2 px: DirectWrite округляет иначе, и строка уходила в «…».
    // «Зарядка» … «100 %» и батарейка: между словом и процентом — не меньше двух полей
    const auto& t = env_.cfg->theme().island;
    const float m = px(t.margin);
    const float label = textWidth(lang::tr(b.kind == BannerKind::Charging ? L"Зарядка" : L"Низкий заряд"), t.capsuleText, DWRITE_FONT_WEIGHT_SEMI_BOLD, false);
    const float pct = textWidth(L"100 %", t.capsuleText, DWRITE_FONT_WEIGHT_SEMI_BOLD);
    const float need = 2 * m + std::ceil(label + pct) + px(2) + 2 * m + px(6) + px(t.chargeBattery) * 0.88f;
    return std::clamp(need, std::min(px(t.idleWidth), px(t.chargeWidth)), px(t.chargeWidth));
}

std::wstring Island::dropCount() const {
    if (dropImage_) return lang::tr(L"Сохранить изображение");
    return dropPaths_.empty() ? lang::tr(L"Файлы останутся на полке")
                              : lang::plural((long long)dropPaths_.size(), L"объект", L"объекта", L"объектов", L"item", L"items");
}

float Island::dropFit() const { return trayFit(lang::tr(L"Положить на полку"), dropCount(), false); }

float Island::trayFit(const std::wstring& title, const std::wstring& sub, bool rawSub) const {
    // Как drawDrop и баннер «Полка»: ведущий значок (bannerLead), textGap, две строки, поле margin; не шире cardWidth. Запас
    // 2 px — DirectWrite округляет иначе, и строка уходила в «…»
    const auto& t = env_.cfg->theme().island;
    const float textW = std::max(textWidth(title, t.bannerTitle, DWRITE_FONT_WEIGHT_SEMI_BOLD, false), textWidth(sub, t.bannerSubtitle, DWRITE_FONT_WEIGHT_REGULAR, rawSub));
    const float need = px(t.margin) + px(t.iconBanner) + px(t.textGap) + std::ceil(textW) + px(2) + px(t.margin) + px(4);
    return std::min(need, px(t.cardWidth));
}

RectF Island::bannerLead(const RectF& r) const {
    // Ведущий элемент всех баннеров один: iconBanner на поле margin, посередине высоты баннера (значок уведомления, файл
    // загрузки, обложка новой песни, круглое стекло полки; у снимка — миниатюра той же высоты)
    const auto& t = env_.cfg->theme().island;
    const float is = px(t.iconBanner);
    return RectF{r.x + px(t.margin), (std::round(px(t.bannerHeight)) - is) * 0.5f, is, is};
}

RectF Island::recordStopButton(const RectF& r) const {
    // На одном поле от края со всех сторон: круг концентричен торцу капсулы
    const auto& t = env_.cfg->theme().island;
    const float bs = px(t.button), top = r.h * 0.5f - bs * 0.5f;
    return RectF{r.right() - top - bs, top, bs, bs};
}

float Island::shelfStart(const RectF& r) const {
    // Плитки (загрузки, потом файлы) — посередине, если не заполняют полку; заполняют — от левого поля, дальше прокрутка. Число
    // плиток — пружиной (shelfCount_): убрали плитку — ряд сдвигается к середине плавно, вместе с формой
    const auto& t = env_.cfg->theme().island;
    const float n = std::max(0.0f, (float)shelfCount_.value());
    const float row = n * px(t.tile) + std::max(0.0f, n - 1) * px(t.tileGap);
    const float room = r.w - 2 * px(t.margin);
    return r.x + px(t.margin) + std::max(0.0f, (room - row) * 0.5f) - (float)shelfScrollShown_.value();
}

std::vector<RectF> Island::tileRects(const RectF& r) const {
    // Плитка: подложка под значком (tileIcon + 2 · tilePad), под ней имя в две строки; место — пружиной (ShelfItem::slot)
    const auto& t = env_.cfg->theme().island;
    std::vector<RectF> out;
    const float w = px(t.tile), h = px(t.tileIcon + 2 * t.tilePad + t.tileName + 2 * t.tileLine), step = px(t.tile + t.tileGap);
    const float x0 = shelfStart(r), top = pageTop();
    for (const ShelfItem& it : shelf_) out.push_back(RectF{x0 + (float)it.slot.value() * step, top, w, h});
    return out;
}

RectF Island::tileAt(const RectF& r, float slot) const {
    const auto& t = env_.cfg->theme().island;
    const float w = px(t.tile), h = px(t.tileIcon + 2 * t.tilePad + t.tileName + 2 * t.tileLine), step = px(t.tile + t.tileGap);
    return RectF{shelfStart(r) + slot * step, pageTop(), w, h};
}

std::vector<RectF> Island::presetRects(const RectF& r) const {
    // [M iOS 27] таймер не идёт — «Запустить таймер» слева внизу (капсула по подписи)
    const auto& t = env_.cfg->theme().island;
    const float tw = std::ceil(textWidth(lang::tr(L"Запустить таймер"), t.startText, DWRITE_FONT_WEIGHT_SEMI_BOLD)) + px(2);
    return {RectF{r.x + px(t.startX), pageY0() + px(t.startY), tw + 2 * px(t.startPad), px(t.startH)}};
}

Island::Hit Island::hitAt(POINT p) const {
    Hit h;
    if (view_ == View::None || layers_.empty()) return h;
    const auto& t = env_.cfg->theme().island;
    const float x = (float)p.x, y = (float)p.y;
    const RectF s = shapeRect();
    if (view_==View::Compact) for (unsigned side=0;side<3;++side) {
        const RectF b=satellite(side);
        if (b.w<=4) continue;
        const float dx=x-b.cx(),dy=y-b.cy();
        if (dx*dx+dy*dy<=b.w*b.w*.25f) {
            const auto activity=activities()[side+1];
            if (activity!=Act::None) return Hit{Hit::Bubble,int(activity)};
        }
    }
    const Layer& l = layers_.back();
    const RectF r = designRect(l);
    auto inside = [&](const RectF& q, float pad = 0) { return q.w > 0 && x >= q.x - pad && x < q.right() + pad && y >= q.y - pad && y < q.bottom() + pad; };
    switch (view_) {
    case View::Capture: {
        if (l.sub == 3) return liveHit(r, p); // плашка «вживую» (IslandLive.cpp)
        if (inside(recordStopButton(r), px(2))) return Hit{Hit::Button, 0};
        return Hit{Hit::None, 0};
    }
    case View::Banner: {
        const Banner* b = bannerById(l.sub);
        if (!b) return Hit{Hit::Banner, 0};
        if (b->kind == BannerKind::Notice && l.sub / kStageStride >= 2 && inside(replyFieldRect(r, b->notice), px(2))) return Hit{Hit::Field, 0};
        const auto buttons = bannerButtons(r, *b);
        for (size_t i = 0; i < buttons.size(); ++i)
            if (inside(buttons[i], px(3))) return Hit{Hit::Button, (int)i};
        const float m = px(t.margin);
        if (b->kind == BannerKind::Screenshot) {
            const float th = r.h - 2 * m;
            if (inside(RectF{r.x + m, m, th * 16 / 9, th})) return Hit{Hit::Thumb, 0};
        }
        if (b->kind == BannerKind::Download && inside(RectF{r.x + m, (r.h - px(t.iconBanner)) * 0.5f, px(t.iconBanner), px(t.iconBanner)}, px(2)))
            return Hit{Hit::Thumb, 0}; // значок файла — его можно утащить
        return Hit{Hit::Banner, 0};
    }
    case View::Expanded: {
        const auto ps = pages();
        // Шапка: переключатель страниц (вся дорожка — сегменты встык) и «Очистить»
        if (ps.size() >= 2 && headerShow_.value() > 0.5) {
            const RectF tr = tabTrack(s, (float)ps.size());
            if (inside(tr))
                for (int i = 0; i < (int)ps.size(); ++i)
                    if (x < tabRect(s, i).right() || i + 1 == (int)ps.size()) return Hit{Hit::Tab, i};
        }
        if (auto c=clearRect(r,(Page)l.sub); c.w>0 && inside(c,px(2))) return Hit{Hit::Clear, 0};
        switch ((Page)l.sub) {
        case Page::Media: {
            const MediaGeom g = mediaGeom(r);
            const float hr = px(t.controlHit);
            for (int i = 0; i < 3; ++i) {
                const float bx = r.cx() + (i - 1) * px(t.controlSkipDX);
                if ((x - bx) * (x - bx) + (y - g.controlsY) * (y - g.controlsY) <= hr * hr) return Hit{Hit::Button, i};
            }
            if (onAudioOutput && inside(outputRect(r))) return Hit{Hit::Button, 3};
            if (media_.duration > 0 && media_.canSeek && std::abs(y - g.progressY) <= px(t.progressHit) && x >= g.trackX0 - px(6) && x <= g.trackX1 + px(6))
                return Hit{Hit::Seek, 0};
            if (y < g.art.bottom() + px(4)) return Hit{Hit::Art, 0}; // обложка и название — открыть плеер
            return Hit{Hit::Body, 0};
        }
        case Page::Downloads: return transferHit(r,p);
        case Page::Shelf: {
            for(int i=0;i<4;++i)
                if (inside(boardRect(r,i))) return i==3?Hit{Hit::ShelfMore,0}:Hit{Hit::Board,i};
            const auto tiles = tileRects(r);
            const bool inRow = x >= r.x + px(t.margin) - px(6) && x <= r.right() - px(t.margin) + px(6);
            for (int side = 0; side < 2; ++side)
                if (shelfArrow_[side].value() > 0.5 && inside(shelfArrowRect(r, side), px(2))) return Hit{Hit::ShelfArrow, side};
            // «×» — у плитки под курсором (видна только у неё; кружок выходит за плитку — его край тоже её)
            if (inRow && (hot_.kind == Hit::Tile || hot_.kind == Hit::TileClose) && hot_.index >= 0 && hot_.index < (int)tiles.size() &&
                inside(tileCloseRect(tiles[hot_.index]), px(2)))
                return Hit{Hit::TileClose, hot_.index};
            for (size_t i = 0; i < tiles.size(); ++i)
                if (inside(tiles[i]) && inRow) return Hit{Hit::Tile, (int)i};
            return Hit{Hit::None, 0};
        }
        case Page::Notices: {
            const float top = pageTop();
            if (y < top) return Hit{};
            for (int i = 0; i < (int)history_.size(); ++i) {
                const RectF rr = rowRect(r, i);
                if (!inside(rr)) continue;
                if (inside(rowCloseRect(rr), px(3))) return Hit{Hit::RowClose, i};
                return Hit{Hit::Row, i};
            }
            return Hit{};
        }
        case Page::Stopwatch:
        case Page::Timer: {
            const auto page=Page(l.sub);
            if (page==Page::Stopwatch || timerTotal_>0) {
                const auto buttons = buttonRects(r, page);
                for (size_t i = 0; i < buttons.size(); ++i)
                    if (inside(buttons[i], px(2))) return Hit{Hit::Button, (int)i};
                return Hit{};
            }
            if (inside(presetRects(r)[0], px(2))) return Hit{Hit::Preset, 0};
            if (inside(rulerRect(r))) return Hit{Hit::Ruler, 0};
            return Hit{};
        }
        }
        return h;
    }
    default: return Hit{Hit::Body, 0};
    }
}

// ───────────────────────── стекло ─────────────────────────
// Сам вырез — глубокий чёрный (как у Apple); стекло Liquid Glass — только у того, к чему тянется рука: капсула
// «Очистить», кнопки таймера и баннеров, капсулы выбора времени, выбранные и наведённые плитки полки, строка
// уведомления под курсором, «карман» для файлов

void Island::glassForLayer(const Layer& l, const RectF& r, float q, std::vector<GlassItem>& out) {
    const auto& t = env_.cfg->theme().island;
    const float a = stage(q, 1);
    if (a <= 0.01f) return;
    auto item = [&](const RectF& rc, float radius, float alpha, float glow, Color tint = Color{0, 0, 0, 0}, float press = 0) {
        GlassItem g;
        g.r = rc;
        g.radius = radius;
        if (press > 0.001f) {
            // Нажата: раздувается во все стороны на одну величину (доля высоты) и светится
            const float grow = rc.h * t.buttonPressGrow * press * 0.5f;
            g.r = RectF{rc.x - grow, rc.y - grow, rc.w + 2 * grow, rc.h + 2 * grow};
            g.radius = radius + grow;
            glow += t.buttonPressGlow * std::min(1.0f, press);
        }
        g.alpha = alpha;
        g.glow = glow;
        g.tint = tint;
        out.push_back(g);
    };
    auto capsule = [&](const RectF& rc, float alpha, float glow, Color tint = Color{0, 0, 0, 0}, float press = 0) {
        item(rc, std::min(rc.w, rc.h) * 0.5f, alpha, glow, tint, press);
    };
    if (l.view == View::Expanded) {
        const Page page = (Page)l.sub;
        // «Очистить» — стекло только под курсором (и пока нажата); подложки плиток и строк — плоские (drawShelfPage,
        // drawNoticesPage): стекло — у того, что нажимают, а не у выбранного содержимого
        {
            const RectF c = clearRect(r, page);
            const float press = pressOf(Hit::Clear, 0);
            const float hv = std::max(clamp01((float)clearHot_.value()), press > 0.01f ? 1.0f : 0.0f);
            if (c.w > 0 && hv > 0.01f) capsule(c, a * hv, 0.0f, Color{0, 0, 0, 0}, press);
        }
        // Таймер — без стекла: кнопки iOS 27 — плоские тонированные круги и капсула (drawTimerPage)
    } else if (l.view == View::Banner) {
        if (const Banner* b = bannerById(l.sub)) {
            const auto buttons = bannerButtons(r, *b);
            for (size_t i = 0; i < buttons.size(); ++i)
                capsule(buttons[i], stage(q, 2 + (int)i), (float)hotGlow_[i].value(), Color{0, 0, 0, 0}, pressOf(Hit::Button, (int)i));
        }
    } else if (l.view == View::Capture && l.sub == 3) {
        liveGlass(r, q, out); // плашка «вживую» (IslandLive.cpp)
    } else if (l.view == View::Capture) {
        // Запись — «стоп» (стекло красное, как кнопка записи)
        capsule(recordStopButton(r), a, (float)hotGlow_[0].value(), t.red, pressOf(Hit::Button, 0));
    } else if (l.view == View::Drop) {
        // Круглая стеклянная подложка значка полки (раньше — стекло во всю карточку: «рамка в рамке», выглядело дёшево) —
        // на месте и размером со значок остальных баннеров (bannerLead), как в drawDrop [05.11: кнопка 32 в торце баннера 72
        // висела мелкой точкой, подписи стояли левее, чем у соседних баннеров]
        const RectF g = bannerLead(r);
        item(g, g.w * 0.5f, a * 0.7f, 0.0f);
    }
    if (l.view == View::Banner) {
        // Баннер «Полка» — тот же значок на стекле, что у «Положить на полку» (одно сообщение — одна раскладка)
        if (const Banner* b = bannerById(l.sub); b && b->kind == BannerKind::Shelf) {
            const RectF g = bannerLead(r);
            item(g, g.w * 0.5f, a * 0.7f, 0.0f);
        }
    }
}

void Island::collectGlass(std::vector<GlassItem>& out) {
    // «Таблетка» переключателя страниц — стекло (как выбранный режим панели снимка), с прозрачностью шапки и без масштаба слоя:
    // шапка не уходит при смене страниц
    {
        const auto& t = env_.cfg->theme().island;
        const float hs = clamp01((float)headerShow_.value()) * clamp01((float)tabN_.value() - 1.0f);
        if (hs > 0.01f) {
            const RectF s = shapeRect();
            const RectF tr = tabTrack(s, (float)tabN_.value());
            const float in = px(t.tabThumbInset), seg = px(t.tabSegment);
            GlassItem g;
            g.r = RectF{tr.x + in + (float)tabX_.value() * seg, tr.y + in, seg, tr.h - 2 * in};
            g.radius = g.r.h * 0.5f;
            g.alpha = hs;
            out.push_back(g);
        }
    }
    for (const Layer& l : layers_) {
        const float q = clamp01((float)l.presence.value());
        if (q <= 0.01f) continue;
        const RectF r = designRect(l);
        std::vector<GlassItem> items;
        glassForLayer(l, r, q, items);
        // Тот же масштаб, что у содержимого слоя: от верха посередине
        const float k = reducedMotion() ? 1.0f : env_.cfg->theme().island.scaleFrom + (1 - env_.cfg->theme().island.scaleFrom) * q;
        for (GlassItem& g : items) {
            g.r = RectF{r.cx() + (g.r.x - r.cx()) * k, g.r.y * k, g.r.w * k, g.r.h * k};
            g.radius *= k;
            // Прозрачность — уже по каскаду (stage от q в glassForLayer): второй раз на q не множить, иначе стеклянный круг
            // проявлялся позже своего значка и уходил раньше него [аудит согласованности 05.11]
            out.push_back(g);
        }
    }
}

void Island::drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float) {
    const auto& t = env_.cfg->theme().island;
    const RectF s = shapeRect();
    if (s.h < 0.5f) return;
    // Силуэт: тень и кромка — у раскрытого (одна на все виды: набирается за первые shadowRamp pt роста); плечи — у края экрана
    const float compactH = activeH(); // капсула с делом — ещё без тени
    const float gap = topGap();
    float open = clamp01((s.h - compactH) / std::max(1.0f, px(t.shadowRamp)));
    // [M v2 кадры 185–197] у отдельной капсулы тень появляется уже при наведении (у выреза у края — нет: он часть экрана)
    if (gap > 0 && (view_ == View::Idle || view_ == View::Compact || view_ == View::Hud)) open = std::max(open, clamp01((float)hover_.value()));
    IslandShape::Params p;
    p.screenTop = margin();
    p.shapeTop = shapeTop(s.h);
    p.centerX = margin() + s.cx();
    p.width = s.w;
    p.height = s.h;
    p.radius = std::min((float)radius_.value(), s.h);
    p.exponent = env_.cfg->theme().cornerExponent;
    p.shoulder = px(t.shoulder);
    auto disk=[&](unsigned side,float& x,float& y,float& radius) {
        const auto b=satellite(side);
        if (b.w<=.6f) return;
        x=margin()+b.cx();y=margin()+gap+b.cy();radius=b.w*.5f;
        p.goo=px(t.goo);
    };
    disk(0,p.bubbleX,p.bubbleY,p.bubbleR);
    disk(1,p.otherX,p.otherY,p.otherR);
    disk(2,p.outerX,p.outerY,p.outerR);
    p.shadowOpacity = t.shadowOpacity * open;
    p.shadowSigma = px(t.shadowSigma);
    p.shadowOffsetY = px(t.shadowOffsetY);
    p.rimOpacity = t.rimOpacity;
    p.rimWidth = std::max(1.0f, px(t.rimWidth));
    shape_.draw(rtv, w, h, p);

    // Кнопки, капсулы, выбранное — тёмное стекло над чёрным (сквозь него — чёрный вырез)
    std::vector<GlassItem> items;
    collectGlass(items);
    if (!blackSrv_) return;
    const BackdropView black{blackSrv_.Get(), 4, 4, 0, 0};
    const GlassStyle& style = env_.cfg->islandGlass();
    auto item = [&](const GlassItem& g) {
        if (g.alpha <= 0.01f || g.r.w < 2) return;
        const RectF r{g.r.x, g.r.y + gap, g.r.w, g.r.h}; // раскладка — без зазора (topGap), стекло — на экране
        // Свечение под курсором — мягкое: на 0.8 кнопка белела, и значок на ней терялся
        GlassGlow glow{r.cx(), r.cy(), std::max(r.w, r.h) * 0.7f, g.glow * t.buttonGlow};
        GlassStyle st = style;
        if (g.tint.a > 0) st.tint = Color{g.tint.r, g.tint.g, g.tint.b, 0.55f}; // оранжевая кнопка таймера, как у Apple
        glassShape(rtv, w, h, black, st, r, g.radius, g.alpha, 1.0f, g.glow > 0.01f ? &glow : nullptr);
    };
    // Окошки плашки «вживую» (вместе со своей кнопкой — одно стекло) — под стеклом кнопок плашки: плашка в один ряд, окошки
    // висят под ней и заходят на её край
    const bool live = capture_.on && capture_.live && view_ == View::Capture && !layers_.empty();
    if (live) drawLivePopGlass(rtv, w, h, bg, gap, p);
    // Стекло кнопок — только внутри нынешней формы, как и содержимое (drawContent): кнопки уже на своих местах, а остров ещё
    // растёт [видео пользователя 05.11: плашка снимка раскрывалась, стеклянные кружки — за её краем]
    shapeClip_ = islandClip();
    for (const GlassItem& g : items) item(g);
    shapeClip_ = {};
}

GlassPopup::ShapeClip Island::islandClip() const {
    // Та же форма, что обрезает содержимое (drawContent): отдельная капсула — со своим верхом (shapeTop), вырез у края экрана
    // уходит за верх; угол — «непрерывный», у капсулы торцы — полукруги
    const RectF s = shapeRect();
    const float gap = topGap();
    const float radius = std::min({(float)radius_.value(), s.h * 0.5f, s.w * 0.5f});
    const float ex = env_.cfg->theme().cornerExponent;
    ShapeClip c;
    c.mode = 1;
    c.r = gap > 0 ? RectF{s.x, shapeTop(s.h), s.w, s.h} : RectF{s.x, -radius, s.w, s.h + radius};
    c.radius = radius;
    c.exponent = gap > 0 ? 2.0f + (ex - 2.0f) * clamp01((std::min(s.w, s.h) * 0.5f - radius) / 4.0f) : ex;
    return c;
}

// ───────────────────────── содержимое ─────────────────────────

void Island::drawContent(ID2D1DeviceContext* d2d, float) {
    const auto& t = env_.cfg->theme().island;
    const RectF s = shapeRect();
    // «Остров 2.0»: раскладка — от верха экрана, рисуется — ниже на зазор (topGap) одним переносом
    D2D1_MATRIX_3X2_F outer;
    d2d->GetTransform(&outer);
    const float gap = topGap();
    d2d->SetTransform(D2D1::Matrix3x2F::Translation(0, gap) * outer);
    if (s.h < 0.5f || (layers_.empty() && headerShow_.value() < 0.004)) {
        d2d->SetTransform(outer);
        return;
    }
    if (!blur_) d2d->CreateEffect(CLSID_D2D1GaussianBlur, &blur_);
    if (blur_) blur_->SetValue(D2D1_GAUSSIANBLUR_PROP_BORDER_MODE, D2D1_BORDER_MODE_SOFT);
    // Всё содержимое — внутри нынешней формы (с «непрерывными» углами): отдельная форма скруглена со всех сторон и со своим
    // верхом (shapeTop, здесь — без зазора), вырез — только снизу и уходит за верх экрана
    const float radius = std::min({(float)radius_.value(), s.h * 0.5f, s.w * 0.5f});
    const float y0 = gap > 0 ? shapeTop(s.h) - gap : -radius;
    // Показатель угла — как в island.hlsl: у капсулы торцы — полукруги, плавно к «непрерывным» углам
    const float ex = env_.cfg->theme().cornerExponent;
    const float n = gap > 0 ? 2.0f + (ex - 2.0f) * clamp01((std::min(s.w, s.h) * 0.5f - radius) / 4.0f) : ex;
    ComPtr<ID2D1PathGeometry> clip = makeContinuousRect(env_.dev->d2dFactory.Get(), D2D1::RectF(s.x, y0, s.right(), gap > 0 ? y0 + s.h : s.h), radius, n,
                                                        gap > 0 ? 15 : 4 | 8);
    // Слой рисуется внутри формы; пока проявляется — через список команд и размытие
    auto paint = [&](float blurPx, const D2D1_MATRIX_3X2_F& local, const std::function<void()>& draw) {
        D2D1_MATRIX_3X2_F base;
        d2d->GetTransform(&base);
        if (blurPx > 0.3f && blur_) {
            ComPtr<ID2D1CommandList> list;
            ComPtr<ID2D1Image> old;
            if (SUCCEEDED(d2d->CreateCommandList(&list))) {
                d2d->GetTarget(&old);
                d2d->SetTarget(list.Get());
                d2d->SetTransform(local);
                draw();
                d2d->SetTarget(old.Get());
                list->Close();
                d2d->SetTransform(base);
                d2d->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), clip.Get()), nullptr);
                blur_->SetInput(0, list.Get());
                blur_->SetValue(D2D1_GAUSSIANBLUR_PROP_STANDARD_DEVIATION, blurPx);
                d2d->SetTransform(D2D1::Matrix3x2F::Identity());
                d2d->DrawImage(blur_.Get());
                d2d->SetTransform(base);
                d2d->PopLayer();
                blur_->SetInput(0, nullptr);
                return;
            }
        }
        d2d->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), clip.Get()), nullptr);
        d2d->SetTransform(local);
        draw();
        d2d->SetTransform(base);
        d2d->PopLayer();
    };
    const bool reduced = reducedMotion();
    // Обложка сквозь смену капсулы с музыкой и плеера: пока форма едет или новый вид ещё проявляется — её рисует остров
    heroArt_ = heroNotes_ = false;
    {
        bool settled = w_.resting() && h_.resting();
        for (const Layer& l : layers_)
            if (!l.leaving && l.view == view_ && l.sub == sub_ && l.presence.value() < 0.98) settled = false;
        for (const Layer& l : layers_)
            if (l.leaving && l.presence.value() > 0.02) settled = false;
        if (heroPair_ && !reduced && heroMedia(view_, sub_)) {
            if (settled) heroPair_ = false;
            else heroArt_ = true;
        }
        // Баннер уведомления → список: пока едут края, содержимое баннера едет в свою строку (как обложка у плеера)
        if (heroNotice_ && !reduced && moveNotices() && view_ == View::Expanded && page_ == Page::Notices && heroRow_ < (int)history_.size() &&
            history_[heroRow_].n.id == heroNote_.id) {
            if (settled) heroNotice_ = false;
            else heroNotes_ = true;
        } else {
            heroNotice_ = false;
        }
    }
    for (Layer& l : layers_) {
        const float q = clamp01((float)l.presence.value());
        if (q <= 0.004f) continue;
        // Слой появляется из размытия и масштаба scaleFrom (от верха посередине)
        D2D1_MATRIX_3X2_F base;
        d2d->GetTransform(&base);
        const RectF r = designRect(l);
        const float k = reduced ? 1.0f : t.scaleFrom + (1 - t.scaleFrom) * q;
        // Баннер под курсором — больше весь (как форма, от середины); уходящий — каким был, когда раскрылся
        const float hk = l.view != View::Banner ? 1.0f : !l.leaving && view_ == View::Banner ? bannerScale() : l.leaving ? heroScale_ : 1.0f;
        // Нажали на остров — содержимое сжимается вместе с формой (её squeeze — от середины по ширине, от верха по высоте)
        // [аудит 05.11: форма сжималась, а содержимое — нет, поля у края на миг худели]
        const float sq = l.leaving ? 1.0f : 1.0f - (1.0f - t.squeeze) * clamp01((float)press_.value());
        // Размытие — σ: половина «размытия» theme.blur (как у остальных окон)
        paint(reduced ? 0 : px(t.blur) * (1 - q) * 0.5f,
              D2D1::Matrix3x2F::Scale(hk, hk, D2D1::Point2F(r.cx(), r.h * 0.5f)) * D2D1::Matrix3x2F::Scale(k, k, D2D1::Point2F(r.cx(), 0)) *
                  D2D1::Matrix3x2F::Scale(sq, sq, D2D1::Point2F(r.cx(), 0)) * base,
              [&] { drawLayer(d2d, l); });
    }
    if (heroArt_) {
        D2D1_MATRIX_3X2_F base;
        d2d->GetTransform(&base);
        drawHeroArt(d2d, [&](float blurPx, const std::function<void()>& fn) { paint(blurPx, base, fn); });
    }
    if (heroNotes_) {
        D2D1_MATRIX_3X2_F base;
        d2d->GetTransform(&base);
        drawHeroNotice(d2d, [&](float blurPx, const std::function<void()>& fn) { paint(blurPx, base, fn); });
    }
    drawLivePop(d2d); // окошко цвета и толщины — поверх острова, вне его формы
    // Шапка раскрытого — поверх страниц, без масштаба (приколота к углу формы); проявляется из размытия вместе с первой страницей
    if (const float hs = clamp01((float)headerShow_.value()); hs > 0.004f) {
        D2D1_MATRIX_3X2_F base;
        d2d->GetTransform(&base);
        paint(reduced ? 0 : px(t.blur) * (1 - hs) * 0.5f, base, [&] { drawHeader(d2d, hs); });
    }
    if (view_==View::Compact)
        for (unsigned side=0;side<3;++side) if (satellite(side).w>4) drawBubble(d2d,side);
    d2d->SetTransform(outer);
}

Island::HeroGeom Island::heroGeom(View v, int sub, const RectF& s) const {
    // Как в drawCompact и drawMediaPage: капсула — обложка у торца, волна у другого; баннер новой песни и плеер — обложка в
    // углу на поле, волна у правого поля на её высоте
    const auto& t = env_.cfg->theme().island;
    HeroGeom g;
    if (v == View::Compact) {
        const float ac = px(t.artCompact);
        g.art = pausedArt(RectF{s.x + px(t.artCompactInset), activeH() * 0.5f - ac * 0.5f, ac, ac}, true);
        g.radius = px(t.artCompactRadius);
        g.dim = pausedDim(true);
        g.waveRight = s.right() - px(t.waveCompactX);
        g.waveRight -= privacySpace();
        g.waveCy = activeH() * 0.5f;
        g.waveH = px(t.waveCompactHeight), g.waveBar = px(t.waveCompactBar), g.waveGap = px(t.waveCompactGap);
        return g;
    }
    const bool peek = v == View::Banner;
    const float m = px(t.margin);
    if (peek) {
        g.art = bannerLead(s);
        g.radius = px(t.peekArtRadius);
        g.waveRight = s.right() - m;
        g.waveCy = g.art.cy();
    } else {
        const MediaGeom mg = mediaGeom(s);
        g.art = pausedArt(mg.art, false);
        g.radius = px(t.artRadius);
        g.dim = pausedDim(false);
        g.waveRight = mg.waveRight;
        g.waveCy = mg.waveCy;
    }
    g.waveH = px(t.waveHeight), g.waveBar = px(t.waveBar), g.waveGap = px(t.waveGap);
    return g;
}

float Island::heroProgress() const {
    // По доле пути высоты формы (та же пружина, что у формы: содержимое едет вместе с краями); куда — цель формы
    // (сворачивание, ждущее уходящее содержимое, — его цель ещё в pendingShape_)
    const RectF s = shapeRect();
    const Shape to = pendingWait_ >= 0 ? pendingShape_ : Shape{(float)w_.target(), (float)h_.target(), (float)radius_.target()};
    const float h0 = heroFromShape_.h, h1 = to.h, w0 = heroFromShape_.w, w1 = to.w;
    return std::abs(h1 - h0) > 1 ? clamp01((s.h - h0) / (h1 - h0)) : std::abs(w1 - w0) > 1 ? clamp01((s.w - w0) / (w1 - w0)) : 1.0f;
}

void Island::drawHeroNotice(ID2D1DeviceContext* d2d, const std::function<void(float blurPx, const std::function<void()>&)>& paint) {
    // Как в drawBanner и drawNoticesPage: баннер — значок на поле, посередине высоты баннера, имя 14 и текст 13; строка — значок
    // rowIcon на поле, имя 13 и текст 12. Между ними — по доле пути формы, размер шрифта — масштабом (кэш текста — по кеглю)
    const auto& t = env_.cfg->theme().island;
    const RectF s = shapeRect();
    const float p = heroProgress(), m = px(t.margin);
    const Notice& n = heroNote_;
    // Баннер мог быть увеличен под курсором (heroScale_, от середины) — перелёт начинается с того, что было на экране
    const float k0 = heroScale_, bcy = std::round(px(t.bannerHeight)) * 0.5f, bis = px(t.iconBanner) * k0;
    const RectF rr = rowRect(RectF{s.x, 0, s.w, s.h}, heroRow_);
    const float ris = px(t.rowIcon);
    const RectF ir{s.x + lerp(m * k0, m, p), lerp(bcy - bis * 0.5f, rr.cy() - ris * 0.5f, p), lerp(bis, ris, p), lerp(bis, ris, p)};
    const float cy = lerp(bcy, rr.cy(), p);
    const float tx = ir.right() + lerp(px(12) * k0, px(12), p);
    const float right = lerp(s.right() - m * k0, rr.right() - px(8), p);
    const float ks = lerp(k0, 13.0f / 14.0f, p), kb = lerp(k0, 12.0f / 13.0f, p);
    const std::wstring title = !t.notifyPreview || n.title.empty() ? n.app : n.title;
    const std::wstring body = t.notifyPreview && !n.body.empty() ? noticeOneLine(n.body) : t.notifyPreview ? n.app : lang::tr(L"Новое уведомление");
    const float titleY = cy - lerp(px(18) * k0, px(17), p), bodyY = cy + lerp(px(1) * k0, px(1), p);
    paint(px(env_.cfg->theme().island.heroNoticeBlur) * std::sin(3.14159265f * p), [&] {
        ID2D1Bitmap1* app = appIcon(n);
        const float fill = lerp(1.18f, 1.15f, p);
        if (!drawPhoto(d2d, n, app, ir, fill, 1.0f)) {
            if (app) {
                const float fs = ir.w * fill;
                d2d->DrawBitmap(app, D2D1::RectF(ir.cx() - fs * 0.5f, ir.cy() - fs * 0.5f, ir.cx() + fs * 0.5f, ir.cy() + fs * 0.5f), 1.0f,
                                D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
            } else {
                icon(d2d, IslandIcon::Bell, ir.cx(), ir.cy(), ir.w * 0.5f, white(0.7f));
            }
        }
        D2D1_MATRIX_3X2_F base;
        d2d->GetTransform(&base);
        const float timeW = px(48), tw = right - timeW - px(4) - tx, bw = right - tx;
        d2d->SetTransform(D2D1::Matrix3x2F::Scale(ks, ks, D2D1::Point2F(tx, titleY)) * base);
        text(d2d, title, tx, titleY, tw / ks, t.bannerTitle, DWRITE_FONT_WEIGHT_SEMI_BOLD, white(1));
        d2d->SetTransform(D2D1::Matrix3x2F::Scale(kb, kb, D2D1::Point2F(tx, bodyY)) * base);
        text(d2d, body, tx, bodyY, bw / kb, t.bannerBody, DWRITE_FONT_WEIGHT_REGULAR, white(t.secondary), true);
        d2d->SetTransform(base);
        text(d2d, agoText(n.time), right - timeW, cy - px(17), timeW, t.captionSize, DWRITE_FONT_WEIGHT_REGULAR, white(t.tertiary), false, TextAlign::Trailing);
    });
}

void Island::drawHeroArt(ID2D1DeviceContext* d2d, const std::function<void(float blurPx, const std::function<void()>&)>& paint) {
    // Где обложка у прежнего вида и где у нового — от нынешней формы; между ними — по доле пути высоты формы (та же пружина,
    // что у формы: обложка едет вместе с краями). Посередине пути — чуть размыта, как у Apple
    const RectF s = shapeRect();
    const float p = heroProgress();
    const HeroGeom a = heroGeom(heroFrom_, heroFromSub_, s), b = heroGeom(view_, sub_, s);
    const RectF ar{lerp(a.art.x, b.art.x, p), lerp(a.art.y, b.art.y, p), lerp(a.art.w, b.art.w, p), lerp(a.art.h, b.art.h, p)};
    const float radius = lerp(a.radius, b.radius, p), dim = lerp(a.dim, b.dim, p);
    const float fade = clamp01((float)artFade_.value());
    paint(px(env_.cfg->theme().island.heroArtBlur) * std::sin(3.14159265f * p), [&] {
        if (fade < 0.995f && artOld_) art(d2d, artOld_.Get(), ar, radius, dim);
        art(d2d, art_.Get(), ar, radius, dim * (art_ ? fade : 1.0f));
        wave(d2d, lerp(a.waveRight, b.waveRight, p), lerp(a.waveCy, b.waveCy, p), lerp(a.waveH, b.waveH, p), lerp(a.waveBar, b.waveBar, p),
             lerp(a.waveGap, b.waveGap, p), 1.0f);
    });
}

float Island::privacySpace() const {
    const auto& t = env_.cfg->theme().island;
    if (!t.privacy || (!privacy_.mic && !privacy_.camera)) return 0;
    const float d = px(std::clamp(t.dot, 5.f, 7.f));
    return d + px(8) + (privacy_.mic && privacy_.camera ? d + px(3) : 0);
}

void Island::drawPrivacy(ID2D1DeviceContext* d2d, float right, float cy, float alpha) {
    if (!privacySpace()) return;
    const auto& t = env_.cfg->theme().island;
    const float r = px(std::clamp(t.dot, 5.f, 7.f)) * 0.5f;
    const auto saved = brush_->GetColor();
    auto dot = [&](Color color) {
        brush_->SetColor(withAlpha(color, alpha));
        d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(right - r, cy), r, r), brush_.Get());
        right -= r * 2 + px(3);
    };
    if (privacy_.camera) dot(t.green);
    if (privacy_.mic) dot(t.orange);
    brush_->SetColor(saved);
}

void Island::drawLayer(ID2D1DeviceContext* d2d, Layer& l) {
    const float q = clamp01((float)l.presence.value());
    const RectF s = shapeRect();
    switch (l.view) {
    case View::Compact: drawCompact(d2d, s, q, Act(l.sub)); break;
    case View::Hud: drawHudView(d2d, s, q, l.sub); break;
    case View::Banner: drawBanner(d2d, designRect(l), q, l.sub); break;
    case View::Expanded: drawExpanded(d2d, designRect(l), q, (Page)l.sub); break;
    case View::Drop: drawDrop(d2d, designRect(l), q); break;
    case View::Capture: drawCapture(d2d, designRect(l), q, l.sub); break;
    case View::Idle: {
        const auto& t = env_.cfg->theme().island;
        drawPrivacy(d2d, s.right() - px(t.waveCompactX), std::round(px(t.compactHeight)) * 0.5f, stage(q, 1));
        break;
    }
    default: break;
    }
}

void Island::drawLayerContent(ID2D1DeviceContext*, const Layer&, const RectF&, float) {}

void Island::drawCompact(ID2D1DeviceContext* d2d, const RectF& s, float q, Act a) {
    const auto& t = env_.cfg->theme().island;
    const float cy = activeH() * 0.5f;
    const float lead = s.x + px(t.artCompactX) + px(t.artCompact) * 0.5f;
    float right = s.right() - px(t.waveCompactX);
    const float a0 = stage(q, 0), a1 = stage(q, 1);
    drawPrivacy(d2d, right, cy, a1);
    right -= privacySpace();
    switch (a) {
    case Act::Media: {
        // [M v2 кадры 140–190] обложка — скруглённый квадрат с отступом от торца (не «в центре полукруга», как значки): угол
        // ≈ 0.25 стороны, как у обложек Apple, — картинка видна до углов; по диагонали до края капсулы ≈ 3 px
        // [M iOS 27, IMG_3028] на паузе обложка в капсуле темнее и меньше
        const float ac = px(t.artCompact), dim = pausedDim(true);
        const RectF ar = pausedArt(RectF{s.x + px(t.artCompactInset), cy - ac * 0.5f, ac, ac}, true);
        const float fade = clamp01((float)artFade_.value());
        if (!heroArt_) { // сквозь смену вида обложку рисует остров (drawHeroArt)
            if (fade < 0.995f && artOld_) art(d2d, artOld_.Get(), ar, px(t.artCompactRadius), a0 * dim);
            art(d2d, art_.Get(), ar, px(t.artCompactRadius), a0 * dim * (art_ ? fade : 1.0f));
        }
        if (!heroArt_) wave(d2d, right, cy, px(t.waveCompactHeight), px(t.waveCompactBar), px(t.waveCompactGap), a1);
        break;
    }
    case Act::Timer: {
        // [M iOS 27, IMG_3027] слева — значок таймера оранжевым; на паузе — «пауза» в тусклом кольце. Справа — сколько осталось
        // (у Apple в этой записи правая часть пустая — рядом был индикатор записи экрана; без часов на Mac пришлось бы раскрывать)
        const double rem = timerRemaining();
        const bool paused = timerPaused_ >= 0;
        // Пауза ↔ идёт — сменой символа (compactTimerGlyph_), как «пауза ↔ играть» в плеере
        float gs = 1, ga = 1;
        glyphSwapNow(compactTimerGlyph_, gs, ga);
        if (compactTimerGlyph_.shown == 1) {
            // Кольцо и значки слева в капсуле — одного размера (hudIcon): при смене вида значок не «прыгает»
            const float rr = px(t.hudIcon) * 0.5f * gs;
            brush_->SetColor(withAlpha(t.timerOrange, 0.38f * a0 * ga));
            d2d->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(lead, cy), rr, rr), brush_.Get(), px(2.2f));
            icon(d2d, IslandIcon::Pause, lead, cy, px(10) * gs, withAlpha(t.timerOrange, a0 * ga));
        } else {
            icon(d2d, IslandIcon::Timer, lead, cy, px(t.hudIcon) * gs, withAlpha(t.timerOrange, a0 * ga));
        }
        rollText(d2d, 3, countdownText(rem), right, cy + px(t.capsuleText) * 0.36f, t.capsuleText, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                 withAlpha(t.timerOrange, a1 * (paused ? t.secondary : 1.0f)));
        break;
    }
    case Act::Stopwatch:
        icon(d2d, IslandIcon::Stopwatch, lead, cy, px(t.hudIcon), withAlpha(t.timerOrange, a0));
        // Цифры катятся, как у таймера рядом
        rollText(d2d, 4, clockText(stopwatchElapsed()), right, cy + px(t.capsuleText) * 0.36f, t.capsuleText, DWRITE_FONT_WEIGHT_SEMI_BOLD,
                 white(a1 * (stopwatchRunning_ ? 1.0f : t.secondary)));
        break;
    case Act::Download: {
        const auto stats=transferSummary();
        ring(d2d,lead,cy,px(t.hudIcon)*.5f,px(t.ring),stats.fraction(),withAlpha(t.blue,1),a0,!stats.known());
        icon(d2d,IslandIcon::Download,lead,cy,px(9),white(a0));
        const float available=right-lead-px(t.hudIcon*.5f+5);
        auto count=stats.count>1?std::to_wstring(stats.count)+L" · ":L"";
        auto label=stats.known()?std::to_wstring(int(std::floor(double(stats.bytes)*100./stats.total)))+L" %":
            (t.downloadSpeed && stats.rate>0?sizeText(uint64_t(std::min(stats.rate,1.0e18)))+lang::tr(L"/с"):sizeText(stats.bytes));
        if (textWidth(count+label,t.capsuleText,DWRITE_FONT_WEIGHT_SEMI_BOLD)>available) count.clear();
        text(d2d,count+label,right-available,cy-px(t.capsuleText)*.62f,available,t.capsuleText,DWRITE_FONT_WEIGHT_SEMI_BOLD,white(a1),true,
             TextAlign::Trailing,true);
        break;
    }
    default: break;
    }
}

void Island::drawBubble(ID2D1DeviceContext* d2d,unsigned side) {
    const auto& t=env_.cfg->theme().island;
    const auto acts=activities();
    const auto b=satellite(side);
    const float cx=b.cx(),cy=b.cy(),r=b.w*.5f;
    const float a=clamp01((b.w/std::max(1.f,activeH())-.28f)/.72f);
    if (a <= 0.01f) return;
    switch (acts[side+1]) {
    case Act::Media: {
        const float as = r * 1.25f;
        art(d2d, art_.Get(), RectF{cx - as * 0.5f, cy - as * 0.5f, as, as}, as * 0.5f, a);
        break;
    }
    case Act::Timer: icon(d2d, IslandIcon::Timer, cx, cy, r * 1.25f, withAlpha(t.timerOrange, a)); break;
    case Act::Stopwatch: icon(d2d, IslandIcon::Stopwatch, cx, cy, r * 1.0f, withAlpha(t.timerOrange, a)); break;
    case Act::Download: {
        const auto stats=transferSummary();
        ring(d2d,cx,cy,r*.62f,px(t.ring),stats.fraction(),withAlpha(t.blue,1),a,!stats.known());
        icon(d2d,IslandIcon::Download,cx,cy,r*.64f,white(a));break;
    }
    default: break;
    }
}

void Island::drawHudView(ID2D1DeviceContext* d2d, const RectF& s, float q, int kind) {
    const auto& t = env_.cfg->theme().island;
    const float cy = activeH() * 0.5f;
    const float lead = s.x + px(t.artCompactX) + px(t.artCompact) * 0.5f, right = s.right() - px(t.waveCompactX);
    const float a0 = stage(q, 0), a1 = stage(q, 1);
    // Подпись прижата к правому краю (как у острова iPhone: значок слева, подпись справа). Раскладывается по постоянной ширине
    // (самая широкая капсула минус значок и поля), а не по нынешней: капсула едет к новой ширине, а текст не перекладывается в
    // каждом кадре и не обрезается многоточием на ходу. [M видео 03.11: «русск…» 100 мс, потом скачок к «русский»]
    const float boxW = px(t.layoutWidth - t.artCompactX - t.artCompact - t.hudGap - t.waveCompactX);
    auto label = [&](const std::wstring& now, D2D1_COLOR_F c) {
        // Смена подписи на месте: прежняя тает и чуть сжимается, новая проявляется из 0.92, когда прежняя почти ушла
        const float oldA = clamp01((float)hudOld_.value());
        const float newA = clamp01((float)hudNew_.value()) * clamp01(1.0f - oldA / t.swapInAfter);
        auto one = [&](const std::wstring& str, float alpha, float k) {
            if (str.empty() || alpha <= 0.003f) return;
            const float w = std::min(boxW, std::ceil(textWidth(str, t.capsuleText, DWRITE_FONT_WEIGHT_SEMI_BOLD)));
            D2D1_MATRIX_3X2_F was;
            d2d->GetTransform(&was);
            d2d->SetTransform(D2D1::Matrix3x2F::Scale(k, k, D2D1::Point2F(right - w * 0.5f, cy)) * was);
            D2D1_COLOR_F cc = c;
            cc.a *= alpha;
            text(d2d, str, right - boxW, cy - px(t.capsuleText) * 0.62f, boxW, t.capsuleText, DWRITE_FONT_WEIGHT_SEMI_BOLD, cc, true, TextAlign::Trailing);
            d2d->SetTransform(was);
        };
        one(hud_.prevText, oldA, t.swapOutScale + (1.0f - t.swapOutScale) * oldA);
        one(now, newA, t.swapInScale + (1.0f - t.swapInScale) * newA);
    };
    switch ((Hud)kind) {
    case Hud::Volume:
    case Hud::Brightness: {
        // Как у iPhone: слева символ, справа полоска; уровень едет пружиной (клавишу держат — полоска бежит)
        const bool vol = (Hud)kind == Hud::Volume;
        const float lv = clamp01((float)hudLevel_.value());
        // «Без звука» ↔ динамик — сменой символа (muteGlyph_)
        float gs = 1, ga = 1;
        glyphSwapNow(muteGlyph_, gs, ga);
        const bool mutedShown = vol && muteGlyph_.shown == 1;
        icon(d2d, vol ? (mutedShown ? IslandIcon::SpeakerMute : IslandIcon::Speaker) : IslandIcon::Sun, lead + px(2), cy, px(t.hudIcon) * gs, white(a0 * ga),
             mutedShown ? 0 : lv);
        const float bw = px(t.hudBar), bh = px(t.hudBarHeight);
        const D2D1_RECT_F track = D2D1::RectF(right - bw, cy - bh * 0.5f, right, cy + bh * 0.5f);
        brush_->SetColor(white(0.22f * a1));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(track, bh * 0.5f, bh * 0.5f), brush_.Get());
        if (lv > 0.002f) {
            brush_->SetColor(white(a1));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(track.left, track.top, track.left + std::max(bh, bw * lv), track.bottom), bh * 0.5f, bh * 0.5f),
                                      brush_.Get());
        }
        break;
    }
    case Hud::Layout:
        icon(d2d, IslandIcon::Globe, lead, cy, px(t.hudIcon), white(a0));
        label(hud_.text, white(a1));
        break;
    case Hud::Info: {
        // Значок сообщения («Распознаю текст…» → «Скопировано») — сменой символа (infoGlyph_), подпись — своей сменой
        float gs = 1, ga = 1;
        glyphSwapNow(infoGlyph_, gs, ga);
        icon(d2d, (IslandIcon)infoGlyph_.shown, lead, cy, px(t.hudIcon) * gs, white(a0 * ga));
        label(hud_.text, white(a1));
        break;
    }
    case Hud::CapsLock: {
        // Вкл ↔ выкл — сменой символа (capsGlyph_): зелёный ↔ белый тусклый
        float gs = 1, ga = 1;
        glyphSwapNow(capsGlyph_, gs, ga);
        const bool on = capsGlyph_.shown == 1;
        icon(d2d, IslandIcon::CapsLock, lead, cy, px(t.hudIcon) * gs, on ? withAlpha(t.green, a0 * ga) : white(t.secondary * a0 * ga));
        label(L"Caps Lock", white((hud_.level > 0.5f ? 1.0f : t.secondary) * a1));
        break;
    }
    }
}

void Island::drawMediaPage(ID2D1DeviceContext* d2d, const RectF& r, float q, bool peek) {
    // [M iOS 27, IMG_3028] Now Playing: обложка в углу, название (полужирное) и исполнитель (серый) по базовым линиям, волна
    // цветами обложки справа; ниже — время и полоса (пройденное — светло-серое); ещё ниже — три символа, под нажатым — серый
    // круг. Нажатие на обложку или название — открыть плеер. Баннер новой песни (peek) — обложка поменьше на поле карточки
    const auto& t = env_.cfg->theme().island;
    const float m = px(t.margin);
    MediaGeom g = mediaGeom(r);
    const int n = std::clamp((int)t.waveBars, 1, kMaxBars);
    const float waveW = n * px(t.waveBar) + (n - 1) * px(t.waveGap);
    if (peek) {
        g.art = bannerLead(r);
        g.waveRight = r.right() - m;
        g.waveCy = g.art.cy();
        g.textX = g.art.right() + px(t.textGap);
        g.textW = g.waveRight - waveW - px(t.textGap) - g.textX;
        g.titleBase = g.art.cy() - px(3);
        g.artistBase = g.art.cy() + px(13);
    }
    // Новая песня — баннер, как остальные (bannerTitle / bannerSubtitle); плеер — свои размеры (по кадрам iPhone)
    const float titleSize = peek ? t.bannerTitle : t.mediaTitle, artistSize = peek ? t.bannerSubtitle : t.mediaArtist;
    const float a0 = stage(q, 0), a1 = stage(q, 1), a2 = stage(q, 2), a3 = stage(q, 3);
    const float fade = clamp01((float)artFade_.value());
    const float ar_r = peek ? px(t.peekArtRadius) : px(t.artRadius);
    // [M iOS 27, IMG_3028] на паузе обложка плеера меньше и темнее (баннер новой песни — какая есть)
    const float dim = peek ? 1.0f : pausedDim(false);
    // Нажатая обложка (открыть плеер) — чуть сжимается
    const RectF artRest = peek ? g.art : pausedArt(g.art, false);
    const float ak = 1.0f - t.pressShrinkWide * pressOf(Hit::Art, 0);
    const RectF artNow{artRest.cx() - artRest.w * ak * 0.5f, artRest.cy() - artRest.h * ak * 0.5f, artRest.w * ak, artRest.h * ak};
    if (!heroArt_ && !peek && flipping_) { // [M IMG_3036] новая песня — обложка переворачивается
        drawArtFlip(d2d, artNow, ar_r, a0 * dim);
    } else if (!heroArt_) { // сквозь смену вида обложку рисует остров (drawHeroArt)
        if (fade < 0.995f && artOld_) art(d2d, artOld_.Get(), artNow, ar_r, a0 * dim);
        art(d2d, art_.Get(), artNow, ar_r, a0 * dim * (art_ ? fade : 1.0f));
    }
    if (media_.has) {
        if (!peek) marqueeLive_ = false, marqueeWait_ = 0; // text() поднимет, если название не влезло и побежало
        // Новая песня на виду: прежние подписи тают и чуть уходят вверх, новые проявляются снизу [≈ смена трека в «Музыке»]
        // Прежняя уходит почти целиком до того, как проявится новая (вместе — пара кадров на самой малой яркости); тот же
        // исполнитель — его строка не мигает
        // Баннер новой песни — той же сменой, что плеер (trackSwap ведёт её и для баннера на виду)
        const float sw = clamp01((float)titleSwap_.value());
        const bool swapping = sw < 0.999f && !prevTitle_.empty(), sameArtist = prevArtist_ == media_.artist;
        if (swapping) {
            const float oa = a1 * clamp01(1.0f - sw / t.titleSwapOut), dy = -px(t.titleSwapRise) * sw;
            textAt(d2d, prevTitle_, g.textX, g.titleBase + dy, g.textW, titleSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, white(oa));
            if (!sameArtist) textAt(d2d, prevArtist_, g.textX, g.artistBase + dy, g.textW, artistSize, DWRITE_FONT_WEIGHT_REGULAR, white(t.secondary * oa));
        }
        const float na = a1 * (swapping ? clamp01((sw - t.titleSwapIn) / (1.0f - t.titleSwapIn)) : 1.0f), ndy = swapping ? px(t.titleSwapRise) * (1 - sw) : 0.0f;
        // Подписи плеера въезжают слева на mediaTextSlide; у баннера новой песни — как у остальных баннеров, без сдвига.
        // Исполнитель — ступенью позже названия (как подписи всех двухстрочных видов)
        const float slide = peek ? 0.0f : px(t.mediaTextSlide);
        textAt(d2d, media_.title, g.textX - (1 - a1) * slide, g.titleBase + ndy, g.textW, titleSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, white(na),
               TextAlign::Leading, false, peek ? -1.0f : (float)marqueeTime_);
        const float an = a2 * (swapping ? clamp01((sw - t.titleSwapIn) / (1.0f - t.titleSwapIn)) : 1.0f);
        const float aa = swapping && sameArtist ? a2 : an, ady = swapping && sameArtist ? 0.0f : ndy;
        textAt(d2d, media_.artist, g.textX - (1 - a2) * slide, g.artistBase + ady, g.textW, artistSize, DWRITE_FONT_WEIGHT_REGULAR, white(t.secondary * aa));
    } else {
        textAt(d2d, lang::tr(L"Ничего не играет"), g.textX, g.art.cy() + px(titleSize) * 0.36f, g.textW, titleSize, DWRITE_FONT_WEIGHT_SEMI_BOLD,
               white(0.6f * a1));
    }
    if (!heroArt_) wave(d2d, g.waveRight, g.waveCy, px(t.waveHeight), px(t.waveBar), px(t.waveGap), a1);
    if (peek) return;
    // Полоса положения: пройденное — светло-серое, остаток — тёмный; под курсором полоса толще (как ползунки Tahoe); время —
    // моноширинными цифрами, полужирное серое
    const float py = g.progressY, x0 = g.trackX0, x1 = g.trackX1;
    const float tb = py + px(t.timeSize) * 0.36f;
    if (media_.duration > 0) {
        const double pos = seeking_ ? seekFraction_ * media_.duration : media_.positionNow();
        const float hh = lerp(px(t.progressHeight), px(t.progressHeightHover), clamp01((float)seekGrow_.value()));
        brush_->SetColor(white(0.17f * a2));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, py - hh * 0.5f, x1, py + hh * 0.5f), hh * 0.5f, hh * 0.5f), brush_.Get());
        const float f = clamp01((float)(pos / media_.duration));
        brush_->SetColor(white((seeking_ ? 0.9f : 0.58f) * a2));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, py - hh * 0.5f, x0 + std::max(hh, (x1 - x0) * f), py + hh * 0.5f), hh * 0.5f, hh * 0.5f),
                                  brush_.Get());
        textAt(d2d, clockText(pos), g.timeLeftX, tb, px(t.timeWidth) + px(6), t.timeSize, DWRITE_FONT_WEIGHT_SEMI_BOLD, white(t.secondary * a2), TextAlign::Leading, true);
        textAt(d2d, L"-" + countdownText(media_.duration - std::floor(pos)), g.timeRightX - px(t.timeWidth) - px(6), tb, px(t.timeWidth) + px(6), t.timeSize,
               DWRITE_FONT_WEIGHT_SEMI_BOLD, white(t.secondary * a2), TextAlign::Trailing, true);
    } else {
        // Плеер не сообщает длину (радио, видео в браузере) — полосы нет, только тонкая черта
        brush_->SetColor(white(0.12f * a2));
        const float hh = px(t.progressHeight);
        d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x0, py - hh * 0.5f, x1, py + hh * 0.5f), hh * 0.5f, hh * 0.5f), brush_.Get());
    }
    // Кнопки — символы без кругов; под курсором — тихий круг, нажатая — круг ярче и символ меньше (btnPress_: вниз быстро,
    // обратно с отскоком); серая — только если «нельзя» держится (ctlAlpha_, buttonOffDelay). «Пауза ↔ играть» [M IMG_3028]:
    // прежний символ сжимается и тускнеет, новый растёт с перелётом и разгорается (glyphNow); пока идёт смена, нажатие символ
    // не сжимает — смена начинается с нажатого размера
    const float cy = g.controlsY;
    for (int i = 0; i < 3; ++i) {
        const float bx = r.cx() + (i - 1) * px(t.controlSkipDX);
        const float hover = clamp01((float)hotGlow_[i].value()), press = pressOf(Hit::Button, i);
        const float on = clamp01(((float)ctlAlpha_[i].value() - t.disabledAlpha) / std::max(0.01f, 1 - t.disabledAlpha));
        const float k = 1.0f - (1.0f - t.pressScale) * press;
        const float circle = std::max(hover, press);
        if (circle > 0.01f && on > 0.01f) {
            brush_->SetColor(white((t.hoverCircle * hover + t.hoverFill * press) * on * a3));
            const float hr = px(t.controlHit) * (t.hoverCircleFrom + (1.0f - t.hoverCircleFrom) * circle);
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bx, cy), hr, hr), brush_.Get());
        }
        const float size = px(i == 1 ? t.controlPlaySize : t.controlSkipSize) * k;
        const D2D1_COLOR_F c = white((float)ctlAlpha_[i].value() * stage(q, 3 + i));
        if (i == 1) {
            float gs = 1, ga = 1;
            glyphNow(gs, ga);
            const bool held = pressed_.kind == Hit::Button && pressed_.index == 1;
            const bool swapping = glyphPhase_ == 1 || !glyphScale_.resting();
            const float s1 = px(t.controlPlaySize) * gs * (swapping && !held ? 1.0f : k);
            icon(d2d, shownPlaying_ ? IslandIcon::Pause : IslandIcon::Play, bx, cy, s1, withAlpha(Color{c.r, c.g, c.b, c.a}, ga));
        } else {
            drawSkip(d2d, i, bx, cy, size, c);
        }
    }
    // [M IMG_3028] справа от кнопок — вывод звука (у Apple — AirPlay): меню «Звук» с устройствами и громкостью
    if (onAudioOutput) {
        const RectF o = outputRect(r);
        const float hover = clamp01((float)hotGlow_[3].value()), press = pressOf(Hit::Button, 3);
        if (std::max(hover, press) > 0.01f) {
            brush_->SetColor(white((t.hoverCircle * hover + t.hoverFill * press) * a3));
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(o.cx(), o.cy()), o.w * 0.5f, o.w * 0.5f), brush_.Get());
        }
        icon(d2d, IslandIcon::AirPlay, o.cx(), o.cy(), px(t.controlSkipSize) * 0.8f * (1.0f - (1.0f - t.pressScale) * press), white(t.secondary * stage(q, 6)));
    }
}

RectF Island::pausedArt(const RectF& r, bool compact) const {
    // [M IMG_3028 по кадрам] обложка уменьшается от середины; пружина с перелётом — на «играть» чуть больше своего размера
    const auto& t = env_.cfg->theme().island;
    const float k = 1.0f - (1.0f - (compact ? t.artCompactPausedScale : t.artPausedScale)) * (float)artPause_.value();
    const float w = r.w * k, h = r.h * k;
    return RectF{r.cx() - w * 0.5f, r.cy() - h * 0.5f, w, h};
}

float Island::pausedDim(bool compact) const {
    const auto& t = env_.cfg->theme().island;
    return 1.0f - (1.0f - (compact ? t.artCompactPausedDim : t.artPausedDim)) * clamp01((float)pauseK_.value());
}

bool Island::glyphSwapTick(GlyphSwap& g, int want, bool visible, double dt) {
    const auto& mo = env_.cfg->motion().island;
    if (!visible || reducedMotion()) {
        // Не на виду (или без анимаций) — сразу нужный символ
        g.shown = want;
        g.phase = 0;
        g.scale.snap(1);
        g.alpha.snap(1);
        return false;
    }
    if (g.phase == 0 && want != g.shown) {
        glyphSwapNow(g, g.out0, g.outA0); // уходит с того размера и яркости, что на экране
        g.phase = 1;
        g.elapsed = 0;
    }
    bool anim = false;
    if (g.phase == 1) {
        g.elapsed+=dt;
        if (want == g.shown) {
            // Вернули, пока прежний уходил, — он и вырастает обратно
            g.phase = 0;
            g.scale.snap(std::max((double)mo.glyphFrom, std::min(g.scale.value(), (double)g.out0)));
            g.scale.setTarget(1, spring(mo.glyphIn));
            g.alpha.setTarget(1, spring(mo.glyphFade));
        } else if (g.elapsed >= mo.glyphOut) {
            g.shown = want;
            g.phase = 0;
            g.scale.snap(mo.glyphFrom);
            g.scale.setTarget(1, spring(mo.glyphIn));
            g.alpha.snap(mo.glyphDim);
            g.alpha.setTarget(1, spring(mo.glyphFade));
        }
        anim = true;
    }
    g.scale.setEpsilon(0.002);
    g.alpha.setEpsilon(0.002);
    anim |= g.scale.step(dt);
    anim |= g.alpha.step(dt);
    return anim;
}

void Island::glyphSwapNow(const GlyphSwap& g, float& scale, float& alpha) const {
    const auto& mo = env_.cfg->motion().island;
    if (g.phase == 1) {
        const float u = clamp01((float)(g.elapsed / std::max(.001,mo.glyphOut)));
        const float e = u * u * (3.0f - 2.0f * u);
        scale = g.out0 + ((float)mo.glyphFrom - g.out0) * e;
        alpha = g.outA0 + ((float)mo.glyphDim - g.outA0) * e;
        return;
    }
    scale = std::max(0.0f, (float)g.scale.value());
    alpha = clamp01((float)g.alpha.value());
}

void Island::glyphNow(float& scale, float& alpha) const {
    // Символ «пауза/играть» сейчас: уходит — от размера, с которого начал, к glyphFrom (плавно в начале и в конце, как у Apple),
    // иначе — пружины роста и яркости
    const auto& mo = env_.cfg->motion().island;
    if (glyphPhase_ == 1) {
        const float u = clamp01((float)((double)(GetTickCount64() - glyphAt_) / std::max(1.0, mo.glyphOut * 1000.0)));
        const float e = u * u * (3.0f - 2.0f * u);
        scale = glyphOut0_ + ((float)mo.glyphFrom - glyphOut0_) * e;
        alpha = glyphOutA0_ + ((float)mo.glyphDim - glyphOutA0_) * e;
        return;
    }
    scale = std::max(0.0f, (float)glyphScale_.value());
    alpha = clamp01((float)glyphAlpha_.value());
}

RectF Island::outputRect(const RectF& r) const {
    const auto& t = env_.cfg->theme().island;
    const MediaGeom g = mediaGeom(r);
    const float d = px(t.controlHit) * 1.6f, cx = r.right() - px(37);
    return RectF{cx - d * 0.5f, g.controlsY - d * 0.5f, d, d};
}

void Island::drawHeader(ID2D1DeviceContext* d2d, float alpha) {
    // [M макет пользователя 03.11 ≈ сегменты Tahoe] Страниц несколько — переключатель значками: дорожка (белый tabTrack),
    // выбранная — «таблетка» стекла (collectGlass) едет к ней пружиной, её значок белый, остальные — tabDim; под курсором —
    // светлее; новое на невыбранной странице — синяя точка. Страница одна (полка или уведомления: шапка ради «Очистить») —
    // её название, тихо, как заголовок раздела Центра уведомлений. Переключатель и название сменяют друг друга плавно (tabN_)
    const auto& t = env_.cfg->theme().island;
    const RectF s = shapeRect();
    const auto ps = pages();
    const float many = clamp01((float)tabN_.value() - 1.0f);
    const float sw = alpha * many, tw = alpha * (1.0f - many);
    const float cy = px(t.tabInset) + px(t.tabHeight) * 0.5f;
    if (tw > 0.004f) {
        const wchar_t* title = page_==Page::Downloads?L"Загрузки":page_ == Page::Shelf ? L"Полка" : page_ == Page::Notices ? L"Уведомления" : page_ == Page::Timer ? L"Таймер" : page_==Page::Stopwatch?L"Секундомер":L"Музыка";
        text(d2d, lang::tr(title), s.x + px(t.margin), cy - px(t.rowTitle) * 0.62f, s.w * 0.5f, t.rowTitle, DWRITE_FONT_WEIGHT_SEMI_BOLD, white(t.secondary * tw), true);
    }
    if (sw <= 0.004f) return;
    const RectF tr = tabTrack(s, (float)tabN_.value());
    brush_->SetColor(white(t.tabTrack * sw));
    d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(tr.x, tr.y, tr.right(), tr.bottom()), tr.h * 0.5f, tr.h * 0.5f), brush_.Get());
    for (int i = 0; i < (int)ps.size() && i < int(std::size(tabHot_)); ++i) {
        const RectF seg = tabRect(s, i);
        if (seg.right() > tr.right() + 0.5f) break; // сегмент уходит (страниц стало меньше)
        const float sel = clamp01(1.0f - std::abs((float)tabX_.value() - (float)i)); // насколько «таблетка» на нём
        const float hot = clamp01((float)tabHot_[i].value()) * (1.0f - sel);
        if (hot > 0.01f) {
            brush_->SetColor(white(t.hoverFill * hot * sw));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(seg.x, seg.y, seg.right(), seg.bottom()), seg.h * 0.5f, seg.h * 0.5f), brush_.Get());
        }
        const float k = 1.0f - t.pressShrink * pressOf(Hit::Tab, i);
        const float a = t.tabDim + (1.0f - t.tabDim) * std::max(sel, 0.6f * hot);
        const IslandIcon ic = ps[i]==Page::Downloads ? IslandIcon::Download : ps[i] == Page::Media ? IslandIcon::Note : ps[i] == Page::Shelf ? IslandIcon::Inbox : ps[i] == Page::Notices ? IslandIcon::BellLine
                              : ps[i]==Page::Stopwatch ? IslandIcon::Stopwatch : IslandIcon::Timer;
        icon(d2d, ic, seg.cx(), seg.cy(), px(t.tabIcon) * k, white(a * sw));
        // Новое на странице, которую сейчас не видно, — синяя точка у значка, с чёрной прорезью вокруг (как бейдж iOS)
        if ((unseen_ & (1 << (int)ps[i])) && sel < 0.5f) {
            const float d = px(t.tabBadge), bx = seg.cx() + px(t.tabIcon) * 0.46f, by = seg.cy() - px(t.tabIcon) * 0.40f;
            brush_->SetColor(D2D1::ColorF(0, 0, 0, sw));
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bx, by), d * 0.5f + px(1.5f), d * 0.5f + px(1.5f)), brush_.Get());
            brush_->SetColor(withAlpha(t.blue, sw * (1.0f - sel * 2)));
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bx, by), d * 0.5f, d * 0.5f), brush_.Get());
        }
    }
}

void Island::drawClear(ID2D1DeviceContext* d2d, const RectF& r, float q, Page page) {
    // «Очистить» — подпись тихая, под курсором — белая на стеклянной капсуле (стекло — в glassForLayer)
    const auto& t = env_.cfg->theme().island;
    const RectF c = clearRect(r, page);
    if (c.w <= 0) return;
    const float hv = clamp01((float)clearHot_.value());
    text(d2d, lang::trc(L"остров", L"Очистить"), c.x, c.cy() - px(t.clearText) * 0.62f, c.w, t.clearText, DWRITE_FONT_WEIGHT_SEMI_BOLD,
         white((0.55f + 0.45f * hv) * stage(q, 1)), true, TextAlign::Center);
}

void Island::closeBadge(ID2D1DeviceContext* d2d, const RectF& r, bool hot, float alpha, IslandIcon glyph) {
    // Кружок «×» — непрозрачный серый (лежит поверх значка и подложки), под курсором светлее [≈ «×» уведомлений macOS]
    if (alpha <= 0.003f) return;
    const float g = hot ? 0.34f : 0.24f;
    brush_->SetColor(D2D1::ColorF(g, g, g + 0.01f, alpha));
    d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(r.cx(), r.cy()), r.w * 0.5f, r.h * 0.5f), brush_.Get());
    icon(d2d, glyph, r.cx(), r.cy(), r.w * 0.5f, white(0.92f * alpha), 1, 1.3f);
}

RectF Island::boardRect(const RectF& r,int index) const {
    const auto& t=env_.cfg->theme().island;
    const float pad=px(t.margin),h=px(28),y=pageY0()+px(t.shelfHeight-42);
    if(index==3) return {r.right()-pad-h,y,h,h};
    const float w=std::max(0.f,(r.w-2*pad-h-px(8))/3);
    return {r.x+pad+w*index,y,w,h};
}

void Island::drawBoardControls(ID2D1DeviceContext* d2d,const RectF& r,float q) {
    const auto a=stage(q,2);
    const auto first=boardRect(r,0);
    auto fill=[&](RectF b,float alpha,float pad=0.f) {
        const float rad=std::max(0.f,b.h*.5f-pad);
        brush_->SetColor(white(alpha*a));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(b.x+pad,b.y+pad,b.right()-pad,b.bottom()-pad),rad,rad),brush_.Get());
    };
    fill({first.x,first.y,first.w*3,first.h},.11f);
    for(int i=0;i<3;++i) {
        auto b=boardRect(r,i);
        const bool hot=hot_.kind==Hit::Board && hot_.index==i,selected=unsigned(i)==currentBoard_;
        if(selected || hot) fill(b,selected?.21f:.09f,px(2));
        textAt(d2d,lang::tr(shelf::title(i)),b.x+px(2),b.cy()+px(4),b.w-px(4),12,
               DWRITE_FONT_WEIGHT_SEMI_BOLD,white((selected?1.f:.75f)*a),TextAlign::Center);
    }
    const auto b=boardRect(r,3);
    fill(b,hot_.kind==Hit::ShelfMore?.22f:.11f);
    for (int i=-1;i<=1;++i) {
        brush_->SetColor(white(.9f*a));
        d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(b.cx()+px(5)*i,b.cy()),px(1.45f),px(1.45f)),brush_.Get());
    }
    if (shelf_.empty() && !shownDownloads()) {
        textAt(d2d,lang::tr(L"Перетащите сюда файл, фото или текст"),r.x+px(16),pageTop()+px(54),r.w-px(32),13,
               DWRITE_FONT_WEIGHT_MEDIUM,white(a*.7f),TextAlign::Center);
    }
}

void Island::drawShelfPage(ID2D1DeviceContext* d2d, const RectF& r, float q) {
    drawBoardControls(d2d,r,q);
    // [M макет пользователя 03.11 ≈ Finder Tahoe] Плитка: значок, подложка под ним — только под курсором (едва заметная) и у
    // выбранной (светлее); имя — под подложкой в две строки. Под курсором — «×» в углу подложки: убрать с полки. Нажатие —
    // выбрать, два — открыть, вынести мышью — куда угодно (копия или перенос — в настройках), правая кнопка — остальное.
    // Исходник удалили — плитка тусклая с «!»
    const auto& t = env_.cfg->theme().island;
    const float m = px(t.margin);
    const float top = pageTop();
    const float plate = px(t.tileIcon + 2 * t.tilePad);
    const float tileH = plate + px(t.tileName + 2 * t.tileLine);
    // Ряд обрезан полями карточки (прокрутка); сверху — запас под «×», выходящий за подложку. Ряд длиннее полки — края тают
    // с той стороны, где плитки спрятаны [как длинное название песни]: видно, что дальше есть ещё
    const D2D1_RECT_F box = D2D1::RectF(r.x + m - px(8), top - px(8), r.right() - m + px(8), top + tileH + px(4));
    {
        const int n = shownDownloads() + (int)shelf_.size();
        const float content = n * px(t.tile) + std::max(0, n - 1) * px(t.tileGap), room = r.w - 2 * m;
        // Край тает на полплитки: значок у края заметно уходит в тень — видно, что ряд дальше продолжается
        const float bw = box.right - box.left, fw = std::min(px(t.tile) * 0.5f, bw * 0.2f);
        const float shown = (float)shelfScrollShown_.value();
        const float lf = clamp01(shown / std::max(1.0f, fw)), rf = clamp01((content - room - shown) / std::max(1.0f, fw));
        ComPtr<ID2D1GradientStopCollection> stops;
        ComPtr<ID2D1LinearGradientBrush> mask;
        const D2D1_GRADIENT_STOP g[4] = {{0, D2D1::ColorF(0, 0, 0, 1 - lf)}, {fw / bw, D2D1::ColorF(0, 0, 0, 1)}, {1 - fw / bw, D2D1::ColorF(0, 0, 0, 1)},
                                         {1, D2D1::ColorF(0, 0, 0, 1 - rf)}};
        if ((lf > 0.001f || rf > 0.001f) && SUCCEEDED(d2d->CreateGradientStopCollection(g, 4, &stops)) &&
            SUCCEEDED(d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(box.left, 0), D2D1::Point2F(box.right, 0)), stops.Get(), &mask)))
            d2d->PushLayer(D2D1::LayerParameters1(box, nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), 1.0f, mask.Get()), nullptr);
        else
            d2d->PushLayer(D2D1::LayerParameters1(box), nullptr);
    }
    const float iconCy = top + plate * 0.5f;
    const float nameY = top + plate + px(t.tileName), lineH = px(t.tileLine);
    const float nameW = px(t.tile + t.tileGap) - px(6); // имя шире значка — на часть промежутка (у соседей остаётся 6)
    const float inner = px(t.plateRadius); // подложка — со своим углом (у Apple не концентрична углу карточки)
    auto nameLines = [&](const std::wstring& name, float x, D2D1_COLOR_F c) {
        const auto lines = twoLineName(name, nameW, true);
        const float nx = x + (px(t.tile) - nameW) * 0.5f;
        text(d2d, lines.first, nx, nameY, nameW, t.captionSize, DWRITE_FONT_WEIGHT_MEDIUM, c, true, TextAlign::Center);
        if (!lines.second.empty()) text(d2d, lines.second, nx, nameY + lineH, nameW, t.captionSize, DWRITE_FONT_WEIGHT_MEDIUM, c, true, TextAlign::Center);
    };
    // Идущие загрузки — первыми плитками
    const float x0 = shelfStart(r), step = px(t.tile + t.tileGap);
    int idx = 0;
    // Плитка загрузки влетает и уходит, как плитки файлов: из масштаба tileFrom и в него (downloadAppear_, downloadGhosts_)
    // [аудит согласованности 05.11: появлялась и пропадала в кадр, пока соседние плитки съезжали]
    auto downloadTile = [&](const std::wstring& name, uint64_t bytes, float x, float a, float appear, const DownloadItem* active=nullptr) {
        const float cx = x + px(t.tile) * 0.5f;
        const float k = t.tileFrom + (1.0f - t.tileFrom) * appear;
        D2D1_MATRIX_3X2_F was;
        d2d->GetTransform(&was);
        d2d->SetTransform(D2D1::Matrix3x2F::Scale(k, k, D2D1::Point2F(cx, iconCy)) * was);
        // [≈ загрузки Safari] кольцо крутится (сколько всего, браузер не говорит), внутри — стрелка; подпись — имя файла
        // (пока его нет — сколько скачано; сколько скачано всего — в свёрнутом острове)
        ring(d2d,cx,iconCy,px(t.tileIcon)*.36f,px(t.ring),active?active->fraction():0,withAlpha(t.blue,1),a,!active || !active->known());
        icon(d2d, IslandIcon::Download, cx, iconCy, px(14), white(a));
        const bool named = !name.empty();
        nameLines(named ? name : sizeText(bytes), x, white((named ? 0.85f : t.secondary) * a));
        d2d->SetTransform(was);
    };
    for (const auto& d : downloads_) {
        if (!downloadShown(d)) continue;
        const auto ap = downloadAppear_.find(d.key);
        const float appear = ap == downloadAppear_.end() ? 1.0f : clamp01((float)ap->second.value());
        const float x = x0 + idx * step;
        const float a = stage(q, 1 + std::min(idx++, 6)) * appear;
        downloadTile(d.name, d.bytes, x, a, appear,&d);
    }
    for (const DownloadGhost& g : downloadGhosts_) {
        const float fade = clamp01((float)g.fade.value());
        downloadTile(g.name, g.bytes, x0 + g.slot * step, stage(q, 1) * fade, fade);
    }
    const auto tiles = tileRects(r);
    // Убранные плитки (shelfGhosts_) — на своём месте сжимаются и тают, пока соседние съезжают [аудит 05.11: исчезали в кадр]
    const size_t liveTiles = shelf_.size();
    for (size_t i = 0; i < liveTiles + shelfGhosts_.size(); ++i) {
        const bool ghost = i >= liveTiles;
        const int hi = ghost ? -1 : (int)i; // у уходящей — ни наведения, ни нажатия
        const RectF tr = ghost ? tileAt(r, shelfGhosts_[i - liveTiles].slot) : tiles[i];
        if (tr.right() < r.x || tr.x > r.right()) continue;
        ShelfItem& it = ghost ? shelfGhosts_[i - liveTiles].item : shelf_[i];
        const float appear = clamp01((float)(ghost ? shelfGhosts_[i - liveTiles].fade.value() : it.appear.value()));
        const float a = stage(q, 1 + std::min(idx++, 6)) * appear;
        const float dim = it.missing ? 0.45f : 1.0f;
        const float hv = clamp01((float)it.hover.value());
        // Плитка влетает пружиной: из масштаба tileFrom (подложка, значок и имя вместе); нажатая — чуть сжимается
        const float k = (t.tileFrom + (1.0f - t.tileFrom) * appear) * (1.0f - t.pressShrinkWide * pressOf(Hit::Tile, hi));
        D2D1_MATRIX_3X2_F was;
        d2d->GetTransform(&was);
        d2d->SetTransform(D2D1::Matrix3x2F::Scale(k, k, D2D1::Point2F(tr.cx(), iconCy)) * was);
        const RectF pr = tilePlate(tr);
        const float fill = std::max(it.selected ? t.tileSelect : 0.0f, t.tileHover * hv);
        if (fill > 0.001f) {
            if (ComPtr<ID2D1PathGeometry> g = makeContinuousRect(env_.dev->d2dFactory.Get(), D2D1::RectF(pr.x, pr.y, pr.right(), pr.bottom()), inner,
                                                                 env_.cfg->theme().cornerExponent)) {
                brush_->SetColor(white(fill * a));
                d2d->FillGeometry(g.Get(), brush_.Get());
            }
        }
        const float ic = px(t.tileIcon);
        const float cx = tr.cx();
        if (!it.icon && !ghost && !it.note) {
            requestIcon(it);
        }
        if(it.note) {
            icon(d2d,it.link?IslandIcon::Globe:IslandIcon::Doc,cx,iconCy,ic*.82f,
                 it.link?D2D1::ColorF(.26f,.65f,1.f,a*dim):D2D1::ColorF(1.f,.82f,.35f,a*dim));
        } else if (it.icon) {
            const D2D1_SIZE_F sz = it.icon->GetSize();
            const float fit = std::min(ic / sz.width, ic / sz.height);
            const float w = sz.width * fit, h = sz.height * fit;
            d2d->DrawBitmap(it.icon.Get(), D2D1::RectF(cx - w * 0.5f, iconCy - h * 0.5f, cx + w * 0.5f, iconCy + h * 0.5f), a * dim,
                            D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        } else {
            icon(d2d, it.dir ? IslandIcon::Folder : IslandIcon::Doc, cx, iconCy, ic * 0.6f, white(0.7f * a * dim));
        }
        if (it.missing) {
            // Файла больше нет: жёлтый кружок с «!» — как у потерянного документа в Finder
            const float bs = px(16), bx = cx + ic * 0.32f, by = iconCy + ic * 0.30f;
            brush_->SetColor(D2D1::ColorF(1.0f, 0.8f, 0.04f, a));
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(bx, by), bs * 0.5f, bs * 0.5f), brush_.Get());
            text(d2d, L"!", bx - bs * 0.5f, by - px(11) * 0.62f, bs, 11, DWRITE_FONT_WEIGHT_BOLD, D2D1::ColorF(0, 0, 0, a), true, TextAlign::Center);
        }
        if(it.pinned) {
            const auto pos=D2D1::Point2F(pr.right()-px(9),pr.y+px(9));
            brush_->SetColor(D2D1::ColorF(.05f,.45f,.96f,a));
            d2d->FillEllipse(D2D1::Ellipse(pos,px(8),px(8)),brush_.Get());
            if(design().hasSymbols()) symbol(d2d,"pin.fill",pos.x,pos.y,px(10),white(a),true);
            else icon(d2d,IslandIcon::Check,pos.x,pos.y,px(9),white(a));
        }
        nameLines(it.missing ? lang::tr(L"Файла нет") : it.name, tr.x, white((it.selected ? 1.0f : 0.85f) * a * (it.missing ? 0.6f : 1.0f)));
        if (hv > 0.01f) {
            // Нажатый «×» чуть сжимается (как кнопки плеера), отпустили — плитка уходит
            const RectF c = tileCloseRect(tr);
            const float k2 = 1.0f - t.pressShrink * pressOf(Hit::TileClose, hi);
            closeBadge(d2d, RectF{c.cx() - c.w * k2 * 0.5f, c.cy() - c.h * k2 * 0.5f, c.w * k2, c.h * k2}, hot_.kind == Hit::TileClose, a * hv);
        }
        d2d->SetTransform(was);
    }
    d2d->PopLayer();
    // Ряд длиннее полки — у края, где спрятаны плитки, под курсором «‹ ›» [≈ ряды App Store и «Музыки» на Mac]: щелчок — на
    // страницу дальше (колесо и тачпад тоже листают); нажатый чуть сжимается, как «×»
    for (int side = 0; side < 2; ++side) {
        const float a = clamp01((float)shelfArrow_[side].value()) * stage(q, 1);
        if (a <= 0.003f) continue;
        const RectF c = shelfArrowRect(r, side);
        const float k = 1.0f - t.pressShrink * pressOf(Hit::ShelfArrow, side);
        closeBadge(d2d, RectF{c.cx() - c.w * k * 0.5f, c.cy() - c.h * k * 0.5f, c.w * k, c.h * k},
                   hot_.kind == Hit::ShelfArrow && hot_.index == side, a, side == 0 ? IslandIcon::ChevronLeft : IslandIcon::ChevronRight);
    }
}

void Island::drawNoticesPage(ID2D1DeviceContext* d2d, const RectF& r, float q) {
    // Строка: значок программы, заголовок и текст, справа — когда; под курсором — стеклянная карточка и «×».
    // Нажатие — открыть программу; «Очистить» сверху — все
    const auto& t = env_.cfg->theme().island;
    const float m = px(t.margin);
    const float top = pageTop();
    if (history_.empty()) return; // пустой страницы нет (pages)
    // Строк больше, чем видно (колесо прокручивает), — край списка тает с той стороны, где спрятаны строки, на полстроки:
    // видно, что дальше есть ещё [как ряд полки; M 03.11: пять уведомлений — видны три, по виду не понять, что ниже есть]
    const D2D1_RECT_F box = D2D1::RectF(r.x, top, r.right(), r.h - px(4));
    {
        const float shown = (float)noticeScrollShown_.value();
        const float most = std::max(0.0f, (float)history_.size() - t.notesRows) * px(t.notesRow);
        const float bh = box.bottom - box.top, fh = std::min(px(t.notesRow) * 0.5f, bh * 0.25f);
        const float tf = clamp01(shown / std::max(1.0f, fh)), bf = clamp01((most - shown) / std::max(1.0f, fh));
        ComPtr<ID2D1GradientStopCollection> stops;
        ComPtr<ID2D1LinearGradientBrush> mask;
        const D2D1_GRADIENT_STOP g[4] = {{0, D2D1::ColorF(0, 0, 0, 1 - tf)}, {fh / bh, D2D1::ColorF(0, 0, 0, 1)}, {1 - fh / bh, D2D1::ColorF(0, 0, 0, 1)},
                                         {1, D2D1::ColorF(0, 0, 0, 1 - bf)}};
        if ((tf > 0.001f || bf > 0.001f) && SUCCEEDED(d2d->CreateGradientStopCollection(g, 4, &stops)) &&
            SUCCEEDED(d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, box.top), D2D1::Point2F(0, box.bottom)), stops.Get(), &mask)))
            d2d->PushLayer(D2D1::LayerParameters1(box, nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), 1.0f, mask.Get()), nullptr);
        else
            d2d->PushLayer(D2D1::LayerParameters1(box), nullptr);
    }
    const float inner = px(t.plateRadius);
    // Убранные строки (rowGhosts_) — на своём месте тают, пока нижние съезжают вверх [аудит 05.11: исчезали в кадр]
    const size_t liveRows = history_.size();
    for (size_t i = 0; i < liveRows + rowGhosts_.size(); ++i) {
        const bool ghost = i >= liveRows;
        const int hi = ghost ? -1 : (int)i;
        const RectF rr = ghost ? rowAt(r, rowGhosts_[i - liveRows].slot) : rowRect(r, hi);
        if (rr.bottom() < top || rr.y > r.h) continue;
        NoticeRow& row = ghost ? rowGhosts_[i - liveRows].row : history_[i];
        if (!ghost && heroNotes_ && hi == heroRow_) continue; // её содержимое едет из баннера (drawHeroNotice)
        const float a = stage(q, 1 + std::min(ghost ? 6 : hi, 6)) *
                        clamp01((float)(ghost ? rowGhosts_[i - liveRows].fade.value() : row.appear.value()));
        const float hv = clamp01((float)row.hover.value());
        // Нажатая строка чуть сжимается (вся, от середины)
        D2D1_MATRIX_3X2_F was;
        d2d->GetTransform(&was);
        // Новая строка растёт из rowGoneScale пружиной tile (с её лёгким перелётом), уходящая — сжимается к нему: туда и обратно
        // одним путём, как плитки полки
        const float grow = ghost ? clamp01(a) : (reducedMotion() ? 1.0f : (float)row.appear.value());
        const float pk = (1.0f - t.pressShrinkWide * pressOf(Hit::Row, hi)) * (t.rowGoneScale + (1.0f - t.rowGoneScale) * grow);
        if (pk < 0.9999f) d2d->SetTransform(D2D1::Matrix3x2F::Scale(pk, pk, D2D1::Point2F(rr.cx(), rr.cy())) * was);
        // Под курсором — плоская подложка, как у плиток полки (стекло — у кнопок); у углов карточки — концентрично им [M запись
        // 04.11: подложка нижней строки с углом 12 вылезала за скругление острова и обрезалась им]
        if (hv > 0.01f) {
            if (ComPtr<ID2D1PathGeometry> g = innerPlate(rr, RectF{r.x, 0, r.w, r.h}, px(t.radiusExpanded), inner)) {
                brush_->SetColor(white(t.tileHover * a * hv));
                d2d->FillGeometry(g.Get(), brush_.Get());
            }
        }
        const float is = px(t.rowIcon);
        if (!row.icon) row.icon = appIcon(row.n);
        const float ix = r.x + m, iy = rr.cy() - is * 0.5f;
        const float fill = t.iconFill; // плитка Apple — с полями сетки
        if (drawPhoto(d2d, row.n, row.icon.Get(), RectF{ix, iy, is, is}, fill, a)) {
            // фото отправителя со значком программы в углу
        } else if (row.icon) {
            const float fs = is * fill;
            d2d->DrawBitmap(row.icon.Get(), D2D1::RectF(ix + (is - fs) * 0.5f, iy + (is - fs) * 0.5f, ix + (is + fs) * 0.5f, iy + (is + fs) * 0.5f), a,
                            D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        } else {
            icon(d2d, IslandIcon::Bell, ix + is * 0.5f, rr.cy(), is * 0.55f, white(t.secondary * a));
        }
        // Заголовок — до столбца «когда»; текст под ним — во всю ширину строки (время только в первой строке)
        const float tx = ix + is + px(12), tw = rr.right() - px(8) - px(48) - tx, bw = rr.right() - px(8) - tx;
        const bool preview = t.notifyPreview;
        const std::wstring title = !preview || row.n.title.empty() ? row.n.app : row.n.title;
        text(d2d, title, tx, rr.cy() - px(17), tw, t.rowTitle, DWRITE_FONT_WEIGHT_SEMI_BOLD, white(a));
        text(d2d, preview && !row.n.body.empty() ? noticeOneLine(row.n.body) : preview ? row.n.app : lang::tr(L"Новое уведомление"), tx, rr.cy() + px(1), bw, t.rowSubtitle, DWRITE_FONT_WEIGHT_REGULAR, white(t.secondary * a));
        // «×» сменяет время — растворением [аудит 05.11: подменялось в кадр]
        if (hv > 0.01f) {
            const RectF c = rowCloseRect(rr);
            const float k2 = 1.0f - t.pressShrink * pressOf(Hit::RowClose, hi);
            closeBadge(d2d, RectF{c.cx() - c.w * k2 * 0.5f, c.cy() - c.h * k2 * 0.5f, c.w * k2, c.h * k2}, hot_.kind == Hit::RowClose, a * hv);
        }
        if (hv < 0.99f)
            text(d2d, agoText(row.n.time), rr.right() - px(8) - px(48), rr.cy() - px(17), px(48), t.captionSize, DWRITE_FONT_WEIGHT_REGULAR,
                 white(t.tertiary * a * (1.0f - hv)), false, TextAlign::Trailing);
        d2d->SetTransform(was);
    }
    d2d->PopLayer();
}

ID2D1Bitmap1* Island::tickHalo(float tw, float th) {
    // Ореол горящего деления: размытое гауссом деление (произведение двух размытых отрезков), один раз на размер
    const auto& t = env_.cfg->theme().island;
    const float sg = std::max(0.5f, px(t.rulerHalo));
    const float key = tw * 7919.0f + th * 31.0f + sg + t.rulerHaloAlpha * 0.37f + t.rulerHaloColor.g;
    if (tickHalo_ && tickHaloKey_ == key) return tickHalo_.Get();
    const UINT W = (UINT)std::ceil(tw + 6 * sg), H = (UINT)std::ceil(th + 6 * sg);
    const float k = 1.0f / (sg * 1.41421356f);
    auto blur = [&](float d, float half) { return 0.5f * (std::erf((d + half) * k) - std::erf((d - half) * k)); };
    std::vector<uint8_t> px_((size_t)W * H * 4);
    for (UINT y = 0; y < H; ++y) {
        const float by = blur((float)y + 0.5f - H * 0.5f, th * 0.5f);
        for (UINT x = 0; x < W; ++x) {
            const float al = clamp01(t.rulerHaloAlpha * blur((float)x + 0.5f - W * 0.5f, tw * 0.5f) * by);
            uint8_t* p = &px_[((size_t)y * W + x) * 4];
            p[0] = (uint8_t)std::lround(255.0f * al * t.rulerHaloColor.b);
            p[1] = (uint8_t)std::lround(255.0f * al * t.rulerHaloColor.g);
            p[2] = (uint8_t)std::lround(255.0f * al * t.rulerHaloColor.r);
            p[3] = (uint8_t)std::lround(255.0f * al);
        }
    }
    tickHalo_ = bitmap(px_, W, H);
    tickHaloKey_ = key;
    return tickHalo_.Get();
}

void Island::drawRuler(ID2D1DeviceContext* d2d, const RectF& r, float a) {
    // [M iOS 27, IMG_3027] деление на минуту, подписи через 5; до указателя (посередине) — ярко, дальше — rulerDim; края тают
    const auto& t = env_.cfg->theme().island;
    const float pitch = px(t.rulerPitch), cx = r.cx(), y0 = pageY0();
    const double v = pick_.value();
    const float top = y0 + px(t.rulerTickY), th = px(t.rulerTickH), tw = px(t.rulerTick);
    const RectF box = rulerRect(r);
    const float L = box.x, R = box.right(), fade = std::min(px(t.rulerFade), (R - L) * 0.3f);
    ComPtr<ID2D1GradientStopCollection> stops;
    ComPtr<ID2D1LinearGradientBrush> mask;
    const D2D1_GRADIENT_STOP g[4] = {{0, D2D1::ColorF(0, 0, 0, 0)}, {fade / (R - L), D2D1::ColorF(0, 0, 0, 1)}, {1 - fade / (R - L), D2D1::ColorF(0, 0, 0, 1)},
                                     {1, D2D1::ColorF(0, 0, 0, 0)}};
    const D2D1_RECT_F clip = D2D1::RectF(L, box.y, R, top + th + px(4)); // ниже делений — край ореола
    if (SUCCEEDED(d2d->CreateGradientStopCollection(g, 4, &stops)) &&
        SUCCEEDED(d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(L, 0), D2D1::Point2F(R, 0)), stops.Get(), &mask)))
        d2d->PushLayer(D2D1::LayerParameters1(clip, nullptr, D2D1_ANTIALIAS_MODE_PER_PRIMITIVE, D2D1::IdentityMatrix(), 1.0f, mask.Get()), nullptr);
    else
        d2d->PushLayer(D2D1::LayerParameters1(clip), nullptr);
    const int lo = std::max(0, (int)std::floor(v - (cx - L) / pitch) - 1), hi = std::min((int)t.rulerMax, (int)std::ceil(v + (R - cx) / pitch) + 1);
    const double lit = std::floor(v + 0.5);
    // Вспышка делений (tickGlow_): сначала ореолы, поверх — сами деления
    auto glowOf = [&](int i) { return i >= 0 && i < (int)tickGlow_.size() ? clamp01((float)tickGlow_[i].value()) : 0.0f; };
    for (int i = lo; i <= hi; ++i) {
        const float gl = glowOf(i);
        if (gl <= 0.01f) continue;
        if (ID2D1Bitmap1* halo = tickHalo(tw, th)) {
            const D2D1_SIZE_F hs = halo->GetSize();
            const float x = cx + (float)(i - v) * pitch, hy = top + th * 0.5f;
            d2d->DrawBitmap(halo, D2D1::RectF(x - hs.width * 0.5f, hy - hs.height * 0.5f, x + hs.width * 0.5f, hy + hs.height * 0.5f), gl * a,
                            D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
        }
    }
    for (int i = lo; i <= hi; ++i) {
        const float x = cx + (float)(i - v) * pitch;
        const float k = i <= lit ? 1.0f : t.rulerDim;
        // На чёрном острове: цвет деления — оранжевый × k; горящее — плюс свет rulerLit × вспышку (желтеет, потом белеет)
        const float gl = glowOf(i);
        brush_->SetColor(D2D1::ColorF(std::min(1.0f, t.timerOrange.r * k + gl * t.rulerLit.r), std::min(1.0f, t.timerOrange.g * k + gl * t.rulerLit.g),
                                      std::min(1.0f, t.timerOrange.b * k + gl * t.rulerLit.b), a));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x - tw * 0.5f, top, x + tw * 0.5f, top + th), tw * 0.5f, tw * 0.5f), brush_.Get());
        if (i % 5 == 0)
            roundedDigits(d2d, std::to_wstring(i), x - px(20), y0 + px(t.rulerLabelY) - px(t.rulerLabelSize) * 0.6f, px(40), t.rulerLabelSize,
                          withAlpha(t.timerOrange, k * a), DWRITE_FONT_WEIGHT_BOLD, TextAlign::Center);
    }
    d2d->PopLayer();
    // Указатель — скруглённый треугольник посередине под делениями
    const float pw = px(t.rulerPointerW), ph = px(t.rulerPointerH), py = y0 + px(t.rulerPointerY), sw = px(1.6f);
    ComPtr<ID2D1PathGeometry> tri;
    ComPtr<ID2D1GeometrySink> sink;
    ComPtr<ID2D1StrokeStyle> round;
    env_.dev->d2dFactory->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND),
                                            nullptr, 0, &round);
    if (SUCCEEDED(env_.dev->d2dFactory->CreatePathGeometry(&tri)) && SUCCEEDED(tri->Open(&sink))) {
        const float in = sw * 0.5f;
        sink->BeginFigure(D2D1::Point2F(cx, py + in), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine(D2D1::Point2F(cx + pw * 0.5f - in, py + ph - in));
        sink->AddLine(D2D1::Point2F(cx - pw * 0.5f + in, py + ph - in));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        brush_->SetColor(withAlpha(t.timerOrange, a));
        d2d->FillGeometry(tri.Get(), brush_.Get());
        d2d->DrawGeometry(tri.Get(), brush_.Get(), sw, round.Get());
    }
}

void Island::drawWatch(ID2D1DeviceContext* d2d,double elapsed,float left,float right,float base,float size,D2D1_COLOR_F color,bool animate) {
    if (right-left<px(24) || color.a<.004f) return;
    const watch::Frame frame(elapsed,animate);
    const auto count=frame.current.text().size();
    const auto precision=clamp01(float(watchPrecision_.value()));
    auto advance=[](wchar_t c) {return (c==L':' || c==L',')?.30f:.62f;};
    float units=0;
    for(auto c:frame.current.text()) units+=advance(c);
    // Keep the size identical across pause/resume. Only the last two positions glide in.
    constexpr float fractionScale=.78f;
    size=std::min(size,(right-left)/px(units+.62f*(fractionScale*3-1)));
    const float cell=px(size*.62f*fractionScale);
    auto paint=[&](wchar_t c,float center,float at,float emSize,float alpha) {
        if (c==L' ' || alpha<.003f) return;
        auto ink=color;
        ink.a*=alpha;
        const float radius=px(emSize)*.55f;
        textAt(d2d,std::wstring(1,c),center-radius,at,2*radius,emSize,DWRITE_FONT_WEIGHT_REGULAR,ink,TextAlign::Center,true);
    };
    // Milliseconds would flicker in motion, so reveal the full precision only on pause.
    right-=2*cell*precision;
    if (precision>.001f) {
        const float ink=precision*.85f;
        d2d->PushAxisAlignedClip(D2D1::RectF(right,base-px(size),right+2*cell*precision,base+px(size*.2f)),D2D1_ANTIALIAS_MODE_ALIASED);
        paint(wchar_t(L'0'+frame.millis/10%10),right+.5f*cell,base,size*fractionScale,ink);
        paint(wchar_t(L'0'+frame.millis%10),right+1.5f*cell,base,size*fractionScale,ink);
        d2d->PopAxisAlignedClip();
    }
    for(size_t i=0;i<count;++i) {
        const auto old=frame.oldDigit(i),cur=frame.current.column(i);
        const float k=i?size:size*fractionScale,em=px(k),step=.91f*em;
        const float width=advance(cur)*em,center=right-width*.5f;
        const float phase=frame.phase(i),alpha=i?1.f:.85f;
        const float top=base-.81f*em;
        if (phase>=1.f || old==cur) paint(cur,center,base,k,alpha);
        else {
            d2d->PushAxisAlignedClip(D2D1::RectF(right-width,top,right,top+step),D2D1_ANTIALIAS_MODE_ALIASED);
            paint(old,center,base-step*phase,k,alpha*(1.f-.30f*phase*phase));
            paint(cur,center,base+step*(1-phase),k,alpha*(1.f-.30f*(1-phase)*(1-phase)));
            d2d->PopAxisAlignedClip();
        }
        right-=width;
    }
}

void Island::drawTimerPage(ID2D1DeviceContext* d2d, const RectF& r, float q, bool watchPage) {
    const auto& t = env_.cfg->theme().island;
    const float y0 = pageY0();
    const float mode = watchPage?1.f:clamp01((float)timerMode_.value());
    const float pa = clamp01(1.0f - mode * 2.0f), ra = clamp01(mode * 2.0f - 1.0f);
    if (pa > 0.004f) {
        drawRuler(d2d, r, stage(q, 1) * pa);
        const float a = stage(q, 2) * pa;
        const RectF b = presetRects(r)[0];
        const float hot = clamp01((float)startHot_.value()), k = 1.0f - t.pressShrinkWide * pressOf(Hit::Preset, 0);
        const RectF bb{b.cx() - b.w * k * 0.5f, b.cy() - b.h * k * 0.5f, b.w * k, b.h * k};
        brush_->SetColor(withAlpha(t.timerOrange, (t.startFill + t.hoverFill * hot) * a));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(bb.x, bb.y, bb.right(), bb.bottom()), bb.h * 0.5f, bb.h * 0.5f), brush_.Get());
        textAt(d2d, lang::tr(L"Запустить таймер"), bb.x, bb.cy() + px(t.startText * k) * 0.36f, bb.w, t.startText * k, DWRITE_FONT_WEIGHT_SEMI_BOLD,
               withAlpha(t.timerOrange, a), TextAlign::Center);
        // [M IMG_3027] время при выборе меняется сразу — без прокрутки
        const int mins = (int)std::lround(std::clamp(pick_.value(), 1.0, (double)t.rulerMax));
        rollText(d2d, 2, clockText(mins * 60.0), r.right() - px(t.timeRight), y0 + px(t.pickBaseline), t.timerBig, DWRITE_FONT_WEIGHT_REGULAR,
                 withAlpha(t.timerOrange, a), false);
    }
    // Идёт — как есть; отменили, а капсула ещё уходит, — какой её видели последней (runShown_), а не линейка
    auto& shown=watchPage?watchShown_:runShown_;
    auto& glyph=watchPage?watchGlyph_:runGlyph_;
    const bool running=watchPage?stopwatchOn_:timerTotal_>0;
    if (ra > 0.004f && (running || shown.valid)) {
        const bool timer=!watchPage;
        const bool paused=running?(timer?timerPaused_>=0:!stopwatchRunning_):shown.paused;
        const auto buttons = runButtons(r);
        // Кнопки — плоские тонированные круги, как у Apple (не стекло): под курсором — светлее, нажатая — чуть меньше
        for (int i = 0; i < 2; ++i) {
            const float a = ra * stage(q, 1 + i);
            // Плоский тонированный круг — как кнопки плеера: нажатый — pressScale, под курсором светлее на hoverFill
            const float hv = clamp01((float)hotGlow_[i].value()), k = 1.0f - (1.0f - t.pressScale) * pressOf(Hit::Button, i);
            const RectF& c = buttons[i];
            const float rr = c.w * 0.5f * k;
            brush_->SetColor(i == 0 ? withAlpha(t.timerOrange, (t.runTint + t.hoverFill * hv) * a) : white((t.runFill + t.hoverFill * hv) * a));
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(c.cx(), c.cy()), rr, rr), brush_.Get());
            if (i == 0) {
                // «Пауза ↔ играть» — сменой символа, как в плеере (runGlyph_; уходящую капсулу — как была)
                float gs = 1, ga = 1;
                glyphSwapNow(glyph, gs, ga);
                const bool showPlay = running ? glyph.shown == 1 : paused;
                icon(d2d, showPlay ? IslandIcon::Play : IslandIcon::Pause, c.cx(), c.cy(), px(t.runGlyph) * k * (running ? gs : 1.0f),
                     withAlpha(t.timerOrange, a * (running ? ga : 1.0f)));
            }
            else icon(d2d, timer ? IslandIcon::Close : IslandIcon::Stop, c.cx(), c.cy(), px(t.runGlyph) * k * (timer ? 1.0f : 0.85f), white(a), 1, 1.5f);
        }
        // Время и подпись — на одной базовой линии, цифры сменяются прокруткой
        const float a = ra * stage(q, 2);
        const float left=buttons.back().right()+px(10),right=r.right()-px(t.timeRight);
        const float width=right-left;
        if (width<=px(18)) return;
        const double value=running?(timer?timerRemaining():stopwatchElapsed()):shown.elapsed;
        if (running) shown={paused,true,value};
        const float mid=y0+px(t.timerHeight)*.5f;
        const float base=mid+px(21);
        std::wstring label=lang::tr(timer?L"Таймер":L"Секундомер");
        d2d->PushAxisAlignedClip(D2D1::RectF(left,y0,right+px(2),y0+px(t.timerHeight)),D2D1_ANTIALIAS_MODE_ALIASED);
        textAt(d2d,label,left,mid-px(12),width,std::min(13.f,t.runLabel),DWRITE_FONT_WEIGHT_SEMI_BOLD,
               withAlpha(t.timerOrange,a*.82f),TextAlign::Trailing);
        if (watchPage)
            drawWatch(d2d,value,left,right,base,t.timerBig,withAlpha(t.timerOrange,a),watchAnimating());
        else {
            const auto time=countdownText(value);
            const float fit=std::min(t.timerBig,width/px(float(time.size())*.62f));
            rollText(d2d,1,time,right,base,fit,DWRITE_FONT_WEIGHT_REGULAR,withAlpha(t.timerOrange,a));
        }
        d2d->PopAxisAlignedClip();
    }
}

void Island::drawTransfers(ID2D1DeviceContext* d2d,RectF r,float q) {
    const auto& t=env_.cfg->theme().island;
    const auto now=GetTickCount64();
    const auto count=transferCount();
    for (int i=0;i<transferRows;++i) {
        const auto* d=transferAt(transferIndex_+i);
        if (!d) break;
        const auto row=transferRow(r,i);
        const auto a=stage(q,i+1);
        const bool hover=(hot_.kind==Hit::Transfer || hot_.kind==Hit::SaveTransfer) && hot_.index==d->rowId;
        const bool plus=d->done && !d->steam && t.shelf;
        const auto cx=row.x+px(22),cy=row.cy();
        if (hover || transferFocus_==d->rowId) {
            brush_->SetColor(transferFocus_==d->rowId?withAlpha(t.blue,.21f*a):white(a*t.hoverFill));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(row.x,row.y,row.right(),row.bottom()),px(12),px(12)),brush_.Get());
        }
        if (d->done) {
            brush_->SetColor(withAlpha(t.green,a*.17f));
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx,cy),px(13),px(13)),brush_.Get());
            icon(d2d,IslandIcon::Check,cx,cy,px(13),withAlpha(t.green,a));
        } else {
            ring(d2d,cx,cy,px(12),px(2),d->fraction(),withAlpha(t.blue,1),a,!d->known());
            icon(d2d,IslandIcon::Download,cx,cy,px(11),white(a));
        }
        const auto x=cx+px(22),right=row.right()-px(plus?36.f:12.f),width=std::max(1.f,right-x);
        const auto pct=!d->done && d->known()?std::to_wstring(int(double(d->bytes)*100./d->total))+L" %":std::wstring{};
        const auto title=d->name.empty()?lang::tr(L"Загрузка файла"):d->name;
        text(d2d,title,x,cy-px(19),width-(pct.empty()?0:px(60)),14,DWRITE_FONT_WEIGHT_SEMI_BOLD,white(a));
        if(!pct.empty()) text(d2d,pct,x,cy-px(18),width,13,DWRITE_FONT_WEIGHT_SEMI_BOLD,withAlpha(t.blue,a),true,TextAlign::Trailing,true);
        std::wstring detail=d->steam?L"Steam · ":L"";
        detail+=sizeText(d->bytes);
        if(!d->done && d->known()) detail+=L" / "+sizeText(d->total);
        if(t.downloadSpeed && d->rate(now)>0) {
            auto speed=sizeText(uint64_t(std::min(d->rate(now),1.e18)))+lang::tr(L"/с");
            auto remaining=d->remaining(now);
            if(remaining>=0) speed+=L" · ≈"+clockText(remaining);
            if(textWidth(detail+L" · "+speed,12,DWRITE_FONT_WEIGHT_REGULAR)>width && !d->done)
                detail=(d->steam?L"Steam · ":L"")+speed;
            else detail+=L" · "+speed;
        }
        text(d2d,detail,x,cy+px(2),width,12,DWRITE_FONT_WEIGHT_REGULAR,white(a*t.secondary),true,TextAlign::Leading,true);
        if(plus) {
            const bool over=hover && hot_.kind==Hit::SaveTransfer;
            brush_->SetColor(white((over?.24f:.1f)*a));
            d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(row.right()-px(19),cy),px(12),px(12)),brush_.Get());
            icon(d2d,IslandIcon::Plus,row.right()-px(19),cy,px(12),white(a));
        }
    }
    if(count>transferRows) {
        const float h=px(transferLine*transferRows-12);
        const float y=pageTop()+px(6)+h*transferIndex_/count;
        const float x=r.right()-px(7);
        brush_->SetColor(white(.32f*q));
        d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(x,y,x+px(2),y+h*transferRows/count),px(1),px(1)),brush_.Get());
    }
}

void Island::drawExpanded(ID2D1DeviceContext* d2d, const RectF& r, float q, Page page) {
    drawClear(d2d, r, q, page);
    switch (page) {
    case Page::Media: drawMediaPage(d2d, r, q, false); break;
    case Page::Downloads: drawTransfers(d2d,r,q);break;
    case Page::Shelf: drawShelfPage(d2d, r, q); break;
    case Page::Notices: drawNoticesPage(d2d, r, q); break;
    case Page::Timer: drawTimerPage(d2d,r,q,false); break;
    case Page::Stopwatch: drawTimerPage(d2d,r,q,true); break;
    }
}

void Island::drawDrop(ID2D1DeviceContext* d2d, const RectF& r, float q) {
    // Файлы над островом: значок полки на круглом стекле (само стекло — в collectGlass), справа заголовок и сколько файлов
    const auto& t = env_.cfg->theme().island;
    const float m = px(t.margin);
    const float cy = r.h * 0.5f;
    // Значок — вместе со своей стеклянной подложкой (stage 1, как у остальных кнопок: круг и значок разом); подложка — на месте
    // значка остальных баннеров (bannerLead), подписи — с той же линии
    const float a = stage(q, 1);
    const RectF g = bannerLead(r);
    icon(d2d, IslandIcon::Tray, g.cx(), g.cy(), g.w * 0.5f, white(a));
    const float tx = g.right() + px(t.textGap);
    // Две строки — как у остальных баннеров (bannerTitle / bannerSubtitle): сколько файлов, а пока не знаем — что будет
    const std::wstring count = dropCount();
    text(d2d, lang::tr(L"Положить на полку"), tx, cy - px(18), r.right() - m - tx, t.bannerTitle, DWRITE_FONT_WEIGHT_SEMI_BOLD, white(stage(q, 1)), false);
    text(d2d, count, tx, cy + px(1), r.right() - m - tx, t.bannerSubtitle, DWRITE_FONT_WEIGHT_REGULAR, white(t.secondary * stage(q, 2)), true);
}

void Island::drawCapture(ID2D1DeviceContext* d2d, const RectF& r, float q, int sub) {
    const auto& t = env_.cfg->theme().island;
    if (sub == 3) {
        drawLiveBar(d2d, r, q); // плашка «вживую» (IslandLive.cpp)
        return;
    }
    // Идёт запись [≈ индикатор записи iPhone и «стоп» в строке меню Mac]: красная точка, «Запись экрана» и время, «стоп»
    const RectF stop = recordStopButton(r);
    const float cy = r.h * 0.5f;
    const double secs = capture_.recordStart ? (double)(GetTickCount64() - capture_.recordStart) / 1000.0 : 0.0;
    const float a0 = stage(q, 0), a1 = stage(q, 1);
    const float rr = px(7), cx = r.x + cy; // точка — в центре торца капсулы (концентрично)
    brush_->SetColor(withAlpha(t.red, a0 * (((int)secs % 2) == 0 ? 1.0f : 0.55f))); // мигает раз в секунду
    d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rr, rr), brush_.Get());
    const float tx = cx + rr + px(12), tw = stop.x - px(10) - tx;
    wchar_t time[32];
    const int total = (int)secs;
    swprintf_s(time, total >= 3600 ? L"%d:%02d:%02d" : L"%d:%02d", total >= 3600 ? total / 3600 : total / 60, total >= 3600 ? (total / 60) % 60 : total % 60,
               total % 60);
    text(d2d, lang::tr(L"Запись экрана"), tx, cy - px(18), tw, t.bannerTitle, DWRITE_FONT_WEIGHT_SEMI_BOLD, white(a1), false);
    // Время — ступенью позже заголовка; секунды катятся, как у таймера (rollText прижат вправо — правый край по ширине строки)
    const float tsz = t.bannerSubtitle;
    rollText(d2d, 5, time, tx + std::ceil(textWidth(time, tsz, DWRITE_FONT_WEIGHT_REGULAR)) + px(1), cy + px(1) + px(tsz) * 0.98f, tsz,
             DWRITE_FONT_WEIGHT_REGULAR, white(t.secondary * stage(q, 2)));
    icon(d2d, IslandIcon::Stop, stop.cx(), stop.cy(), px(t.buttonIcon - 3), white(0.95f * stage(q, 2)));
}

void Island::drawBanner(ID2D1DeviceContext* d2d, const RectF& r, float q, int id) {
    const auto& t = env_.cfg->theme().island;
    const Banner* bp = bannerById(id);
    if (!bp) return;
    const Banner& b = *bp;
    const float m = px(t.margin);
    const float a0 = stage(q, 0), a1 = stage(q, 1), a2 = stage(q, 2);
    const float is = px(t.iconBanner);
    const float cy = r.h * 0.5f;
    // Две строки: главная (bannerTitle, полужирный) и второстепенная (bannerSubtitle, secondary) — не больше, как у
    // уведомлений iOS
    auto twoLines = [&](const std::wstring& main, const std::wstring& second, float x, float w, D2D1_COLOR_F secondColor, bool rawMain = true) {
        text(d2d, main, x, cy - px(18), w, t.bannerTitle, DWRITE_FONT_WEIGHT_SEMI_BOLD, white(a1), rawMain);
        text(d2d, second, x, cy + px(1), w, t.bannerSubtitle, DWRITE_FONT_WEIGHT_REGULAR, secondColor, true);
    };
    auto buttonIcons = [&](IslandIcon first, IslandIcon second) {
        const auto buttons = bannerButtons(r, b);
        const IslandIcon icons[2] = {first, second};
        for (size_t i = 0; i < buttons.size(); ++i) icon(d2d, icons[i], buttons[i].cx(), buttons[i].cy(), px(t.buttonIcon), white(0.92f * stage(q, 3 + (int)i)));
        return buttons.empty() ? r.right() - m : buttons.front().x - px(12);
    };
    auto fileImage = [&](const RectF& ir, float alpha) {
        if (ID2D1Bitmap1* ic = fileIcon(b.path)) {
            const D2D1_SIZE_F sz = ic->GetSize();
            const float fit = std::min(ir.w / sz.width, ir.h / sz.height);
            d2d->DrawBitmap(ic, D2D1::RectF(ir.cx() - sz.width * fit * 0.5f, ir.cy() - sz.height * fit * 0.5f, ir.cx() + sz.width * fit * 0.5f, ir.cy() + sz.height * fit * 0.5f),
                            alpha, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        } else {
            icon(d2d, IslandIcon::Doc, ir.cx(), ir.cy(), ir.h * 0.7f, white(0.8f * alpha));
        }
    };
    switch (b.kind) {
    case BannerKind::Track: drawMediaPage(d2d, r, q, true); break;
    case BannerKind::Notice: {
        // [A] Как уведомление iOS: значок программы (у сообщений — фото отправителя со значком в углу), заголовок и текст;
        // справа сверху — когда. Ещё уведомления той же программы — красный кружок с числом на значке
        const Notice& n = b.notice;
        if (heroNotes_ && n.id == heroNote_.id) break; // едет в строку списка (drawHeroNotice)
        // Раскрытое (наведением, с полем ответа) — верх на месте баннера: значок и заголовок не сдвигаются, растёт вниз
        const int stage = id / kStageStride;
        const float centerY = stage > 0 ? std::round(px(t.bannerHeight)) * 0.5f : r.h * 0.5f;
        const RectF ir{r.x + m, centerY - is * 0.5f, is, is};
        ID2D1Bitmap1* app = appIcon(n);
        const float fill = t.iconFill; // у плитки Apple — поля сетки (тот же, что у строк списка: баннер → строка без скачка)
        if (drawPhoto(d2d, n, app, ir, fill, a0)) {
            // фото отправителя со значком программы в углу
        } else if (ID2D1Bitmap1* ic = app) {
            const float fs = is * fill;
            d2d->DrawBitmap(ic, D2D1::RectF(ir.cx() - fs * 0.5f, ir.cy() - fs * 0.5f, ir.cx() + fs * 0.5f, ir.cy() + fs * 0.5f), a0,
                            D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
        } else {
            brush_->SetColor(white(0.12f * a0));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(ir.x, ir.y, ir.right(), ir.bottom()), px(t.iconRadius), px(t.iconRadius)), brush_.Get());
            icon(d2d, IslandIcon::Bell, ir.cx(), ir.cy(), is * 0.5f, white(0.8f * a0));
        }
        if (b.count > 1) {
            const std::wstring num = b.count > 99 ? L"99+" : std::to_wstring(b.count);
            const float bh = px(t.badge), bw = std::max(bh, textWidth(num, 10, DWRITE_FONT_WEIGHT_BOLD) + px(8));
            const D2D1_RECT_F br = D2D1::RectF(ir.right() - bw * 0.6f, ir.y - bh * 0.35f, ir.right() - bw * 0.6f + bw, ir.y - bh * 0.35f + bh);
            brush_->SetColor(withAlpha(t.red, a0));
            d2d->FillRoundedRectangle(D2D1::RoundedRect(br, bh * 0.5f, bh * 0.5f), brush_.Get());
            text(d2d, num, br.left, (br.top + br.bottom) * 0.5f - px(10) * 0.62f, bw, 10, DWRITE_FONT_WEIGHT_BOLD, white(a0), true, TextAlign::Center, true);
        }
        const float tx = ir.right() + px(12), timeW = px(48), tw = r.right() - m - tx;
        const bool preview = t.notifyPreview;
        const std::wstring title = !t.notifyPreview || n.title.empty() ? n.app : n.title;
        if (stage > 0) {
            // Раскрытое [A iOS: уведомление, раскрытое долгим нажатием]: шапка — значок, заголовок и под ним программа
            // (серым), справа — когда; текст целиком ниже, во всю ширину карточки от того же поля, что значок (переносы по
            // словам, не больше noticeLines строк, дальше — многоточие); под ним картинка и поле ответа той же ширины.
            // Раньше текст шёл колонкой справа от значка — под значком пустая чёрная полоса [пользователь 16.11]
            const std::wstring appLine = !preview || n.title.empty() || n.title == n.app ? std::wstring() : n.app;
            if (appLine.empty()) {
                Font tf = design().font(t.bannerTitle, scale() * t.sizeScale(), DWRITE_FONT_WEIGHT_SEMI_BOLD);
                text(d2d, title, tx, centerY - tf.lineHeight * 0.5f, tw - timeW - px(4), t.bannerTitle, DWRITE_FONT_WEIGHT_SEMI_BOLD, white(a1));
            } else {
                text(d2d, title, tx, centerY - px(18), tw - timeW - px(4), t.bannerTitle, DWRITE_FONT_WEIGHT_SEMI_BOLD, white(a1));
                text(d2d, appLine, tx, centerY + px(1), tw, t.bannerSubtitle, DWRITE_FONT_WEIGHT_REGULAR, white(t.tertiary * a1), true);
            }
            text(d2d, agoText(n.time), r.right() - m - timeW, centerY - px(17), timeW, t.captionSize, DWRITE_FONT_WEIGHT_REGULAR, white(t.tertiary * a1), false,
                 TextAlign::Trailing);
            const float sc = scale() * t.sizeScale();
            Font f = design().font(t.bannerBody, sc, DWRITE_FONT_WEIGHT_REGULAR);
            const float bodyH = noticeBodyHeight(n);
            const float bx = r.x + m, bw = r.w - 2 * m, by = noticeOpenTop(px(t.bannerHeight), is, px(t.noticeOpenGap));
            if (ComPtr<IDWriteTextLayout> lay = design().layoutRaw(f, noticeFullBody(n), bw, bodyH)) {
                lay->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
                ComPtr<IDWriteInlineObject> dots;
                env_.dev->dwrite->CreateEllipsisTrimmingSign(f.format.Get(), &dots);
                DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_WORD, 0, 0};
                lay->SetTrimming(&trim, dots.Get());
                lay->SetMaxHeight(bodyH + 0.5f);
                // текст сообщения — главное в раскрытом: почти белый, не серый второстепенный, как у баннера
                brush_->SetColor(white(0.92f * a2));
                d2d->DrawTextLayout(D2D1::Point2F(bx, by), lay.Get(), brush_.Get(), D2D1_DRAW_TEXT_OPTIONS_CLIP);
            }
            // Картинка сообщения — крупно под текстом, во всю его ширину [A iOS: раскрытое уведомление с фото]
            if (const float ph = noticePictureHeight(n); ph > 0)
                drawPicture(d2d, n, RectF{bx, by + bodyH + px(t.noticePictureGap), bw, ph}, px(t.noticePictureRadius), a2);
            if (stage >= 2) {
                // Поле ответа [A iOS: ответ в уведомлении] — капсула светлее карточки, подсказка из тоста, справа — стрелка
                // «отправить» цветом акцента (пока пусто — серая)
                const RectF fr = replyFieldRect(r, n);
                const float rr = std::min(px(t.replyRadius), fr.h * 0.5f);
                brush_->SetColor(white(0.14f * a2));
                d2d->FillRoundedRectangle(D2D1::RoundedRect(D2D1::RectF(fr.x, fr.y, fr.right(), fr.bottom()), rr, rr), brush_.Get());
                const float send = fr.h - px(6);
                const RectF sr{fr.right() - px(3) - send, fr.y + px(3), send, send};
                const bool ready = !replyPending_ && !replyInvalid_ && !reply_.empty();
                brush_->SetColor(ready ? withAlpha(env_.cfg->palette().accent, a2) : white(0.18f * a2));
                d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(sr.cx(), sr.cy()), send * 0.5f, send * 0.5f), brush_.Get());
                icon(d2d, IslandIcon::ArrowUp, sr.cx(), sr.cy(), send * 0.5f, white((ready ? 1.0f : 0.5f) * a2));
                const float fx = fr.x + px(12), fw = sr.x - px(6) - fx;
                Font ff = design().font(t.bannerBody, sc, DWRITE_FONT_WEIGHT_REGULAR);
                if (reply_.empty())
                    text(d2d, !preview || n.replyHint.empty() ? lang::tr(L"Ответить") : n.replyHint, fx, fr.cy() - ff.lineHeight * 0.5f, fw, t.bannerBody,
                         DWRITE_FONT_WEIGHT_REGULAR, white(t.tertiary * a2), true);
                TextEdit::Style st;
                st.text = white(a2);
                st.selection = withAlpha(env_.cfg->palette().accent, 0.45f * a2);
                st.caret = withAlpha(env_.cfg->palette().accent, a2);
                st.caretWidth = std::max(1.0f, px(2));
                st.caretTop = fr.cy() - ff.lineHeight * 0.45f;
                st.caretBottom = fr.cy() + ff.lineHeight * 0.45f;
                st.endPad = px(3);
                st.focused = true;
                st.caretOn = replyBlink_.on();
                reply_.draw(d2d, brush_.Get(), ff, RectF{fx, fr.y, fw, fr.h}, st);
            }
            break;
        }
        // Картинка сообщения — миниатюрой справа, текст и время — левее неё [A iOS]
        float thumbW = 0;
        if (pictureBitmap(n)) {
            const float ts = px(t.noticeThumb);
            thumbW = ts + px(10);
            drawPicture(d2d, n, RectF{r.right() - m - ts, centerY - ts * 0.5f, ts, ts}, px(t.noticeThumbRadius), a2);
        }
        const float ctw = tw - thumbW;
        // Обновилось на месте — прежнее тает и уходит вверх, новое проявляется снизу (noticeSwap_, как подписи плеера)
        const float sw = noticeSwapId_ == b.id ? clamp01((float)noticeSwap_.value()) : 1.0f;
        const bool swapping = sw < 0.999f && !noticePrevTitle_.empty();
        const float oa = clamp01(1.0f - sw / t.titleSwapOut), na = swapping ? clamp01((sw - t.titleSwapIn) / (1.0f - t.titleSwapIn)) : 1.0f;
        const float ody = -px(t.titleSwapRise) * sw, ndy = swapping ? px(t.titleSwapRise) * (1 - sw) : 0.0f;
        if (swapping) {
            text(d2d, noticePrevTitle_, tx, centerY - px(18) + ody, ctw - timeW - px(4), t.bannerTitle, DWRITE_FONT_WEIGHT_SEMI_BOLD, white(a1 * oa));
            text(d2d, noticePrevBody_, tx, centerY + px(1) + ody, ctw, t.bannerBody, DWRITE_FONT_WEIGHT_REGULAR, white(t.secondary * a2 * oa), true);
        }
        text(d2d, title, tx, centerY - px(18) + ndy, ctw - timeW - px(4), t.bannerTitle, DWRITE_FONT_WEIGHT_SEMI_BOLD, white(a1 * na));
        text(d2d, agoText(n.time), r.right() - m - thumbW - timeW, centerY - px(17), timeW, t.captionSize, DWRITE_FONT_WEIGHT_REGULAR, white(t.tertiary * a1), false,
             TextAlign::Trailing);
        text(d2d, preview && !n.body.empty() ? noticeOneLine(n.body) : preview ? n.app : lang::tr(L"Новое уведомление"), tx, centerY + px(1) + ndy, ctw, t.bannerBody, DWRITE_FONT_WEIGHT_REGULAR,
             white(t.secondary * a2 * na), true);
        break;
    }
    case BannerKind::Device: {
        const char* glyph=b.source==EventSource::Audio?"speaker.wave.2.fill":b.source==EventSource::Network?"wifi":
                          b.source==EventSource::Gamepad?"gamecontroller.fill":b.source==EventSource::Power?"bolt.fill":
                          b.source==EventSource::Bluetooth?"antenna.radiowaves.left.and.right":"cable.connector";
        const auto color=withAlpha(b.source==EventSource::Power?t.green:t.blue,b.connected?a0:a0*.65f);
        const auto cx=r.x+m+is*.5f;
        brush_->SetColor(white(.1f*a0));
        d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(cx,cy),is*.5f,is*.5f),brush_.Get());
        if(design().hasSymbols() && design().symbolCode(glyph)) symbol(d2d,glyph,cx,cy,is*.48f,color);
        else icon(d2d,b.source==EventSource::Audio?IslandIcon::Speaker:b.source==EventSource::Power?IslandIcon::Bolt:
                  b.source==EventSource::Network?IslandIcon::Globe:IslandIcon::Gear,cx,cy,is*.51f,color);
        const float tx=r.x+m+is+px(12);
        if(!b.text.empty()) twoLines(b.title,b.text,tx,r.right()-m-tx,white(t.secondary*a2));
        else text(d2d,b.title,tx,cy-px(10),r.right()-m-tx,t.bannerTitle,DWRITE_FONT_WEIGHT_SEMI_BOLD,white(a1));
        break;
    }
    case BannerKind::Download: {
        const RectF ir{r.x + m, cy - is * 0.5f, is, is};
        fileImage(ir, a0);
        const float right = buttonIcons(IslandIcon::Folder, IslandIcon::Tray);
        const float tx = ir.right() + px(12);
        twoLines(b.text, lang::tr(L"Загрузка завершена") + L" · " + sizeText(b.bytes), tx, right - tx, white(t.secondary * a2));
        break;
    }
    case BannerKind::Screenshot: {
        // Миниатюра — высотой со значок баннера (поле margin со всех сторон), 16:10 (обрезка по краям): в баннере cardWidth
        // при 16:9 подпись «Сохранён в «Снимки экрана»» уходила в многоточие
        const float th = r.h - 2 * m, tw = th * 1.6f;
        const RectF tr{r.x + m, m, tw, th};
        const float rr = px(t.shotThumbRadius);
        // Углы — «непрерывные», как у обложек (art) и самой карточки
        ComPtr<ID2D1PathGeometry> clip =
            shotBitmap_ ? makeContinuousRect(env_.dev->d2dFactory.Get(), D2D1::RectF(tr.x, tr.y, tr.right(), tr.bottom()), rr, env_.cfg->theme().cornerExponent)
                        : nullptr;
        if (clip) {
            const D2D1_SIZE_F sz = shotBitmap_->GetSize();
            const float fit = std::max(tw / sz.width, th / sz.height);
            d2d->PushLayer(D2D1::LayerParameters1(D2D1::InfiniteRect(), clip.Get()), nullptr);
            d2d->DrawBitmap(shotBitmap_.Get(), D2D1::RectF(tr.cx() - sz.width * fit * 0.5f, tr.cy() - sz.height * fit * 0.5f, tr.cx() + sz.width * fit * 0.5f,
                                                           tr.cy() + sz.height * fit * 0.5f),
                            a0, D2D1_INTERPOLATION_MODE_HIGH_QUALITY_CUBIC);
            d2d->PopLayer();
            brush_->SetColor(white(0.18f * a0));
            d2d->DrawGeometry(clip.Get(), brush_.Get(), 1);
        } else {
            art(d2d, nullptr, tr, rr, a0, IslandIcon::Camera);
        }
        const bool video = shotIsVideo(b);
        const float right = video ? buttonIcons(IslandIcon::Folder, IslandIcon::Tray) : buttonIcons(IslandIcon::TextScan, IslandIcon::More);
        const float tx = tr.right() + px(12);
        // Свой снимок — куда сохранён (подпись уже на языке интерфейса), снимок «Ножниц» — в буфере обмена
        twoLines(lang::tr(video ? L"Запись экрана" : L"Снимок экрана"), shotWhere_.empty() ? lang::tr(L"Скопирован в буфер обмена") : shotWhere_, tx,
                 right - tx, white(t.secondary * a2), false);
        break;
    }
    case BannerKind::Charging:
    case BannerKind::LowBattery: {
        // [A iOS: «Зарядка» в острове] слева — что случилось, справа — процент и батарейка цветом (зелёная — заряжается,
        // красная — мало); ширина — chargeFit. Батарейка рисуется от −0.86 до +0.88 половины размера — справа ровно на поле
        const bool charging = b.kind == BannerKind::Charging;
        const Color c = charging ? t.green : t.red;
        const float bs = px(t.chargeBattery), bx = r.right() - m - bs * 0.44f;
        icon(d2d, IslandIcon::Battery, bx, cy, bs, withAlpha(c, a1), b.level);
        wchar_t pct[16];
        swprintf_s(pct, L"%d %%", (int)std::lround(b.level * 100));
        const float pr = bx - bs * 0.43f - px(6), pw = px(60);
        // Подписи — как у остальных капсул (capsuleText полужирным)
        text(d2d, pct, pr - pw, cy - px(t.capsuleText) * 0.62f, pw, t.capsuleText, DWRITE_FONT_WEIGHT_SEMI_BOLD, withAlpha(c, a1), true, TextAlign::Trailing, true);
        text(d2d, charging ? lang::tr(L"Зарядка") : lang::tr(L"Низкий заряд"), r.x + m, cy - px(t.capsuleText) * 0.62f, pr - pw - (r.x + m), t.capsuleText,
             DWRITE_FONT_WEIGHT_SEMI_BOLD, white(a0), false);
        break;
    }
    case BannerKind::TimerDone: {
        // Оранжевый таймера (timerOrange) — тот же, что у идущего таймера: дозвенел — цвет не меняется
        icon(d2d, IslandIcon::Timer, r.x + m + is * 0.5f, cy, is * 0.75f, withAlpha(t.timerOrange, a0));
        const float tx = r.x + m + is + px(12);
        twoLines(b.text, b.title, tx, r.right() - m - tx, withAlpha(t.timerOrange, 0.9f * a2));
        break;
    }
    case BannerKind::Shelf: {
        // Как «Положить на полку» (drawDrop): значок на круглом стекле в центре торца, подписи — сразу за ним
        const RectF g = bannerLead(r);
        icon(d2d, IslandIcon::Tray, g.cx(), g.cy(), g.w * 0.5f, white(stage(q, 1)));
        const float tx = g.right() + px(t.textGap);
        twoLines(lang::tr(L"Полка"), b.text, tx, r.right() - m - tx, white(t.secondary * a2));
        break;
    }
    }
}

} // namespace tahoe
