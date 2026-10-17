// Liquid Glass — один параметризуемый шейдер для всех стеклянных поверхностей TahoeShell.
// Форма — SDF прямоугольника с «непрерывными» (суперэллиптическими) углами.
// Слои: (1) линза у края — смещение выборки фона по нормали, (2) лёгкое размытие,
// (3) хроматическая аберрация на кромке, (4) насыщенность/тинт, (5) спекулярный блик по кромке,
// (6) мягкая внешняя тень. Все величины — в физических пикселях (C++ переводит pt → px).

cbuffer Glass : register(b0)
{
    float4 rect;            // x, y, w, h формы
    float4 viewport;        // w, h поверхности; w, h текстуры фона
    float4 backdrop;        // смещение поверхности в текстуре фона (x, y); hasBackdrop; debugMode
    float4 shape;           // radius, cornerExponent, opacity, scale
    float4 lens;            // bezel, refraction, refractionPower, chroma
    float4 tone;            // blurLod, saturation, brightness, innerGlow
    float4 tint;            // rgb, amount
    float4 light;           // dir.x, dir.y, specular, specularWidth
    float4 extra;           // edgeHighlight, shadowRadius, shadowOpacity, shadowOffsetY
};

Texture2D bgTex : register(t0);
SamplerState bgSampler : register(s0);

struct VSOut
{
    float4 pos : SV_Position;
};

VSOut VSMain(uint id : SV_VertexID)
{
    // Квад формы, расширенный на радиус тени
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
    float len = pow(pow(qp.x, n) + pow(qp.y, n), 1.0 / n);
    return len + min(max(q.x, q.y), 0.0) - r;
}

float3 sampleBlurred(float2 uv, float lod)
{
    // 3×3 тент вокруг точки на уровне mip — убирает «кубики» трилинейной фильтрации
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

    // --- тень (снаружи формы) ---
    float shadowRadius = max(extra.y, 0.001);
    float ds = sdShape(p - float2(0, extra.w));
    float sh = saturate(1.0 - ds / shadowRadius);
    float shadowA = extra.z * sh * sh * opacity;

    float coverage = saturate(0.5 - d);
    if (coverage <= 0.0)
        return float4(0, 0, 0, shadowA);

    // --- нормаль к краю (наружу) из градиента SDF ---
    float e = 0.75;
    float2 grad = float2(sdShape(p + float2(e, 0)) - sdShape(p - float2(e, 0)),
                         sdShape(p + float2(0, e)) - sdShape(p - float2(0, e)));
    float2 n = grad / max(length(grad), 1e-5);

    // --- линза у края ---
    float inside = max(-d, 0.0);
    float bezel = max(lens.x, 0.001);
    float x = saturate(inside / bezel);
    float lensK = pow(1.0 - x, lens.z);          // 1 у кромки → 0 к центру
    float2 disp = n * lens.y * lensK;            // выборка фона снаружи формы: свет «огибает» край

    float2 uv = (p + backdrop.xy + disp) / viewport.zw;
    float lod = tone.x + lensK * 0.75;           // кромка чуть матовее

    float3 c;
    if (backdrop.z > 0.5)
    {
        c = sampleBlurred(uv, lod);
        // Хроматическая аберрация: R и B смещены по-разному
        float2 ca = disp * lens.w / viewport.zw;
        float r = bgTex.SampleLevel(bgSampler, uv + ca, lod).r;
        float b = bgTex.SampleLevel(bgSampler, uv - ca, lod).b;
        c.r = lerp(c.r, r, lensK);
        c.b = lerp(c.b, b, lensK);
    }
    else
    {
        c = tint.rgb; // фон ещё не захвачен
    }

    // --- тон ---
    float luma = dot(c, float3(0.2126, 0.7152, 0.0722));
    c = lerp(luma.xxx, c, tone.y);
    c += tone.z;
    c = lerp(c, tint.rgb, tint.a);
    c += tone.w * pow(1.0 - x, 3.0);             // внутреннее свечение у края

    // --- блик по кромке ---
    float2 L = normalize(light.xy);
    float band = inside / max(light.w, 0.001);
    float rim = exp(-band * band);
    float facing = dot(n, L);
    float spec = light.z * rim * (pow(saturate(facing), 2.0) + 0.45 * pow(saturate(-facing), 2.0));
    float edge = extra.x * rim;
    c += spec + edge;
    c = saturate(c);

    if (debugMode == 1) c = float3(coverage, x, lensK);
    else if (debugMode == 2) c = float3(n * 0.5 + 0.5, 0);
    else if (debugMode == 3) c = float3(abs(disp) / max(lens.y, 0.001), lensK);
    else if (debugMode == 4) c = (spec + edge).xxx;

    float a = coverage * opacity;
    float4 glass = float4(c * a, a);
    return glass + float4(0, 0, 0, shadowA) * (1.0 - a);
}
