#include "design/Design.h"
#include "core/Lang.h"
#include "core/Config.h"
#include "core/Json.h"
#include "core/Log.h"
#include "render/Device.h"
#include "render/Draw2D.h"

namespace tahoe {

namespace {
Design g_design;

// Трекинг SF Pro по умолчанию (pt) — таблица Apple «SF Pro tracking values»; theme.json может заменить
const std::pair<float, float> kTracking[] = {
    {6.f, 0.24f},   {7.f, 0.23f},   {8.f, 0.21f},   {9.f, 0.17f},   {10.f, 0.12f},  {11.f, 0.06f},  {12.f, 0.0f},
    {13.f, -0.08f}, {14.f, -0.15f}, {15.f, -0.23f}, {16.f, -0.31f}, {17.f, -0.43f}, {18.f, -0.44f}, {19.f, -0.45f},
    {20.f, -0.45f}, {21.f, -0.36f}, {22.f, -0.26f}, {23.f, -0.10f}, {24.f, 0.07f},  {25.f, 0.15f},  {26.f, 0.22f},
    {28.f, 0.38f},  {30.f, 0.40f},  {80.f, 0.0f}};

DWRITE_TEXT_ALIGNMENT toDw(TextAlign a) {
    return a == TextAlign::Center ? DWRITE_TEXT_ALIGNMENT_CENTER
         : a == TextAlign::Trailing ? DWRITE_TEXT_ALIGNMENT_TRAILING
         : DWRITE_TEXT_ALIGNMENT_LEADING;
}
} // namespace

Design& design() { return g_design; }

float Design::appleTracking(float sizePt) {
    const auto& custom = g_design.cfg_ ? g_design.cfg_->theme().typography.trackingTable : std::vector<std::pair<float, float>>{};
    auto lookup = [sizePt](const std::pair<float, float>* t, size_t n) {
        if (n == 0) return 0.0f;
        if (sizePt <= t[0].first) return t[0].second;
        for (size_t i = 1; i < n; ++i) {
            if (sizePt <= t[i].first) {
                float k = (sizePt - t[i - 1].first) / (t[i].first - t[i - 1].first);
                return t[i - 1].second + (t[i].second - t[i - 1].second) * k;
            }
        }
        return t[n - 1].second;
    };
    if (!custom.empty()) return lookup(custom.data(), custom.size());
    return lookup(kTracking, std::size(kTracking));
}

void Design::init(Device* dev, const Config* cfg) {
    dev_ = dev;
    cfg_ = cfg;
    reload();
}

void Design::reload() {
    if (!dev_ || !cfg_) return;
    const auto& ty = cfg_->theme().typography;
    auto* dw = dev_->dwrite.Get();
    textFamily_ = pickFontFamily(dw, ty.textFamilies);
    displayFamily_ = pickFontFamily(dw, ty.displayFamilies);
    symbolFamily_ = pickFontFamily(dw, ty.symbolFamilies);
    formats_.clear();
    faces_.clear();
    glyphs_.clear();

    if (symbols_.empty()) {
        bool ok = false;
        std::string text = readFileUtf8(cfg_->dir() + L"\\sfsymbols.json", &ok);
        Json map = ok ? Json::parse(text) : Json();
        for (auto& [name, code] : map.fields()) {
            UINT32 c = (UINT32)std::strtoul(code.str().c_str(), nullptr, 16);
            if (c) symbols_[name] = c;
        }
    }
    // Переменный SF Pro (оси wght/opsz/wdth) — системный шрифт macOS 26
    variable_ = false;
    if (ty.variable) {
        variableFamily_ = pickFontFamily(dw, ty.variableFamilies);
        IDWriteFontCollection* fonts = appFontCollection(dw);
        UINT32 index = 0;
        BOOL exists = FALSE;
        ComPtr<IDWriteFontFamily> fam;
        ComPtr<IDWriteFont> font;
        ComPtr<IDWriteFontFace> face;
        ComPtr<IDWriteFontFace5> face5;
        if (fonts && SUCCEEDED(fonts->FindFamilyName(variableFamily_.c_str(), &index, &exists)) && exists &&
            SUCCEEDED(fonts->GetFontFamily(index, &fam)) &&
            SUCCEEDED(fam->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &font)) &&
            SUCCEEDED(font->CreateFontFace(&face)) && SUCCEEDED(face.As(&face5)))
            variable_ = face5->HasVariations() != FALSE;
    }
    // Символы есть только в шрифте Apple с кодами U+100000+
    symbolsOk_ = !symbols_.empty() && fontHasChar(dw, symbolFamily_, 0x100647);
    applyRendering();
    TLOG("design: variable=%s(%d) text=%s display=%s symbols=%s (%zu, ok=%d)", narrow(variableFamily_).c_str(), variable_,
         narrow(textFamily_).c_str(), narrow(displayFamily_).c_str(), narrow(symbolFamily_).c_str(), symbols_.size(), symbolsOk_);
}

