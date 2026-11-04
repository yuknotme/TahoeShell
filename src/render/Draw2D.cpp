#include "render/Draw2D.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "core/Paths.h"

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
    // Как было: один радиус — не больше половины меньшей стороны, и у части углов тоже
    radius = std::max(0.0f, std::min(radius, std::min(r.right - r.left, r.bottom - r.top) * 0.5f));
    const float radii[4] = {corners & 1 ? radius : 0, corners & 2 ? radius : 0, corners & 4 ? radius : 0, corners & 8 ? radius : 0};
    return makeContinuousRect(factory, r, radii, exponent);
}

ComPtr<ID2D1PathGeometry> makeContinuousRect(ID2D1Factory1* factory, D2D1_RECT_F r, const float radii[4], float exponent) {
    ComPtr<ID2D1PathGeometry> geo;
    if (FAILED(factory->CreatePathGeometry(&geo))) return geo;
    ComPtr<ID2D1GeometrySink> sink;
    geo->Open(&sink);
    // У каждого угла свой радиус; соседние вместе — не больше стороны (у одинаковых — не больше половины меньшей стороны)
    const float w = r.right - r.left, h = r.bottom - r.top;
    float rad[4];
    for (int k = 0; k < 4; ++k) rad[k] = std::max(0.0f, std::min(radii[k], std::min(w, h)));
    auto fitPair = [](float& a, float& b, float side) {
        if (a + b > side && a + b > 0) {
            const float k = side / (a + b);
            a *= k, b *= k;
        }
    };
    fitPair(rad[0], rad[1], w), fitPair(rad[3], rad[2], w), fitPair(rad[0], rad[3], h), fitPair(rad[1], rad[2], h);
    const double e = 2.0 / std::max(1.0f, exponent);
    const int steps = 16;
    // Углы по часовой стрелке: центр скругления и направления осей (dx, dy — от центра к краям)
    struct Corner { float cx, cy, sx, sy; double a0; };
    const Corner cs[4] = {{r.left + rad[0], r.top + rad[0], -1, -1, kPi},
                          {r.right - rad[1], r.top + rad[1], 1, -1, kPi * 1.5},
                          {r.right - rad[2], r.bottom - rad[2], 1, 1, 0},
                          {r.left + rad[3], r.bottom - rad[3], -1, 1, kPi * 0.5}};
    const D2D1_POINT_2F sharp[4] = {{r.left, r.top}, {r.right, r.top}, {r.right, r.bottom}, {r.left, r.bottom}};
    bool begun = false;
    for (int k = 0; k < 4; ++k) {
        const Corner& c = cs[k];
        if (rad[k] <= 0.01f) {
            if (!begun) sink->BeginFigure(sharp[k], D2D1_FIGURE_BEGIN_FILLED), begun = true;
            else sink->AddLine(sharp[k]);
            continue;
        }
        for (int i = 0; i <= steps; ++i) {
            // Четверть суперэллипса: |x|^n + |y|^n = rad^n
            const double t = (double)i / steps * kPi * 0.5;
            const double u = c.a0 + t;
            const double cu = std::cos(u), su = std::sin(u);
            const float x = c.cx + (float)(rad[k] * std::copysign(std::pow(std::abs(cu), e), cu));
            const float y = c.cy + (float)(rad[k] * std::copysign(std::pow(std::abs(su), e), su));
            const D2D1_POINT_2F p{x, y};
            if (!begun) sink->BeginFigure(p, D2D1_FIGURE_BEGIN_FILLED), begun = true;
            else sink->AddLine(p);
        }
    }
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    return geo;
}

D2D1_ROUNDED_RECT glassKnobShape(D2D1_POINT_2F c, float knobW, float knobH, float g, const GlassKnobStyle& s) {
    g = std::clamp(g, 0.0f, 1.0f);
    const float w = knobW + (s.width - knobW) * g, h = knobH + (s.height - knobH) * g;
    const float r0 = std::min(knobW, knobH) / 2; // таблетка — капсула (и вертикальная тоже)
    const float r = r0 + (s.radius - r0) * g;
    return D2D1::RoundedRect(D2D1::RectF(c.x - w / 2, c.y - h / 2, c.x + w / 2, c.y + h / 2), r, r);
}

