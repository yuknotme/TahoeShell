// «Остров» (ui/Island, render/IslandShape): силуэт выреза одним расстоянием до края (SDF).
// - Тело — прямоугольник с «непрерывными» нижними углами (суперэллипс), уходящий за верхний край экрана.
// - Вогнутые «плечи» сами получаются плавным слиянием тела с верхним краем экрана (полуплоскостью над ним).
// - Вторая активность — круг, плавно слитый с телом («капля»): пока он рядом, между ними перемычка, отъехал — оторвался.
// - Тень — от тела и круга, без края экрана (иначе вдоль всего верха легла бы полоса). Тонкая внутренняя кромка.
// Всё в пикселях поверхности; выход — с премультиплицированной альфой.

cbuffer IslandCB : register(b0)
{
    float4 viewport;   // ширина, высота поверхности; верх экрана в поверхности (px); —
    float4 body;       // середина x, ширина, высота (низ, px от верха экрана), сдвиг вниз всего острова (px)
    float4 corner;     // радиус нижних углов, показатель суперэллипса, ширина «плеч», —
    float4 bubble;     // круг: x, y (px поверхности), радиус (0 — нет), ширина перемычки
    float4 shadow;     // непрозрачность, сигма (px), сдвиг вниз (px), —
    float4 fill;       // цвет (rgb), непрозрачность всего острова
    float4 rim;        // кромка: непрозрачность, ширина (px), —, —
};

struct VSOut { float4 pos : SV_Position; };

VSOut VSMain(uint id : SV_VertexID)
{
    // Один треугольник на всю поверхность
    float2 uv = float2((id << 1) & 2, id & 2);
    VSOut o;
    o.pos = float4(uv * float2(2, -2) + float2(-1, 1), 0, 1);
    return o;
}

// Плавный минимум (полином): k — ширина перехода
float smin(float a, float b, float k)
{
    if (k <= 0.0) return min(a, b);
    float h = saturate(0.5 + 0.5 * (b - a) / k);
    return lerp(b, a, h) - k * h * (1.0 - h);
}

// Прямоугольник с углами-суперэллипсами: p — от середины, b — половины сторон, r — радиус, n — показатель
float sdSuperRect(float2 p, float2 b, float r, float n)
{
    float2 q = abs(p) - b + r;
    float2 m = max(q, 0.0);
    float corner = (m.x > 0.0 || m.y > 0.0) ? pow(pow(m.x, n) + pow(m.y, n), 1.0 / n) : 0.0;
    return corner + min(max(q.x, q.y), 0.0) - r;
}

float4 PSMain(VSOut i) : SV_Target
{
    float2 p = i.pos.xy;
    float top = viewport.z + body.w;      // верх экрана (с общим сдвигом: появление «из-за края»)
    float w = max(body.y, 0.5), h = max(body.z, 0.0);
    float r = min(corner.x, min(w * 0.5, h));
    // Тело: от далеко за верхним краем до низа выреза
    float spanTop = top - h - r - 4.0;
    float2 c = float2(body.x, (spanTop + top + h) * 0.5);
    float2 half_ = float2(w * 0.5, (top + h - spanTop) * 0.5);
    float dBody = h > 0.25 ? sdSuperRect(p - c, half_, r, corner.y) : 1e4;
    float dCircle = bubble.z > 0.25 ? length(p - bubble.xy) - bubble.z : 1e4;
    float dShape = smin(dBody, dCircle, bubble.w);
    // Плечи: слияние с полуплоскостью над экраном (y < top)
    float dEdge = p.y - top;
    float k = h > 0.25 ? min(corner.z, h * 0.5) : 0.0;
    float d = smin(dShape, dEdge, k);

    float a = saturate(0.5 - d);
    if (p.y < top) a = 0.0;               // выше экрана ничего не рисуем (на снимках там пусто)
    // Кромка: тонкая светлая линия по внутреннему краю — бока и низ, не верх
    float rimA = rim.x * saturate(1.0 - abs(d + rim.y * 0.5) / max(rim.y * 0.5, 0.5)) * saturate((p.y - top - 2.0) / 3.0);
    float3 col = lerp(fill.rgb, float3(1, 1, 1), rimA);

    // Тень — от тела и круга (без края экрана), мягкая, вниз
    float dS = smin(dBody, dCircle, bubble.w);
    float2 ps = p - float2(0, shadow.z);
    float dSh = smin(h > 0.25 ? sdSuperRect(ps - c, half_, r, corner.y) : 1e4, bubble.z > 0.25 ? length(ps - bubble.xy) - bubble.z : 1e4, bubble.w);
    float sh = shadow.x * exp(-max(dSh, 0.0) * max(dSh, 0.0) / max(2.0 * shadow.y * shadow.y, 1.0)) * saturate((p.y - top) / max(shadow.y, 1.0));
    sh *= dS > -1.0 ? 1.0 : 0.0;

    float alpha = (a + sh * (1.0 - a)) * fill.a;
    float3 rgb = col * a * fill.a; // тень — чёрная
    return float4(rgb, alpha);
}