float Design::variableWeight(DWRITE_FONT_WEIGHT w) {
    // Ось wght SF Pro не совпадает с CSS-шкалой: именованные начертания из таблицы fvar
    static const std::pair<float, float> map[] = {{100.f, 30.925f}, {200.f, 110.725f}, {300.f, 274.315f},
                                                  {400.f, 400.f},   {500.f, 510.f},    {600.f, 590.f},
                                                  {700.f, 700.f},   {800.f, 860.f},    {900.f, 1000.f}};
    float v = (float)w;
    if (v <= map[0].first) return map[0].second;
    for (size_t i = 1; i < std::size(map); ++i)
        if (v <= map[i].first) {
            float k = (v - map[i - 1].first) / (map[i].first - map[i - 1].first);
            return map[i - 1].second + (map[i].second - map[i - 1].second) * k;
        }
    return map[std::size(map) - 1].second;
}

void Design::applyRendering() {
    const auto& ty = cfg_->theme().typography;
    setRendering(ty.gamma, ty.enhancedContrast);
}

void Design::setRendering(float gamma, float enhancedContrast) {
    const auto& ty = cfg_->theme().typography;
    ComPtr<IDWriteFactory3> dw3;
    if (FAILED(dev_->dwrite.As(&dw3))) return;
    ComPtr<IDWriteRenderingParams3> params;
    HRESULT hr = dw3->CreateCustomRenderingParams(std::clamp(gamma, 1.0f, 3.0f), std::max(0.0f, enhancedContrast),
                                                  std::max(0.0f, enhancedContrast), 0.0f, DWRITE_PIXEL_GEOMETRY_FLAT,
                                                  DWRITE_RENDERING_MODE1_NATURAL_SYMMETRIC,
                                                  ty.gridFit ? DWRITE_GRID_FIT_MODE_ENABLED : DWRITE_GRID_FIT_MODE_DISABLED,
                                                  &params);
    if (SUCCEEDED(hr)) dev_->d2d->SetTextRenderingParams(params.Get());
}

std::wstring Design::family(float sizePt) const {
    return sizePt >= cfg_->theme().typography.displayFrom ? displayFamily_ : textFamily_;
}

