// «Остров» (ui/Island, render/IslandShape): силуэт одним расстоянием до края (SDF).
// - «Остров 2.0» (docs/island-2.md): отдельная форма с зазором от верхнего края экрана (viewport.w > 0) — все углы
//   скруглены «непрерывно», компактный вид — капсула (радиус — половина высоты); с краем экрана не сливается.
// - Зазора нет — прежний вырез: тело уходит за верхний край, вогнутые «плечи» — плавное слияние тела с краем экрана
//   (полуплоскостью над ним).
// - Вторая активность — круг, плавно слитый с телом («капля»): пока он рядом, между ними перемычка, отъехал — оторвался.
// - Тень — от тела и круга, без края экрана (иначе вдоль всего верха легла бы полоса). Тонкая внутренняя кромка.
// Всё в пикселях поверхности; выход — с премультиплицированной альфой.

cbuffer IslandCB : register(b0)
{
    float4 viewport;   // ширина, высота поверхности; верх экрана в поверхности (px); верх формы от верха экрана (px, 0 — вырез)
    float4 body;       // середина x, ширина, высота (низ, px от верха экрана), сдвиг вниз всего острова (px)
    float4 corner;     // радиус нижних углов, показатель суперэллипса, ширина «плеч», —
    float4 bubble;     // круг: x, y (px поверхности), радиус (0 — нет), ширина перемычки
    float4 other;      // вторая боковая активность
    float4 outer;      // четвёртая активность за кнопкой справа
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
    bool detached = viewport.w > 0.0;     // отдельная форма с зазором («Остров 2.0»), иначе — вырез у края
    float y0 = top + viewport.w;          // верх формы
    float w = max(body.y, 0.5), h = max(body.z, 0.0);
    float r = detached ? min(corner.x, min(w, h) * 0.5) : min(corner.x, min(w * 0.5, h));
    // Тело: отдельная форма — ровно от верха до низа; вырез — от далеко за верхним краем до низа
    float spanTop = detached ? y0 : top - h - r - 4.0;
    float2 c = float2(body.x, (spanTop + y0 + h) * 0.5);
    float2 half_ = float2(w * 0.5, (y0 + h - spanTop) * 0.5);
    // Капсула (скругление — половина высоты) — торцы ровными полукругами, как у Apple; пока скругление меньше — «непрерывные»
    // углы. Переход плавный (за 4 px разницы): при раскрытии форма не меняется скачком
    float n = detached ? lerp(2.0, corner.y, saturate((min(w, h) * 0.5 - r) / 4.0)) : corner.y;
    float dBody = h > 0.25 ? sdSuperRect(p - c, half_, r, n) : 1e4;
    float dCircle = bubble.z > 0.25 ? length(p - bubble.xy) - bubble.z : 1e4;
    float dOther = other.z > 0.25 ? length(p - other.xy) - other.z : 1e4;
    float dShape = smin(smin(dBody, dCircle, bubble.w), dOther, other.w);
    dShape = smin(dShape, outer.z > 0.25 ? length(p - outer.xy) - outer.z : 1e4, outer.w);
    // Плечи (только у выреза): слияние с полуплоскостью над экраном (y < top). У отдельной формы края экрана в расстоянии нет
    // вовсе — иначе у самого верха экрана легла бы волосяная полоса
    float d = dShape;
    if (!detached) {
        float dEdge = p.y - top;
        float k = h > 0.25 ? min(corner.z, h * 0.5) : 0.0;
        d = smin(dShape, dEdge, k);
    }

    float a = saturate(0.5 - d);
    if (p.y < top) a = 0.0;               // выше экрана ничего не рисуем (на снимках там пусто)
    // Кромка: тонкая светлая линия по внутреннему краю — у выреза бока и низ (не верх), у отдельной формы — вся
    float rimA = rim.x * saturate(1.0 - abs(d + rim.y * 0.5) / max(rim.y * 0.5, 0.5)) * (detached ? 1.0 : saturate((p.y - top - 2.0) / 3.0));
    float3 col = lerp(fill.rgb, float3(1, 1, 1), rimA);

    // Тень — от тела и круга (без края экрана), мягкая, вниз
    float dS = dShape;
    float2 ps = p - float2(0, shadow.z);
    float dSh = smin(h > 0.25 ? sdSuperRect(ps - c, half_, r, n) : 1e4, bubble.z > 0.25 ? length(ps - bubble.xy) - bubble.z : 1e4, bubble.w);
    dSh = smin(dSh, other.z > 0.25 ? length(ps - other.xy) - other.z : 1e4, other.w);
    dSh = smin(dSh, outer.z > 0.25 ? length(ps - outer.xy) - outer.z : 1e4, outer.w);
    float sh = shadow.x * exp(-max(dSh, 0.0) * max(dSh, 0.0) / max(2.0 * shadow.y * shadow.y, 1.0)) * saturate((p.y - top) / max(shadow.y, 1.0));
    sh *= dS > -1.0 ? 1.0 : 0.0;

    float alpha = (a + sh * (1.0 - a)) * fill.a;
    float3 rgb = col * a * fill.a; // тень — чёрная
    return float4(rgb, alpha);
}
