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