Font Design::font(float sizePt, float scale, DWRITE_FONT_WEIGHT weight, TextAlign align) {
    Font f;
    f.size = sizePt * scale;
    f.lineHeight = std::ceil(sizePt * 1.2f) * scale;
    f.tracking = cfg_->theme().typography.tracking ? appleTracking(sizePt) * scale : 0.0f;
    // Язык — в ключе: от него зависят перенос строк и подбор начертаний DirectWrite
    // Семейство (Text / Display) и оптический размер зависят от кегля в pt, а не от размера в px: 11 pt на мониторе 200 % и
    // 22 pt на 100 % — одни и те же 22 px, но разные начертания. Без них в ключе формат доставался тому, кто спросил
    // первым, и крупный текст мог рисоваться начертанием мелкого (два монитора с разным масштабом, текст при анимации)
    const auto& typo = cfg_->theme().typography;
    const uint64_t optical = (uint64_t)std::lround(std::clamp(sizePt, typo.opticalSizeMin, typo.opticalSizeMax) * 4.0f) & 0x3FF;
    const uint64_t display = sizePt >= typo.displayFrom ? 1 : 0;
    uint64_t key = ((uint64_t)(uint32_t)std::lround(f.size * 64) << 20) | ((uint64_t)weight << 4) | (uint64_t)align | (optical << 40) |
                   (display << 50) | ((uint64_t)(lang::en() ? 1 : 0) << 62);
    auto it = formats_.find(key);
    if (it == formats_.end()) {
        ComPtr<IDWriteTextFormat> fmt;
        if (variable_) {
            // Как в macOS 26: переменный SF Pro, оптический размер = кегль (в пределах оси), толщина — ось wght
            const auto& ty = cfg_->theme().typography;
            DWRITE_FONT_AXIS_VALUE axes[] = {
                {DWRITE_FONT_AXIS_TAG_WEIGHT, variableWeight(weight)},
                {DWRITE_FONT_AXIS_TAG_OPTICAL_SIZE, std::clamp(sizePt, ty.opticalSizeMin, ty.opticalSizeMax)},
                {DWRITE_FONT_AXIS_TAG_WIDTH, 100.0f}};
            ComPtr<IDWriteTextFormat3> fmt3;
            ComPtr<IDWriteFactory6> dw6;
            if (SUCCEEDED(dev_->dwrite.As(&dw6)) &&
                SUCCEEDED(dw6->CreateTextFormat(variableFamily_.c_str(), appFontCollection(dev_->dwrite.Get()), axes, (UINT32)std::size(axes), f.size,
                                                lang::localeName(), &fmt3)))
                fmt = fmt3;
        }
        std::wstring fam = family(sizePt);
        if (!fmt)
            dev_->dwrite->CreateTextFormat(fam.c_str(), appFontCollection(dev_->dwrite.Get()), weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, f.size,
                                           lang::localeName(), &fmt);
        if (fmt) {
            fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
            fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
            fmt->SetTextAlignment(toDw(align));
        }
        it = formats_.emplace(key, fmt).first;
    }
    f.format = it->second;
    return f;
}

Font Design::font(TextStyle style, float scale, TextAlign align) {
    const auto& s = cfg_->theme().typography.styles[(int)style];
    return font(style, scale, (DWRITE_FONT_WEIGHT)s.weight, align);
}

Font Design::font(TextStyle style, float scale, DWRITE_FONT_WEIGHT weight, TextAlign align) {
    const auto& s = cfg_->theme().typography.styles[(int)style];
    Font f = font(s.size, scale, weight, align);
    f.lineHeight = s.lineHeight * scale;
    return f;
}

ComPtr<IDWriteTextLayout> Design::layout(const Font& f, std::wstring_view text, float maxWidth, float height) {
    // Строки интерфейса — на языке TahoeShell: есть в таблице перевода — выходят по-английски (core/Lang.h)
    if (lang::en()) {
        const std::wstring t = lang::tr(text);
        return layoutRaw(f, t, maxWidth, height);
    }
    return layoutRaw(f, text, maxWidth, height);
}

ComPtr<IDWriteTextLayout> Design::layoutRaw(const Font& f, std::wstring_view text, float maxWidth, float height) {
    ComPtr<IDWriteTextLayout> lay;
    if (!f.format) return lay;
    dev_->dwrite->CreateTextLayout(text.data(), (UINT32)text.size(), f.format.Get(), std::max(1.0f, maxWidth),
                                   std::max(1.0f, height), &lay);
    if (lay && f.tracking != 0) {
        ComPtr<IDWriteTextLayout1> lay1;
        if (SUCCEEDED(lay.As(&lay1))) lay1->SetCharacterSpacing(0, f.tracking, 0, DWRITE_TEXT_RANGE{0, (UINT32)text.size()});
    }
    return lay;
}

float Design::measure(const Font& f, std::wstring_view text) {
    auto lay = layout(f, text, 100000, f.lineHeight);
    if (!lay) return 0;
    DWRITE_TEXT_METRICS m{};
    lay->GetMetrics(&m);
    // Хвостовой трекинг после последней буквы не считаем — у Apple он не входит в ширину строки
    return m.widthIncludingTrailingWhitespace - f.tracking;
}

float Design::measureRaw(const Font& f, std::wstring_view text) {
    auto lay = layoutRaw(f, text, 100000, f.lineHeight);
    if (!lay) return 0;
    DWRITE_TEXT_METRICS m{};
    lay->GetMetrics(&m);
    // Хвостовой трекинг после последней буквы не считаем — у Apple он не входит в ширину строки
    return m.widthIncludingTrailingWhitespace - f.tracking;
}