void drawGlassKnob(ID2D1DeviceContext* d2d, D2D1_POINT_2F c, float knobW, float knobH, float g, float a, const GlassKnobStyle& s,
                   D2D1_COLOR_F knob, ID2D1SolidColorBrush* brush) {
    g = std::clamp(g, 0.0f, 1.0f);
    const D2D1_ROUNDED_RECT shape = glassKnobShape(c, knobW, knobH, g, s);
    const float gw = shape.rect.right - shape.rect.left;
    if (g > 0.001f && s.glow.a > 0) {
        // Свечение вокруг стекла [M] s8 #462: +9 к фону на 3–4 px под нижней кромкой, по бокам слабее, сверху нет — кольца
        // по 1 px снаружи формы (внутрь не попадает), сдвинутые вниз на glowDy, к краю бледнее
        for (int i = 1; i <= 4; ++i) {
            D2D1_ROUNDED_RECT r = shape;
            const float e = (float)i - 0.5f;
            r.rect.left -= e, r.rect.right += e, r.rect.top -= e, r.rect.bottom += e;
            r.radiusX = r.radiusY = shape.radiusX + e;
            const float k = i < 4 ? 1.0f : 0.6f;
            ComPtr<ID2D1GradientStopCollection> coll;
            ComPtr<ID2D1LinearGradientBrush> br;
            const D2D1_GRADIENT_STOP st[3] = {{0.0f, D2D1::ColorF(s.glow.r, s.glow.g, s.glow.b, 0)},
                                              {0.45f, D2D1::ColorF(s.glow.r, s.glow.g, s.glow.b, s.glow.a * a * g * k * 0.4f)},
                                              {1.0f, D2D1::ColorF(s.glow.r, s.glow.g, s.glow.b, s.glow.a * a * g * k)}};
            if (SUCCEEDED(d2d->CreateGradientStopCollection(st, 3, &coll)) &&
                SUCCEEDED(d2d->CreateLinearGradientBrush(
                    D2D1::LinearGradientBrushProperties(D2D1::Point2F(c.x, r.rect.top), D2D1::Point2F(c.x, r.rect.bottom + s.glowDy)), coll.Get(), &br)))
                d2d->DrawRoundedRectangle(r, br.Get(), 1.0f);
        }
    }
    if (g > 0.001f) {
        // Стекло: одна заливка горизонтальным градиентом — бока ярче (edge), мягко гаснут внутрь к ровной середине (fill)
        const float fill = a * g * s.fill, edgeA = a * g * std::max(s.edge, s.fill);
        const float fade = std::clamp(3.0f / std::max(gw, 1.0f), 0.05f, 0.45f); // спад ~3 px
        const D2D1_GRADIENT_STOP gs[4] = {{0.0f, D2D1::ColorF(1, 1, 1, edgeA)}, {fade, D2D1::ColorF(1, 1, 1, fill)},
                                           {1.0f - fade, D2D1::ColorF(1, 1, 1, fill)}, {1.0f, D2D1::ColorF(1, 1, 1, edgeA)}};
        ComPtr<ID2D1GradientStopCollection> stops;
        ComPtr<ID2D1LinearGradientBrush> glass;
        if (SUCCEEDED(d2d->CreateGradientStopCollection(gs, 4, &stops)))
            d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(shape.rect.left, c.y), D2D1::Point2F(shape.rect.right, c.y)),
                                           stops.Get(), &glass);
        if (glass) d2d->FillRoundedRectangle(shape, glass.Get());
        else {
            brush->SetColor(D2D1::ColorF(1, 1, 1, fill));
            d2d->FillRoundedRectangle(shape, brush);
        }
        // Кромка [M] s8 #462 (тёмное): снаружи по верху — тёмная линия 1 px, к середине высоты сходит на нет; внутри — светлая
        // 1 px: ярче всего по низу (и нижним углам), справа — слабее (rimSide), слева и сверху её нет
        auto stroke = [&](D2D1_ROUNDED_RECT r, D2D1_POINT_2F p0, D2D1_POINT_2F p1, const D2D1_GRADIENT_STOP* st, UINT n) {
            ComPtr<ID2D1GradientStopCollection> coll;
            ComPtr<ID2D1LinearGradientBrush> br;
            if (FAILED(d2d->CreateGradientStopCollection(st, n, &coll)) ||
                FAILED(d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(p0, p1), coll.Get(), &br)))
                return;
            d2d->DrawRoundedRectangle(r, br.Get(), 1.0f);
        };
        auto withA = [&](D2D1_COLOR_F col, float k) { return D2D1::ColorF(col.r, col.g, col.b, col.a * a * g * k); };
        const D2D1_RECT_F& R = shape.rect;
        if (s.rimShade.a > 0) {
            D2D1_ROUNDED_RECT out = shape;
            out.rect.left -= 0.5f, out.rect.top -= 0.5f, out.rect.right += 0.5f, out.rect.bottom += 0.5f;
            out.radiusX = out.radiusY = shape.radiusX + 0.5f;
            const D2D1_GRADIENT_STOP st[3] = {{0.0f, withA(s.rimShade, 1)}, {0.5f, withA(s.rimShade, 0)}, {1.0f, withA(s.rimShade, 0)}};
            stroke(out, D2D1::Point2F(c.x, R.top), D2D1::Point2F(c.x, R.bottom), st, 3);
        }
        D2D1_ROUNDED_RECT in = shape;
        in.rect.left += 0.5f, in.rect.top += 0.5f, in.rect.right -= 0.5f, in.rect.bottom -= 0.5f;
        in.radiusX = in.radiusY = std::max(0.0f, shape.radiusX - 0.5f);
        if (s.rimLight.a > 0) {
            const D2D1_GRADIENT_STOP st[3] = {{0.0f, withA(s.rimLight, 0)}, {0.5f, withA(s.rimLight, 0)}, {1.0f, withA(s.rimLight, 1)}};
            stroke(in, D2D1::Point2F(c.x, R.top), D2D1::Point2F(c.x, R.bottom), st, 3);
        }
        if (s.rimSide.a > 0) {
            const D2D1_GRADIENT_STOP st[3] = {{0.0f, withA(s.rimSide, 0)}, {0.6f, withA(s.rimSide, 0)}, {1.0f, withA(s.rimSide, 1)}};
            stroke(in, D2D1::Point2F(R.left, c.y), D2D1::Point2F(R.right, c.y), st, 3);
        }
    }
    if (g < 0.999f) {
        brush->SetColor(D2D1::ColorF(knob.r, knob.g, knob.b, knob.a * a * (1.0f - g)));
        d2d->FillRoundedRectangle(shape, brush);
    }
}

