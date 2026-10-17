// Liquid Glass — один шейдер для всех стеклянных поверхностей TahoeShell.
// Модель (docs/tahoe-reference.md):
//   * форма — SDF прямоугольника со скруглёнными углами (2 = дуга, как у Dock Tahoe);
//   * кромка шириной bezel — выпуклый сквиркл h(x) = T·(1 − (1 − x)^4)^(1/4);
//   * вертикальный луч преломляется по закону Снелла (n = 1.5); смещение выборки фона
//     d(x) = h(x)·tan(θ1 − θ2) направлено ВНУТРЬ формы (выпуклая линза увеличивает край).
//     Таблицу d(x) считает C++ (64 значения) — шейдер только интерполирует;
//   * размытие (mip + тент), насыщенность, тинт;
//   * ровная светлая кромка (rim) + направленный блик + тонкий контур (outline) снаружи;
//   * мягкая тень из того же SDF.
// Все величины — в физических пикселях.

cbuffer Glass : register(b0)
{
    float4 rect;            // x, y, w, h формы
    float4 viewport;        // w, h поверхности; w, h текстуры фона
    float4 backdrop;        // смещение поверхности в текстуре фона (x, y); hasBackdrop; debugMode
    float4 shape;           // radius, cornerExponent, opacity, refractionScale
    float4 lens;            // bezel, maxDisplacement, chroma, lensVisibility
    float4 tone;            // blurLod, saturation, brightness, innerGlow
    float4 tint;            // rgb, amount
    float4 light;           // dir.x, dir.y, specular, rimWidth
    float4 extra;           // rim, shadowRadius, shadowOpacity, shadowOffsetY
    float4 outline;         // rgb, alpha (тонкий контур снаружи формы, 1 px)
    float4 lut[16];         // d(x)/maxDisplacement для x = 0..1, 64 значения
};

Texture2D bgTex : register(t0);
SamplerState bgSampler : register(s0);

struct VSOut
{
    float4 pos : SV_Position;
};

VSOut VSMain(uint id : SV_VertexID)
{
    float pad = extra.y * 2.0 + abs(extra.w) + 2.0;
    float2 corner = float2(id & 1, id >> 1);
    float2 p = rect.xy - pad + corner * (rect.zw + pad * 2.0);
    VSOut o;
    o.pos = float4(p.x / viewport.x * 2.0 - 1.0, 1.0 - p.y / viewport.y * 2.0, 0, 1);
    return o;
}

float sdShape(float2 p)
{
    float2 halfSize = rect.zw * 0.5;
    float r = min(shape.x, min(halfSize.x, halfSize.y));
    float n = shape.y;
    float2 q = abs(p - (rect.xy + halfSize)) - halfSize + r;
    float2 qp = max(q, 0.0);
    float len = (n == 2.0) ? length(qp) : pow(pow(qp.x, n) + pow(qp.y, n), 1.0 / n);
    return len + min(max(q.x, q.y), 0.0) - r;
}

float lutAt(float x)
{
    float f = saturate(x) * 63.0;
    int i = (int)floor(f);
    int j = min(i + 1, 63);
    float a = lut[i >> 2][i & 3];
    float b = lut[j >> 2][j & 3];
    return lerp(a, b, f - i);
}

float3 sampleBlurred(float2 uv, float lod)
{
    float2 texel = exp2(lod) * 0.75 / viewport.zw;
    float3 c = bgTex.SampleLevel(bgSampler, uv, lod).rgb * 4.0;
    c += bgTex.SampleLevel(bgSampler, uv + float2(texel.x, 0), lod).rgb * 2.0;
    c += bgTex.SampleLevel(bgSampler, uv - float2(texel.x, 0), lod).rgb * 2.0;
    c += bgTex.SampleLevel(bgSampler, uv + float2(0, texel.y), lod).rgb * 2.0;
    c += bgTex.SampleLevel(bgSampler, uv - float2(0, texel.y), lod).rgb * 2.0;
    c += bgTex.SampleLevel(bgSampler, uv + texel, lod).rgb;
    c += bgTex.SampleLevel(bgSampler, uv - texel, lod).rgb;
    c += bgTex.SampleLevel(bgSampler, uv + float2(texel.x, -texel.y), lod).rgb;
    c += bgTex.SampleLevel(bgSampler, uv + float2(-texel.x, texel.y), lod).rgb;
    return c / 16.0;
}

