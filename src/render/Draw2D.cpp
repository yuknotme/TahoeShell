#include "render/Draw2D.h"

namespace tahoe {

ComPtr<ID2D1PathGeometry> makeSquircle(ID2D1Factory1* factory, float size, float exponent) {
    ComPtr<ID2D1PathGeometry> geo;
    if (FAILED(factory->CreatePathGeometry(&geo))) return geo;
    ComPtr<ID2D1GeometrySink> sink;
    geo->Open(&sink);
    const int steps = 128;
    const float r = size * 0.5f;
    for (int i = 0; i < steps; ++i) {
        double t = (double)i / steps * 2.0 * kPi;
        double c = std::cos(t), s = std::sin(t);
        float x = (float)(r + r * std::copysign(std::pow(std::abs(c), 2.0 / exponent), c));
        float y = (float)(r + r * std::copysign(std::pow(std::abs(s), 2.0 / exponent), s));
        if (i == 0) sink->BeginFigure(D2D1::Point2F(x, y), D2D1_FIGURE_BEGIN_FILLED);
        else sink->AddLine(D2D1::Point2F(x, y));
    }
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    return geo;
}

ComPtr<ID2D1PathGeometry> makeContinuousRect(ID2D1Factory1* factory, D2D1_RECT_F r, float radius, float exponent, int corners) {
    ComPtr<ID2D1PathGeometry> geo;
    if (FAILED(factory->CreatePathGeometry(&geo))) return geo;
    ComPtr<ID2D1GeometrySink> sink;
    geo->Open(&sink);
    const float rad = std::max(0.0f, std::min(radius, std::min(r.right - r.left, r.bottom - r.top) * 0.5f));
    const double e = 2.0 / std::max(1.0f, exponent);
    const int steps = 16;
    // Углы по часовой стрелке: центр скругления и направления осей (dx, dy — от центра к краям)
    struct Corner { float cx, cy, sx, sy; double a0; int bit; };
    const Corner cs[4] = {{r.left + rad, r.top + rad, -1, -1, kPi, 1},
                          {r.right - rad, r.top + rad, 1, -1, kPi * 1.5, 2},
                          {r.right - rad, r.bottom - rad, 1, 1, 0, 4},
                          {r.left + rad, r.bottom - rad, -1, 1, kPi * 0.5, 8}};
    const D2D1_POINT_2F sharp[4] = {{r.left, r.top}, {r.right, r.top}, {r.right, r.bottom}, {r.left, r.bottom}};
    bool begun = false;
    for (int k = 0; k < 4; ++k) {
        const Corner& c = cs[k];
        if (!(corners & c.bit) || rad <= 0.01f) {
            if (!begun) sink->BeginFigure(sharp[k], D2D1_FIGURE_BEGIN_FILLED), begun = true;
            else sink->AddLine(sharp[k]);
            continue;
        }
        for (int i = 0; i <= steps; ++i) {
            // Четверть суперэллипса: |x|^n + |y|^n = rad^n
            const double t = (double)i / steps * kPi * 0.5;
            const double u = c.a0 + t;
            const double cu = std::cos(u), su = std::sin(u);
            const float x = c.cx + (float)(rad * std::copysign(std::pow(std::abs(cu), e), cu));
            const float y = c.cy + (float)(rad * std::copysign(std::pow(std::abs(su), e), su));
            const D2D1_POINT_2F p{x, y};
            if (!begun) sink->BeginFigure(p, D2D1_FIGURE_BEGIN_FILLED), begun = true;
            else sink->AddLine(p);
        }
    }
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    return geo;
}

void drawBluetoothRune(ID2D1DeviceContext* d2d, ID2D1Factory1* factory, ID2D1Brush* brush, float cx, float cy, float sizePx) {
    const float h = sizePx * 0.92f, w = h * 0.5f, sw = sizePx * 0.105f;
    const float t = cy - h / 2, b = cy + h / 2, l = cx - w / 2, r = cx + w / 2;
    ComPtr<ID2D1PathGeometry> geo;
    factory->CreatePathGeometry(&geo);
    ComPtr<ID2D1GeometrySink> sink;
    geo->Open(&sink);
    sink->BeginFigure(D2D1::Point2F(l, t + h * 0.25f), D2D1_FIGURE_BEGIN_HOLLOW);
    D2D1_POINT_2F pts[] = {{r, b - h * 0.25f}, {cx, b}, {cx, t}, {r, t + h * 0.25f}, {l, b - h * 0.25f}};
    sink->AddLines(pts, (UINT32)std::size(pts));
    sink->EndFigure(D2D1_FIGURE_END_OPEN);
    sink->Close();
    ComPtr<ID2D1StrokeStyle> style;
    factory->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND),
                               nullptr, 0, &style);
    d2d->DrawGeometry(geo.Get(), brush, sw, style.Get());
}

std::wstring pickFontFamily(IDWriteFactory* dw, const std::vector<std::wstring>& families) {
    ComPtr<IDWriteFontCollection> fonts;
    dw->GetSystemFontCollection(&fonts);
    for (auto& f : families) {
        UINT32 index = 0;
        BOOL exists = FALSE;
        if (fonts && SUCCEEDED(fonts->FindFamilyName(f.c_str(), &index, &exists)) && exists) return f;
    }
    return L"Segoe UI";
}

bool fontHasChar(IDWriteFactory* dw, const std::wstring& family, UINT32 ch) {
    ComPtr<IDWriteFontCollection> fonts;
    dw->GetSystemFontCollection(&fonts);
    UINT32 index = 0;
    BOOL exists = FALSE;
    if (!fonts || FAILED(fonts->FindFamilyName(family.c_str(), &index, &exists)) || !exists) return false;
    ComPtr<IDWriteFontFamily> fam;
    ComPtr<IDWriteFont> font;
    if (FAILED(fonts->GetFontFamily(index, &fam)) ||
        FAILED(fam->GetFirstMatchingFont(DWRITE_FONT_WEIGHT_REGULAR, DWRITE_FONT_STRETCH_NORMAL, DWRITE_FONT_STYLE_NORMAL, &font)))
        return false;
    BOOL has = FALSE;
    font->HasCharacter(ch, &has);
    return has != FALSE;
}

ComPtr<IDWriteTextFormat> makeTextFormat(IDWriteFactory* dw, const std::vector<std::wstring>& families, float sizePx,
                                         DWRITE_FONT_WEIGHT weight) {
    ComPtr<IDWriteTextFormat> fmt;
    std::wstring family = pickFontFamily(dw, families);
    dw->CreateTextFormat(family.c_str(), nullptr, weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sizePx,
                         L"ru-ru", &fmt);
    if (fmt) {
        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
    return fmt;
}

} // namespace tahoe