void drawMulticolorDot(ID2D1DeviceContext* d2d, ID2D1Factory1* factory, ID2D1SolidColorBrush* brush, float cx, float cy, float radius, float alpha) {
    // Опорные цвета по кругу от верха; между ними — узкие секторы с промежуточным цветом, чтобы не было ступенек
    static const D2D1_COLOR_F kRainbow[7] = {{1, 0.23f, 0.19f, 1}, {1, 0.6f, 0, 1},       {1, 0.8f, 0, 1}, {0.2f, 0.78f, 0.35f, 1},
                                             {0, 0.48f, 1, 1},     {0.69f, 0.32f, 0.87f, 1}, {1, 0.23f, 0.19f, 1}};
    constexpr int kSlices = 72;
    for (int s = 0; s < kSlices; ++s) {
        ComPtr<ID2D1PathGeometry> geo;
        factory->CreatePathGeometry(&geo);
        ComPtr<ID2D1GeometrySink> sink;
        if (!geo || FAILED(geo->Open(&sink))) continue;
        // Срез чуть шире своего угла — без щелей между соседями
        const float a0 = (float)(2 * kPi * s / kSlices - kPi / 2 - 0.01), a1 = (float)(2 * kPi * (s + 1) / kSlices - kPi / 2 + 0.01);
        const float u = (float)(s + 0.5f) / kSlices * 6.0f;
        const int k = std::min(5, (int)u);
        const float f = u - (float)k;
        const D2D1_COLOR_F &c0 = kRainbow[k], &c1 = kRainbow[k + 1];
        sink->BeginFigure(D2D1::Point2F(cx, cy), D2D1_FIGURE_BEGIN_FILLED);
        sink->AddLine(D2D1::Point2F(cx + std::cos(a0) * radius, cy + std::sin(a0) * radius));
        sink->AddArc(D2D1::ArcSegment(D2D1::Point2F(cx + std::cos(a1) * radius, cy + std::sin(a1) * radius), D2D1::SizeF(radius, radius), 0,
                                      D2D1_SWEEP_DIRECTION_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
        sink->EndFigure(D2D1_FIGURE_END_CLOSED);
        sink->Close();
        brush->SetColor(D2D1::ColorF(c0.r + (c1.r - c0.r) * f, c0.g + (c1.g - c0.g) * f, c0.b + (c1.b - c0.b) * f, alpha));
        d2d->FillGeometry(geo.Get(), brush);
    }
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

void drawAppsGlyph(ID2D1DeviceContext* d2d, ID2D1Factory1* factory, ID2D1Brush* brush, float cx, float cy, float heightPx) {
    // [≈] ms-spotlight-apps (×12): штрихи — в долях высоты значка от его центра; правая палочка проходит поверх
    // перекладины, левая — поверх правой (там, где одна под другой, — разрывы), под перекладиной — кончик левой
    struct Stroke { float x0, y0, x1, y1; };
    static constexpr Stroke kStrokes[] = {
        {0.082f, -0.422f, -0.196f, 0.167f},   // левая палочка — до перекладины
        {-0.346f, 0.339f, -0.396f, 0.422f},   // её кончик под перекладиной
        {-0.101f, -0.422f, -0.024f, -0.278f}, // правая — верх, до левой
        {0.0625f, -0.161f, 0.404f, 0.444f},   // правая — низ
        {-0.501f, 0.2f, 0.071f, 0.2f},        // перекладина — слева от правой палочки
        {0.326f, 0.2f, 0.507f, 0.2f},         // и справа
    };
    ComPtr<ID2D1StrokeStyle> style;
    factory->CreateStrokeStyle(D2D1::StrokeStyleProperties(D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_CAP_STYLE_ROUND, D2D1_LINE_JOIN_ROUND),
                               nullptr, 0, &style);
    const float h = heightPx;
    // Одной фигурой (штрихи, расширенные в контуры, с заливкой «по ненулевому»): круглые концы, заходящие друг на друга,
    // не закрашиваются дважды — иначе при сложении со стеклом (plus-lighter, Spotlight) стыки ярче
    ComPtr<ID2D1PathGeometry> glyph;
    ComPtr<ID2D1GeometrySink> sink;
    if (SUCCEEDED(factory->CreatePathGeometry(&glyph)) && SUCCEEDED(glyph->Open(&sink))) {
        sink->SetFillMode(D2D1_FILL_MODE_WINDING);
        for (const Stroke& s : kStrokes) {
            ComPtr<ID2D1PathGeometry> line;
            ComPtr<ID2D1GeometrySink> ls;
            if (FAILED(factory->CreatePathGeometry(&line)) || FAILED(line->Open(&ls))) continue;
            ls->BeginFigure(D2D1::Point2F(cx + s.x0 * h, cy + s.y0 * h), D2D1_FIGURE_BEGIN_HOLLOW);
            ls->AddLine(D2D1::Point2F(cx + s.x1 * h, cy + s.y1 * h));
            ls->EndFigure(D2D1_FIGURE_END_OPEN);
            ls->Close();
            line->Widen(0.098f * h, style.Get(), nullptr, D2D1_DEFAULT_FLATTENING_TOLERANCE * 0.25f, sink.Get());
        }
        sink->Close();
        d2d->FillGeometry(glyph.Get(), brush);
        return;
    }
    for (const Stroke& s : kStrokes)
        d2d->DrawLine(D2D1::Point2F(cx + s.x0 * h, cy + s.y0 * h), D2D1::Point2F(cx + s.x1 * h, cy + s.y1 * h), brush, 0.098f * h, style.Get());
}

void drawSettingsGear(ID2D1RenderTarget* d2d, ID2D1Factory1* factory, ID2D1Brush* brush, float cx, float cy, float sizePx) {
    // [M] s3, значок 52: кольцо 13.4–16.7 px от центра, 18 зубцов до 19.2, втулка — кольцо 2.0–4.25, спицы ~2 px под
    // углами 2°, 123°, 233° (почти прямые). Доли — от стороны значка
    const float S = sizePx;
    const float ri = 0.258f * S, ro = 0.321f * S, rt = 0.369f * S; // кольцо изнутри и снаружи, вершины зубцов
    const float rh = 0.06f * S, hw = std::max(1.0f, 0.043f * S);   // втулка: средняя линия и толщина
    const float sw = std::max(1.0f, 0.04f * S);                      // толщина спиц
    constexpr int kTeeth = 18;
    constexpr float kPiF = (float)kPi;
    auto at = [&](float r, float a) { return D2D1::Point2F(cx + r * std::cos(a), cy - r * std::sin(a)); };
    // Кольцо с зубцами: контур зубцов (трапеции) и вырез внутри — одной фигурой с чередующейся заливкой
    ComPtr<ID2D1PathGeometry> ring;
    factory->CreatePathGeometry(&ring);
    ComPtr<ID2D1GeometrySink> sink;
    ring->Open(&sink);
    sink->SetFillMode(D2D1_FILL_MODE_ALTERNATE);
    const float step = 2 * kPiF / kTeeth;
    const float base = step * 0.325f, tip = step * 0.15f; // полуширины зубца (угол) у основания и у вершины
    for (int i = 0; i < kTeeth; ++i) {
        const float a = i * step + step * 0.5f;
        const D2D1_POINT_2F p[4] = {at(ro, a - base), at(rt, a - tip), at(rt, a + tip), at(ro, a + base)};
        if (i == 0) sink->BeginFigure(p[0], D2D1_FIGURE_BEGIN_FILLED);
        else sink->AddLine(p[0]);
        sink->AddLines(p + 1, 3);
        // до следующего зубца — по окружности кольца
        sink->AddArc(D2D1::ArcSegment(at(ro, a + step - base), D2D1::SizeF(ro, ro), 0, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE,
                                      D2D1_ARC_SIZE_SMALL));
    }
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->BeginFigure(at(ri, 0), D2D1_FIGURE_BEGIN_FILLED);
    sink->AddArc(D2D1::ArcSegment(at(ri, kPiF), D2D1::SizeF(ri, ri), 0, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
    sink->AddArc(D2D1::ArcSegment(at(ri, 0), D2D1::SizeF(ri, ri), 0, D2D1_SWEEP_DIRECTION_COUNTER_CLOCKWISE, D2D1_ARC_SIZE_SMALL));
    sink->EndFigure(D2D1_FIGURE_END_CLOSED);
    sink->Close();
    d2d->FillGeometry(ring.Get(), brush);
    // Втулка и три спицы от неё до кольца
    d2d->DrawEllipse(D2D1::Ellipse(D2D1::Point2F(cx, cy), rh, rh), brush, hw);
    for (float deg : {2.0f, 123.0f, 233.0f}) {
        const float a = deg * kPiF / 180.0f;
        d2d->DrawLine(at(rh + hw * 0.5f, a), at(ri + sw * 0.25f, a), brush, sw);
    }
}

namespace {
// Файлы шрифтов в папке (без вложенных)
void fontFilesIn(const std::wstring& dir, std::vector<std::wstring>& out) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
        std::wstring name = fd.cFileName;
        const size_t dot = name.find_last_of(L'.');
        std::wstring ext = dot == std::wstring::npos ? L"" : name.substr(dot);
        for (auto& ch : ext) ch = (wchar_t)towlower(ch);
        if (ext == L".ttf" || ext == L".otf" || ext == L".ttc") out.push_back(dir + L"\\" + name);
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

bool hasFamily(IDWriteFontCollection* fonts, const wchar_t* name) {
    UINT32 index = 0;
    BOOL exists = FALSE;
    return fonts && SUCCEEDED(fonts->FindFamilyName(name, &index, &exists)) && exists;
}
} // namespace

IDWriteFontCollection* appFontCollection(IDWriteFactory* dw) {
    static ComPtr<IDWriteFontCollection> coll;
    static IDWriteFactory* owner = nullptr;
    if (coll && owner == dw) return coll.Get();
    owner = dw;
    coll.Reset();
    ComPtr<IDWriteFontCollection> sys;
    dw->GetSystemFontCollection(&sys);
    // Проверка переносной версии на этом ПК (переменная окружения TAHOE_PORTABLE_TEST): SF Pro Windows как будто нет —
    // только из папки fonts программы (а без неё — шрифт Windows, как на ПК без SF Pro)
    wchar_t flag[8] = {};
    const bool bundledOnly = GetEnvironmentVariableW(L"TAHOE_PORTABLE_TEST", flag, (DWORD)std::size(flag)) > 0;
    // Шрифты, которые программа носит с собой (папка fonts рядом с exe или в папке данных): SF Pro работает без установки
    // в Windows. В системе они уже есть — берём системные (иначе каждое начертание было бы дважды)
    std::vector<std::wstring> files;
    if (bundledOnly || !hasFamily(sys.Get(), L"SF Pro") || !hasFamily(sys.Get(), L"SF Pro Text") || !hasFamily(sys.Get(), L"SF Pro Display")) {
        fontFilesIn(exeDir() + L"\\fonts", files);
        if (files.empty()) fontFilesIn(appDataDir() + L"\\fonts", files);
    }
    ComPtr<IDWriteFactory5> dw5;
    if ((!files.empty() || bundledOnly) && SUCCEEDED(dw->QueryInterface(IID_PPV_ARGS(&dw5)))) {
        ComPtr<IDWriteFontSetBuilder1> builder;
        ComPtr<IDWriteFontSet> sysSet;
        // Построитель с AddFontFile — только тот, что даёт IDWriteFactory5 (у прежнего из IDWriteFactory3 его нет, и запрос
        // IDWriteFontSetBuilder1 у него не проходит — шрифты из папки молча не подключались)
        if (SUCCEEDED(dw5->CreateFontSetBuilder(builder.ReleaseAndGetAddressOf())) && builder) {
            // Только шрифты на диске: в системном наборе есть и «облачные» (скачиваются по требованию) — с ними набор не
            // собирается (DWRITE_E_REMOTEFONT, 0x8898500D) [M] Windows 11 26200
            ComPtr<IDWriteFactory6> dw6;
            ComPtr<IDWriteFontSet1> localSet;
            HRESULT hsys = E_NOINTERFACE;
            if (SUCCEEDED(dw->QueryInterface(IID_PPV_ARGS(&dw6))) && SUCCEEDED(hsys = dw6->GetSystemFontSet(FALSE, &localSet))) sysSet = localSet;
            else hsys = dw5->GetSystemFontSet(&sysSet);
            if (SUCCEEDED(hsys) && sysSet) {
                if (!bundledOnly) builder->AddFontSet(sysSet.Get());
                else
                    for (UINT32 i = 0, n = sysSet->GetFontCount(); i < n; ++i) {
                        BOOL exists = FALSE;
                        ComPtr<IDWriteLocalizedStrings> names;
                        wchar_t name[128] = {};
                        if (SUCCEEDED(sysSet->GetPropertyValues(i, DWRITE_FONT_PROPERTY_ID_WIN32_FAMILY_NAME, &exists, &names)) && exists && names)
                            names->GetString(0, name, (UINT32)std::size(name));
                        if (wcsncmp(name, L"SF Pro", 6) == 0) continue;
                        ComPtr<IDWriteFontFaceReference> ref;
                        if (SUCCEEDED(sysSet->GetFontFaceReference(i, &ref))) builder->AddFontFaceReference(ref.Get());
                    }
            }
            int added = 0;
            for (const std::wstring& f : files) {
                ComPtr<IDWriteFontFile> file;
                if (SUCCEEDED(dw5->CreateFontFileReference(f.c_str(), nullptr, &file)) && SUCCEEDED(builder->AddFontFile(file.Get()))) ++added;
            }
            ComPtr<IDWriteFontSet> set;
            ComPtr<IDWriteFontCollection1> c1;
            const HRESULT hs = added || bundledOnly ? builder->CreateFontSet(&set) : E_FAIL;
            const HRESULT hc = SUCCEEDED(hs) ? dw5->CreateFontCollectionFromFontSet(set.Get(), &c1) : hs;
            if (SUCCEEDED(hc) && c1) {
                coll = c1;
                TLOG("fonts: %d bundled font files%s", added, bundledOnly ? " (Windows SF Pro hidden: TAHOE_PORTABLE_TEST)" : "");
            } else {
                TLOG("fonts: bundled fonts not loaded (%zu files, %d added, set 0x%08lx, collection 0x%08lx)", files.size(), added, hs, hc);
            }
        } else {
            TLOG("fonts: no font set builder");
        }
    }
    if (!coll) coll = sys;
    return coll.Get();
}

std::wstring pickFontFamily(IDWriteFactory* dw, const std::vector<std::wstring>& families) {
    IDWriteFontCollection* fonts = appFontCollection(dw);
    for (auto& f : families) {
        UINT32 index = 0;
        BOOL exists = FALSE;
        if (fonts && SUCCEEDED(fonts->FindFamilyName(f.c_str(), &index, &exists)) && exists) return f;
    }
    return L"Segoe UI";
}

bool fontHasChar(IDWriteFactory* dw, const std::wstring& family, UINT32 ch) {
    IDWriteFontCollection* fonts = appFontCollection(dw);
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
    dw->CreateTextFormat(family.c_str(), appFontCollection(dw), weight, DWRITE_FONT_STYLE_NORMAL, DWRITE_FONT_STRETCH_NORMAL, sizePx,
                         lang::localeName(), &fmt);
    if (fmt) {
        fmt->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
        fmt->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_CENTER);
    }
    return fmt;
}

} // namespace tahoe