float Design::capCenter(const Font& f, float boxHeight) {
    auto lay = layout(f, L"H", 1000, boxHeight);
    if (!lay) return boxHeight * 0.5f;
    DWRITE_LINE_METRICS lm{};
    UINT32 lines = 0;
    lay->GetLineMetrics(&lm, 1, &lines);
    DWRITE_TEXT_METRICS tm{};
    lay->GetMetrics(&tm);
    // Высота заглавных — из метрик шрифта формата
    float cap = f.size * 0.7f;
    ComPtr<IDWriteFontCollection> fonts;
    f.format->GetFontCollection(&fonts);
    WCHAR name[128] = {};
    f.format->GetFontFamilyName(name, (UINT32)std::size(name));
    UINT32 index = 0;
    BOOL exists = FALSE;
    ComPtr<IDWriteFontFamily> fam;
    ComPtr<IDWriteFont> font;
    if (fonts && SUCCEEDED(fonts->FindFamilyName(name, &index, &exists)) && exists && SUCCEEDED(fonts->GetFontFamily(index, &fam)) &&
        SUCCEEDED(fam->GetFirstMatchingFont(f.format->GetFontWeight(), DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &font))) {
        DWRITE_FONT_METRICS fm{};
        font->GetMetrics(&fm);
        cap = f.size * fm.capHeight / fm.designUnitsPerEm;
    }
    return tm.top + lm.baseline - cap * 0.5f;
}

void Design::drawText(ID2D1DeviceContext* d2d, const Font& f, std::wstring_view text, D2D1_RECT_F rect, ID2D1Brush* brush,
                      bool ellipsis) {
    drawTextAs(d2d, f, text, rect, brush, ellipsis, false);
}

void Design::drawTextRaw(ID2D1DeviceContext* d2d, const Font& f, std::wstring_view text, D2D1_RECT_F rect, ID2D1Brush* brush,
                         bool ellipsis) {
    drawTextAs(d2d, f, text, rect, brush, ellipsis, true);
}

void Design::drawTextAs(ID2D1DeviceContext* d2d, const Font& f, std::wstring_view text, D2D1_RECT_F rect, ID2D1Brush* brush,
                        bool ellipsis, bool raw) {
    if (text.empty()) return;
    float w = rect.right - rect.left, h = rect.bottom - rect.top;
    // Хвостовой трекинг смещал бы центр/правый край — расширяем рамку на него
    if (f.format && f.format->GetTextAlignment() != DWRITE_TEXT_ALIGNMENT_LEADING) w += f.tracking;
    auto lay = raw ? layoutRaw(f, text, w, h) : layout(f, text, w, h);
    if (!lay) return;
    if (ellipsis) {
        ComPtr<IDWriteInlineObject> dots;
        dev_->dwrite->CreateEllipsisTrimmingSign(f.format.Get(), &dots);
        DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
        lay->SetTrimming(&trim, dots.Get());
    }
    d2d->DrawTextLayout(D2D1::Point2F(rect.left, rect.top), lay.Get(), brush, D2D1_DRAW_TEXT_OPTIONS_NONE);
}

UINT32 Design::symbolCode(std::string_view name) const {
    auto it = symbols_.find(std::string(name));
    return it == symbols_.end() ? 0 : it->second;
}

IDWriteFontFace* Design::symbolFace(DWRITE_FONT_WEIGHT weight) {
    auto it = faces_.find((int)weight);
    if (it != faces_.end()) return it->second.Get();
    ComPtr<IDWriteFontFace> face;
    IDWriteFontCollection* fonts = appFontCollection(dev_->dwrite.Get());
    UINT32 index = 0;
    BOOL exists = FALSE;
    if (fonts && SUCCEEDED(fonts->FindFamilyName(symbolFamily_.c_str(), &index, &exists)) && exists) {
        ComPtr<IDWriteFontFamily> fam;
        ComPtr<IDWriteFont> font;
        if (SUCCEEDED(fonts->GetFontFamily(index, &fam)) &&
            SUCCEEDED(fam->GetFirstMatchingFont(weight, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &font)))
            font->CreateFontFace(&face);
    }
    faces_[(int)weight] = face;
    return face.Get();
}