float4 PSMain(VSOut input) : SV_Target
{
    float2 p = input.pos.xy;
    float d = sdShape(p);
    float opacity = shape.z;
    int debugMode = (int)backdrop.w;

    // --- тень ---
    float shadowRadius = max(extra.y, 0.001);
    float ds = sdShape(p - float2(0, extra.w));
    float sh = saturate(1.0 - ds / shadowRadius);
    float shadowA = extra.z * sh * sh * opacity;

    // --- контур: 1 px сразу за краем ---
    float outlineA = outline.a * saturate(1.0 - abs(d - 0.5)) * opacity;

    float coverage = saturate(0.5 - d);
    if (coverage <= 0.0)
    {
        float4 o = float4(outline.rgb * outlineA, outlineA);
        return o + float4(0, 0, 0, shadowA) * (1.0 - outlineA);
    }

    // --- нормаль (наружу) ---
    float e = 0.75;
    float2 grad = float2(sdShape(p + float2(e, 0)) - sdShape(p - float2(e, 0)),
                         sdShape(p + float2(0, e)) - sdShape(p - float2(0, e)));
    float2 n = grad / max(length(grad), 1e-5);

    // --- линза: смещение внутрь по таблице Снелла ---
    float inside = max(-d, 0.0);
    float bezel = max(lens.x, 0.001);
    float x = saturate(inside / bezel);
    float dispPx = lutAt(x) * lens.y * shape.w;
    float2 disp = -n * dispPx;                  // внутрь
    float lensK = lens.y > 0.0 ? dispPx / max(lens.y * shape.w, 1e-4) : 0.0;

    float2 uv = (p + backdrop.xy + disp) / viewport.zw;
    float lod = tone.x;

    float3 c;
    if (backdrop.z > 0.5)
    {
        c = sampleBlurred(uv, lod);
        float2 ca = disp * lens.z / viewport.zw;
        float r = bgTex.SampleLevel(bgSampler, uv + ca, lod).r;
        float b = bgTex.SampleLevel(bgSampler, uv - ca, lod).b;
        c.r = lerp(c.r, r, saturate(lensK * 2.0));
        c.b = lerp(c.b, b, saturate(lensK * 2.0));
    }
    else
    {
        c = tint.rgb;
    }

    // --- тон ---
    float luma = dot(c, float3(0.2126, 0.7152, 0.0722));
    c = lerp(luma.xxx, c, tone.y);
    c += tone.z;
    c = lerp(c, tint.rgb, tint.a);
    c += tone.w * pow(1.0 - x, 3.0);

    // --- кромка и блик ---
    float rimW = max(light.w, 0.001);
    float band = saturate(1.0 - inside / rimW);       // ровная полоса rimW px от края
    float rim = extra.x * band;
    float2 L = normalize(light.xy);
    float facing = dot(n, L);
    float glint = exp(-pow(inside / (rimW * 2.5), 2.0));
    float spec = light.z * glint * (pow(saturate(facing), 3.0) + 0.6 * pow(saturate(-facing), 3.0));
    c += rim + spec;
    c = saturate(c);

    if (debugMode == 1) c = float3(coverage, x, band);
    else if (debugMode == 2) c = float3(n * 0.5 + 0.5, 0);
    else if (debugMode == 3) c = float3(abs(disp) / max(lens.y * shape.w, 0.001), lensK);
    else if (debugMode == 4) c = (rim + spec).xxx;

    float a = coverage * opacity;
    float4 glass = float4(c * a, a);
    float4 ring = float4(outline.rgb * outlineA, outlineA) * (1.0 - a);
    return glass + ring + float4(0, 0, 0, shadowA) * (1.0 - a) * (1.0 - outlineA);
}