const Design::Glyph& Design::glyph(UINT32 code, DWRITE_FONT_WEIGHT weight) {
    uint64_t key = ((uint64_t)weight << 32) | code;
    auto it = glyphs_.find(key);
    if (it != glyphs_.end()) return it->second;
    Glyph g;
    if (IDWriteFontFace* face = symbolFace(weight)) {
        UINT16 idx = 0;
        if (SUCCEEDED(face->GetGlyphIndices(&code, 1, &idx)) && idx) {
            DWRITE_FONT_METRICS fm{};
            face->GetMetrics(&fm);
            DWRITE_GLYPH_METRICS gm{};
            face->GetDesignGlyphMetrics(&idx, 1, &gm, FALSE);
            float u = 1.0f / fm.designUnitsPerEm;
            g.index = idx;
            g.advance = gm.advanceWidth * u;
            g.inkLeft = gm.leftSideBearing * u;
            g.inkRight = ((float)gm.advanceWidth - gm.rightSideBearing) * u;
            g.inkTop = ((float)gm.verticalOriginY - gm.topSideBearing) * u;
            g.inkBottom = ((float)gm.verticalOriginY - ((float)gm.advanceHeight - gm.bottomSideBearing)) * u;
            g.ok = true;
        }
    }
    return glyphs_.emplace(key, g).first->second;
}

void Design::drawSymbol(ID2D1DeviceContext* d2d, std::string_view name, D2D1_POINT_2F center, float sizePx, ID2D1Brush* brush,
                        DWRITE_FONT_WEIGHT weight, bool byAdvance) {
    drawSymbol(d2d, symbolCode(name), center, sizePx, brush, weight, byAdvance);
}

void Design::drawSymbol(ID2D1DeviceContext* d2d, UINT32 code, D2D1_POINT_2F center, float sizePx, ID2D1Brush* brush,
                        DWRITE_FONT_WEIGHT weight, bool byAdvance) {
    if (!code || !symbolsOk_) return;
    const Glyph& g = glyph(code, weight);
    IDWriteFontFace* face = symbolFace(weight);
    if (!g.ok || !face) return;
    // Центр «чернил» глифа (или середина его ширины — оптический центр Apple) — в заданную точку
    float ox = center.x - (byAdvance ? g.advance : g.inkLeft + g.inkRight) * 0.5f * sizePx;
    float oy = center.y + (g.inkTop + g.inkBottom) * 0.5f * sizePx;
    DWRITE_GLYPH_RUN run{};
    run.fontFace = face;
    run.fontEmSize = sizePx;
    run.glyphCount = 1;
    run.glyphIndices = &g.index;
    FLOAT adv = g.advance * sizePx;
    run.glyphAdvances = &adv;
    d2d->DrawGlyphRun(D2D1::Point2F(ox, oy), &run, brush, DWRITE_MEASURING_MODE_NATURAL);
}

D2D1_RECT_F Design::symbolInk(std::string_view name, D2D1_POINT_2F center, float sizePx, DWRITE_FONT_WEIGHT weight, bool byAdvance) {
    UINT32 code = symbolCode(name);
    if (!code || !symbolsOk_) return {center.x, center.y, center.x, center.y};
    const Glyph& g = glyph(code, weight);
    // Как в drawSymbol: начало глифа и базовая линия
    const float ox = center.x - (byAdvance ? g.advance : g.inkLeft + g.inkRight) * 0.5f * sizePx;
    const float oy = center.y + (g.inkTop + g.inkBottom) * 0.5f * sizePx;
    return {ox + g.inkLeft * sizePx, oy - g.inkTop * sizePx, ox + g.inkRight * sizePx, oy - g.inkBottom * sizePx};
}

D2D1_SIZE_F Design::symbolSize(std::string_view name, float sizePx, DWRITE_FONT_WEIGHT weight) {
    UINT32 code = symbolCode(name);
    if (!code || !symbolsOk_) return {0, 0};
    const Glyph& g = glyph(code, weight);
    return {(g.inkRight - g.inkLeft) * sizePx, (g.inkTop - g.inkBottom) * sizePx};
}

} // namespace tahoe
