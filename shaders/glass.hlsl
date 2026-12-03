// Liquid Glass — один шейдер для всех стеклянных поверхностей TahoeShell.
// Модель (docs/tahoe-reference.md):
//   * форма — SDF прямоугольника со скруглёнными углами (2 = дуга, как у Dock Tahoe);
//   * кромка шириной bezel — выпуклый сквиркл h(x) = T·(1 − (1 − x)^4)^(1/4);
//   * вертикальный луч преломляется по закону Снелла (n = 1.5); смещение выборки фона
//     d(x) = h(x)·tan(θ1 − θ2) направлено ВНУТРЬ формы (выпуклая линза увеличивает край).
//     Таблицу d(x) считает C++ (64 значения) — шейдер только интерполирует;
//   * размытие (mip + тент) + доля почти резкого слоя (clarity) [M]: Mac оставляет под стеклом ~25 % фона
//     с размытием ~1 px — линии видны сквозь плашку;
//   * материал окна (светлота и хрома в CIELAB), насыщенность, тинт;
//   * ровная светлая кромка (rim) + направленный блик + тонкий контур (outline) снаружи;
//   * свечение изнутри у курсора (наведение, нажатие);
//   * мягкая тень из того же SDF;
//   * слой одного размытия с краем, растворяющимся внутрь (extra3.x) — фон за Пунктом управления Tahoe [M];
//   * «жидкое» слияние с кругами и капсулами (blobs, blobHalf): SDF формы и до 4 кругов, сглаженный минимум — капля перетекает в круги и
//     обратно, кромка, линза и тень идут по общему краю [M] кнопки режимов Spotlight Tahoe.
// Все величины — в физических пикселях.

cbuffer Glass : register(b0)
{
    float4 rect;            // x, y, w, h формы
    float4 viewport;        // w, h поверхности; w, h текстуры фона
    float4 backdrop;        // смещение поверхности в текстуре фона (x, y); hasBackdrop; debugMode
    float4 shape;           // radius, cornerExponent, opacity, refractionScale
    float4 lens;            // bezel, maxDisplacement, chroma, rimScreen (0 — свет кромки прибавляется к фону, 1 — «экраном»)
    float4 tone;            // blurLod, saturation, brightness, innerGlow
    float4 tint;            // rgb, amount
    float4 light;           // dir.x, dir.y, specular, rimWidth
    float4 extra;           // rim, shadowRadius, shadowOpacity, shadowOffsetY
    float4 outline;         // rgb, alpha (тонкий контур снаружи формы, 1 px)
    float4 rim2;            // rimSaturation, rimBase, rimPower, innerLine
    float4 adapt;           // adaptTarget, adaptAmount, outlineWidth, rimLod
    float4 glow;            // свечение изнутри: центр x, y (px), радиус (px), сила
    float4 lift;            // подъём тёмного: насколько (над чёрным), ширина по яркости; вибрантность (степень), —
    float4 extra2;          // clarity (доля почти резкого слоя), его mip; rimFromGlass (кромка поверх цвета стекла); adaptAmountDark
    float4 labA;            // материал окна в CIELAB: светлота L' = x·L + y, хрома ×z; w > 0 — включено
    float4 labB;            // оттенок материала: сдвиг a, сдвиг b; z — прибавка светлоты на единицу хромы фона;
                            // w — кромка «плюсом»: основа кромки × (1 + w)
    float4 extra3;          // x — мягкий край (px): форма растворяется внутрь на x (слой размытия за Пунктом управления);
                            // y — порог угла (px): угол меньше — линза по мягкому минимуму (lensDepth);
                            // z, w — мягкий правый край: середина и σ (px; 0 — нет), форма гаснет вправо по гауссу
    float4 edge;            // край окна: σ (px; 0 — выкл.), «сердцевина» стекла L, a, b (CIELAB)
    float4 edgeRect;        // окно: левый, верхний, правый, нижний край (px поверхности)
    float4 lut[16];         // d(x)/maxDisplacement для x = 0..1, 64 значения
    float4 display[3];      // пересчёт в профиль монитора: строки матрицы (линейный sRGB → линейный монитора), w — 1/γ;
                            // display[0].w = 0 — без пересчёта
    float4 extend;          // строки фона вместо размытия: первая строка (px текстуры), сколько строк, ± px по горизонтали;
                            // w > 0 — включено (строка меню над развёрнутым окном продолжает его верх)
    float4 blobs[4];        // круги «жидкого» слияния с формой: центр x, y, радиус и ширина перемычки (px поверхности)
    float4 blob;            // x — сколько кругов (0 — нет); y — σ гауссовой тени (px; 0 — тень с квадратичным спадом
                            // до shadowRadius), z — насколько контур тени шире формы (px, < 0 — уже); w — доля эллипса в самой
                            // форме (0 — прямоугольник со скруглёнными углами, 1 — эллипс в rect: окошко-капля)
    float4 quad;            // что закрашивает шейдер (x, y, w, h); w = 0 — прямоугольник формы (rect)
    float4 region;          // окрашивание обоями: x — доля оттенка обоев под окном, y — уровень mip их среднего цвета
    float4 rim3;            // кромка-свет: сила (0 — нет), доля белого, ослабление над ярким стеклом
    float4 blobHalf;        // капли-капсулы: половина длины прямого участка по горизонтали у каждой из blobs (0 — круг)
    float4 blobDir[4];      // перемычка капли — только в одну сторону: xy — направление (единичное), z — ширина перехода
                            // (px) поперёк середины капли; z = 0 — во все стороны
    float4 clipBox;         // обрезка формой (остров): левый, верхний, правый, нижний край (px поверхности)
    float4 clipShape;       // её угол (px), показатель угла; z: 1 — стекло только внутри, −1 — только снаружи, 0 — без
                            // обрезки; w — мягкость края (px)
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
    float4 r = quad.z > 0.0 ? quad : rect; // с кругами слияния — их общий прямоугольник
    float2 p = r.xy - pad + corner * (r.zw + pad * 2.0);
    VSOut o;
    o.pos = float4(p.x / viewport.x * 2.0 - 1.0, 1.0 - p.y / viewport.y * 2.0, 0, 1);
    return o;
}

float sdBox(float2 p, float radius)
{
    float2 halfSize = rect.zw * 0.5;
    float r = min(radius, min(halfSize.x, halfSize.y));
    float n = shape.y;
    float2 q = abs(p - (rect.xy + halfSize)) - halfSize + r;
    float2 qp = max(q, 0.0);
    float len = (n == 2.0) ? length(qp) : pow(pow(qp.x, n) + pow(qp.y, n), 1.0 / n);
    return len + min(max(q.x, q.y), 0.0) - r;
}

// Обрезка формой: стекло на острове — только внутри его нынешней формы (кнопки не торчат, пока он растёт); окошко над
// краем острова — двумя материалами: внутри — стекло кнопок, снаружи — стекло над рабочим столом
float clipCoverage(float2 p)
{
    if (clipShape.z == 0.0)
        return 1.0;
    float2 halfSize = (clipBox.zw - clipBox.xy) * 0.5;
    float r = min(clipShape.x, min(halfSize.x, halfSize.y));
    float n = clipShape.y;
    float2 q = abs(p - (clipBox.xy + halfSize)) - halfSize + r;
    float2 qp = max(q, 0.0);
    float len = (n == 2.0) ? length(qp) : pow(pow(qp.x, n) + pow(qp.y, n), 1.0 / n);
    float d = len + min(max(q.x, q.y), 0.0) - r;
    float inside = saturate(0.5 - d / (2.0 * max(clipShape.w, 0.5)));
    return clipShape.z > 0.0 ? inside : 1.0 - inside;
}

// Сглаженный минимум (полином): там, где края ближе k, формы сливаются перемычкой, как капли
float smin(float a, float b, float k)
{
    float h = max(k - abs(a - b), 0.0) / k;
    return min(a, b) - h * h * k * 0.25;
}

// Эллипс, вписанный в rect: расстояние в первом приближении (значение, делённое на длину градиента)
float sdEllipse(float2 p)
{
    float2 ab = max(rect.zw * 0.5, 0.5);
    float2 q = p - (rect.xy + rect.zw * 0.5);
    float k0 = length(q / ab);
    float k1 = length(q / (ab * ab));
    return k1 > 1e-5 ? k0 * (k0 - 1.0) / k1 : -min(ab.x, ab.y);
}

float sdShape(float2 p)
{
    float d = sdBox(p, shape.x);
    // Окошко, перетекающее каплей (render/LiquidMorph.h): тело — между прямоугольником и эллипсом, бока выпуклые, как у капли
    if (blob.w > 0.0)
        d = lerp(d, sdEllipse(p), blob.w);
    int n = (int)blob.x;
    [unroll] for (int i = 0; i < 4; ++i)
    {
        if (i < n)
        {
            float2 q = p - blobs[i].xy;
            q.x -= clamp(q.x, -blobHalf[i], blobHalf[i]); // капсула: круг, растянутый на ±blobHalf
            float c = length(q) - blobs[i].z;
            // Сглаженный минимум раздувает фигуру там, где края двух форм почти совпадают; у кнопки, из которой вытекает
            // окошко, перемычка нужна только со стороны окошка — с другой кнопка не должна надуваться
            float k = blobs[i].w;
            if (blobDir[i].z > 0.0)
                k *= smoothstep(-blobDir[i].z, blobDir[i].z, dot(p - blobs[i].xy, blobDir[i].xy));
            d = k > 0.001 ? smin(d, c, k) : min(d, c);
        }
    }
    return d;
}

// Глубина для линзы у угла, скруглённого меньше кромки: «мягкий минимум» расстояний до двух ближайших сторон.
// У настоящего SDF линии равной глубины внутри угла радиуса r — дуги радиуса r − t: за пару пикселей они становятся
// острыми, полосы, которые линза сжимает вдоль края, ломаются в острый внутренний угол («рамка» и «пузырь» в углу,
// шов по диагонали). Мягкий минимум с шириной k = 4·r·(1 − 2^(−1/n)) проходит через ту же точку угла на диагонали
// и почти совпадает с краем (отличие ~0.1 px), а внутри его линии остаются скруглёнными на всю глубину кромки
float lensDepth(float2 p)
{
    float2 halfSize = rect.zw * 0.5;
    float2 h = halfSize - abs(p - (rect.xy + halfSize));
    float r = min(shape.x, min(halfSize.x, halfSize.y));
    float cut = r * (1.0 - pow(2.0, -1.0 / shape.y));        // отступ угла от сторон по диагонали
    float k = max(4.0 * cut, 1e-3);                           // ширина поворота линий равной глубины
    float s = max(k - abs(h.x - h.y), 0.0) / k;
    return min(h.x, h.y) - s * s * cut;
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

// sRGB ↔ CIELAB (D65). Материал окон Tahoe [M] (галерея «Изменить элементы управления», Mac пользователя):
// размытые обои, у которых светлота сжата в светлый диапазон, а оттенок держится по Lab — поэтому синий
// под окном становится лавандовым, а не голубым, как при смешивании с белым в RGB
float3 srgbToLinear(float3 c)
{
    c = saturate(c);
    return c <= 0.04045 ? c / 12.92 : pow((c + 0.055) / 1.055, 2.4);
}

float3 linearToSrgb(float3 c)
{
    c = saturate(c);
    return c <= 0.0031308 ? c * 12.92 : 1.055 * pow(c, 1.0 / 2.4) - 0.055;
}

// Нормальное распределение: Φ(z) через erf (приближение Винницкого, ошибка ~1e-4)
float normalCdf(float z)
{
    float x = z * 0.70710678;
    float x2 = x * x;
    const float a = 0.147;
    float e = sqrt(1.0 - exp(-x2 * (1.2732395 + a * x2) / (1.0 + a * x2)));
    return 0.5 * (1.0 + (x < 0.0 ? -e : e));
}

float3 labF(float3 t)
{
    t = max(t, 0.0);
    return t > 0.008856 ? pow(t, 1.0 / 3.0) : t * 7.787 + 16.0 / 116.0;
}

float3 labFInv(float3 t)
{
    return t > 0.206893 ? t * t * t : (t - 16.0 / 116.0) / 7.787;
}

static const float3 kWhite = float3(0.95047, 1.0, 1.08883);

float3 toLab(float3 srgb)
{
    float3 l = srgbToLinear(srgb);
    float3 xyz = float3(dot(l, float3(0.4124, 0.3576, 0.1805)), dot(l, float3(0.2126, 0.7152, 0.0722)),
                        dot(l, float3(0.0193, 0.1192, 0.9505))) / kWhite;
    float3 f = labF(xyz);
    return float3(116.0 * f.y - 16.0, 500.0 * (f.x - f.y), 200.0 * (f.y - f.z));
}

float3 fromLab(float3 lab)
{
    float fy = (lab.x + 16.0) / 116.0;
    float3 xyz = labFInv(float3(fy + lab.y / 500.0, fy, fy - lab.z / 200.0)) * kWhite;
    float3 l = float3(dot(xyz, float3(3.2406, -1.5372, -0.4986)), dot(xyz, float3(-0.9689, 1.8758, 0.0415)),
                      dot(xyz, float3(0.0557, -0.2040, 1.0570)));
    return linearToSrgb(l);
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
    float clipC = clipCoverage(p);
    if (clipC <= 0.0)
        return float4(0, 0, 0, 0);
    float d = sdShape(p);
    float opacity = shape.z;
    int debugMode = (int)backdrop.w;
    // Капли (сглаженный минимум): в перемычке значение формы — не расстояние до края, по всей её толщине оно около нуля,
    // и кромка с линзой заливали бы перемычку целиком (светлый «крест» в месте отрыва; у Mac перемычка — то же стекло,
    // кромка только по контуру). Делим на длину градиента — расстояние в первом приближении; у обычных форм градиент
    // единичный, и ничего не меняется
    float e = 0.75;
    float2 grad = 0.0;
    if (blob.x > 0.0)
    {
        grad = float2(sdShape(p + float2(e, 0)) - sdShape(p - float2(e, 0)),
                      sdShape(p + float2(0, e)) - sdShape(p - float2(0, e)));
        d /= clamp(length(grad) / (2.0 * e), 0.05, 1.0);
    }

    // --- тень ---
    float shadowRadius = max(extra.y, 0.001);
    float ds = sdShape(p - float2(0, extra.w));
    float sh = saturate(1.0 - ds / shadowRadius);
    // [M] Тень окна Mac — гауссова (размытый контур), а не с квадратичным спадом: тот к радиусу обрывается «ступенькой»
    float shadowA = (blob.y > 0.0 ? normalCdf((blob.z - ds) / blob.y) : sh * sh) * extra.z * opacity;
    // Мягкий правый край [M] (колонка под боковой панелью Системных настроек и тень панели под ней): гаснет вправо по гауссу
    float fadeR = extra3.w > 0.0 ? normalCdf((extra3.z - p.x) / extra3.w) : 1.0;
    shadowA *= fadeR;

    // --- контур сразу за краем (у Tahoe — едва заметная тёмная «тень касания» 1–2 px) ---
    float ow = max(adapt.z, 1.0);
    float outlineA = outline.a * saturate(1.0 - abs(d - ow * 0.5) / (ow * 0.5 + 0.5)) * opacity;

    float coverage = (extra3.x > 0.0 ? smoothstep(0.0, 1.0, saturate(-d / extra3.x)) : saturate(0.5 - d)) * fadeR;
    if (coverage <= 0.0)
    {
        float4 o = float4(outline.rgb * outlineA, outlineA);
        return (o + float4(0, 0, 0, shadowA) * (1.0 - outlineA)) * clipC;
    }

    // --- нормаль (наружу) ---
    if (blob.x <= 0.0)
        grad = float2(sdShape(p + float2(e, 0)) - sdShape(p - float2(e, 0)),
                      sdShape(p + float2(0, e)) - sdShape(p - float2(0, e)));
    float2 n = grad / max(length(grad), 1e-5);

    // --- линза: смещение внутрь по таблице Снелла ---
    float inside = max(-d, 0.0);
    float bezel = max(lens.x, 0.001);
    // Угол, скруглённый меньше ширины кромки (extra3.y — порог: lensCorner·кромка): глубина и направление сдвига — по
    // мягкому минимуму (lensDepth), а не по настоящему SDF [M] панель Bluetooth высотой ~90, угол 14, кромка 24: у SDF
    // по диагонали угла «шов», сжатые полосы ломаются в острый внутренний угол. Переход к обычному SDF — плавный
    // (у плитки, которая раскрывается в панель, угол и кромка меняются на ходу)
    float insideLens = inside;
    float2 nl = n;
    float soft = extra3.y > 0.0 ? saturate((extra3.y - shape.x) / (0.3 * extra3.y)) * (1.0 - blob.w) : 0.0;
    if (soft > 0.0)
    {
        float tl = lensDepth(p);
        float2 gl = -float2(lensDepth(p + float2(e, 0)) - lensDepth(p - float2(e, 0)),
                            lensDepth(p + float2(0, e)) - lensDepth(p - float2(0, e)));
        gl = gl / max(length(gl), 1e-5);
        nl = normalize(lerp(n, gl, soft) + 1e-5);
        insideLens = lerp(inside, max(tl, 0.0), soft);
    }
    float x = saturate(insideLens / bezel);
    float dispPx = lutAt(x) * lens.y * shape.w;
    float2 disp = -nl * dispPx;                 // внутрь
    float lensK = lens.y > 0.0 ? dispPx / max(lens.y * shape.w, 1e-4) : 0.0;

    float2 uv = (p + backdrop.xy + disp) / viewport.zw;
    float lod = tone.x;

    float3 c;
    if (backdrop.z > 0.5)
    {
        c = sampleBlurred(uv, lod);
        if (extra2.x > 0.0) c = lerp(c, sampleBlurred(uv, extra2.y), extra2.x);
        // Хроматическая аберрация: R и B берутся со сдвигом ±ca тем же ядром, что и основной цвет. Раньше здесь была
        // одиночная выборка mip без тента и без слоя ясности — каналы размывались по-разному, и на контрастных
        // линиях под стеклом появлялись зелёные и пурпурные полосы даже при chroma = 0
        if (lens.z > 0.0 && lensK > 0.0)
        {
            float2 ca = disp * lens.z / viewport.zw;
            float3 cr = sampleBlurred(uv + ca, lod), cb = sampleBlurred(uv - ca, lod);
            if (extra2.x > 0.0)
            {
                cr = lerp(cr, sampleBlurred(uv + ca, extra2.y), extra2.x);
                cb = lerp(cb, sampleBlurred(uv - ca, extra2.y), extra2.x);
            }
            float k = saturate(lensK * 2.0);
            c.r = lerp(c.r, cr.r, k);
            c.b = lerp(c.b, cb.b, k);
        }
    }
    else
    {
        c = tint.rgb;
    }
    // «Погружение»: строки фона под формой, растянутые на всю её высоту столбец в столбец, — строка меню продолжает верх
    // развёрнутого окна. По горизонтали — не каждая точка, а цвет фона окна в окрестности ±extend.z px: столбцы (строки
    // усреднены) с весом по расстоянию, и трижды — с весом по близости цвета к найденному (сдвиг среднего к самому частому
    // цвету): буквы, значки и кнопки заголовка — «выбросы» и полос не дают, а граница двух цветов окна (Discord: бордовый
    // слева, чёрный справа) остаётся. extend.w — допуск по цвету (σ, 0–1 sRGB)
    if (extend.w > 0.0 && backdrop.z > 0.5)
    {
        const int kMax = 16;
        float3 col[2 * kMax + 1];
        float valid[2 * kMax + 1]; // точки за краем экрана не в счёт (у края иначе «побеждает» то, что в самом углу окна)
        int rows = (int)extend.y, k = (int)extend.z;
        float stepPx = max(1.0, (float)k / (float)kMax);
        int n = (int)min((float)kMax, ceil((float)k / stepPx));
        float sigmaX = max(1.0, (float)k * 0.5);
        [loop] for (int i = -n; i <= n; ++i)
        {
            float3 s = 0.0;
            float x = (p.x + backdrop.x + (float)i * stepPx) / viewport.z;
            [loop] for (int r = 0; r < rows; ++r)
            {
                float2 q = float2(x, (extend.x + (float)r + 0.5) / viewport.w);
                s += bgTex.SampleLevel(bgSampler, q, 0).rgb;
            }
            col[i + kMax] = s / max((float)rows, 1.0);
            valid[i + kMax] = x >= 0.0 && x <= 1.0 ? 1.0 : 0.0;
        }
        // Начало сдвига — цвет столбца с наибольшей «поддержкой» (сколько рядом столбцов того же цвета, с весом по
        // расстоянию): мода, а не среднее. Среднее фона и букв далеко от обоих — веса всех столбцов гасли до нуля,
        // сдвиг стоял, и в каждой точке оставалось своё среднее: белые полосы над заголовком окна под строкой меню
        // (Lumity «Новый проект • — Запись — Lumity Pro», 03.12.2026)
        float inv = 1.0 / max(extend.w * extend.w, 1e-6);
        float3 m = col[kMax];
        float best = -1.0;
        [loop] for (int a = -n; a <= n; ++a)
        {
            if (valid[a + kMax] < 0.5) continue;
            float dens = 0.0;
            [loop] for (int c2 = -n; c2 <= n; ++c2)
            {
                float d = (float)c2 * stepPx / sigmaX;
                float3 e = col[c2 + kMax] - col[a + kMax];
                dens += exp(-0.5 * d * d - dot(e, e) * inv) * valid[c2 + kMax];
            }
            if (dens > best)
            {
                best = dens;
                m = col[a + kMax];
            }
        }
        [loop] for (int it = 0; it < 3; ++it)
        {
            float3 acc = 0.0;
            float ws = 0.0;
            [loop] for (int b = -n; b <= n; ++b)
            {
                float d = (float)b * stepPx / sigmaX;
                float3 e = col[b + kMax] - m;
                float w = exp(-0.5 * d * d - dot(e, e) * inv) * valid[b + kMax];
                acc += col[b + kMax] * w;
                ws += w;
            }
            if (ws > 1e-5) m = acc / ws;
        }
        c = m;
    }
    // Материал окна: светлота и насыщенность — в Lab (до остальных поправок тона)
    if (labA.w > 0.0)
    {
        float3 lab = toLab(c);
        // labB.z [M] тёмное меню Tahoe: насыщенный фон просвечивает ярче — светлота растёт с хромой фона
        lab = float3(lab.x * labA.x + labA.y + labB.z * length(lab.yz), lab.y * labA.z + labB.x, lab.z * labA.z + labB.y);
        // Окрашивание обоями [M] Spotlight Tahoe: к оттенку прибавляется доля оттенка обоев под всем окном — их средний
        // цвет (верхний уровень mip у середины формы). Над тёплыми обоями стекло теплее даже над их чёрными участками
        if (region.x > 0.0 && backdrop.z > 0.5)
        {
            float3 avg = bgTex.SampleLevel(bgSampler, (rect.xy + rect.zw * 0.5 + backdrop.xy) / viewport.zw, region.y).rgb;
            lab.yz += toLab(avg).yz * region.x;
        }
        // Край окна [M] (несжатые снимки «Системных настроек»): обои окрашивают стекло только «из-за края» окна — доля
        // гауссова пятна σ вокруг точки за окном; внутри стекло сходится к «сердцевине» (у Mac над красными обоями
        // боковая панель красная у верхнего края и почти серая к середине)
        if (edge.x > 0.0)
        {
            float es = edge.x;
            float inside = (normalCdf((edgeRect.z - p.x) / es) - normalCdf((edgeRect.x - p.x) / es)) *
                           (normalCdf((edgeRect.w - p.y) / es) - normalCdf((edgeRect.y - p.y) / es));
            lab = lerp(edge.yzw, lab, saturate(1.0 - inside));
        }
        c = fromLab(lab);
    }

    // --- тон ---
    const float3 W = float3(0.2126, 0.7152, 0.0722);
    float luma = dot(c, W);
    // Насыщенность. Вибрантность [M] (Mac пользователя: насыщенный оранжевый 0.77 остаётся 0.77; руководство Apple:
    // средне насыщенный синий — ×1.5): бледные цвета подкрашиваются сильнее, яркие почти не меняются
    float satK = tone.y;
    if (lift.z > 0.0)
    {
        float mx = max(c.r, max(c.g, c.b)), mn = min(c.r, min(c.g, c.b));
        float s = mx > 1e-3 ? (mx - mn) / mx : 0.0;
        satK = 1.0 + (tone.y - 1.0) * pow(saturate(1.0 - s), lift.z);
    }
    c = lerp(luma.xxx, c, satK);
    // Адаптивность Regular-стекла [M]: яркость фона «сжимается» к среднему уровню —
    // над светлым стекло темнее фона, над тёмным светлее (оттенок и насыщенность сохраняются)
    // Светлый фон сжимается к цели множителем (цвет сохраняется), тёмный — поднимается добавкой серого
    // [M] (Пункт управления над синими обоями: 0.3 → 0.4 почти целиком, насыщенность падает 0.89 → 0.80)
    if (adapt.y > 0.0 || extra2.w > 0.0)
    {
        float l0 = max(dot(c, W), 1e-3);
        if (l0 >= adapt.x)
            c = c * (lerp(l0, adapt.x, adapt.y) / l0);
        else
            c += (adapt.x - l0) * extra2.w;
    }
    // Подъём тёмного [M] тёмное стекло Tahoe: над чёрным оно 45 из 255, над тёмно-серым (59) — 65, над серым (141)
    // почти не меняется. Добавка серого, которая быстро исчезает с яркостью фона (у множителя чёрное остаётся чёрным)
    if (lift.x > 0.0)
        c += lift.x * exp(-max(dot(c, W), 0.0) / max(lift.y, 1e-3));
    c += tone.z;
    c = lerp(c, tint.rgb, tint.a);
    c += tone.w * pow(1.0 - x, 3.0);

    // --- свечение изнутри [A] WWDC25 «Meet Liquid Glass» («материал светится изнутри»), [M] Mac пользователя:
    // под курсором модуль светлеет ровно по всей площади, кромка не меняется. Свет «экраном» — светлее, но не
    // выгорает в белое. Радиус > 0 — пятно вокруг точки (glow.xy), 0 — вся форма
    if (glow.w > 0.0)
    {
        float glowK = glow.w;
        if (glow.z > 0.0)
        {
            float gd = length(p - glow.xy) / glow.z;
            glowK *= exp(-2.0 * gd * gd);
        }
        c = 1.0 - (1.0 - c) * (1.0 - glowK);
    }

    // --- кромка [M, apple-guide-26/cc-full.png] ---
    // Тонкая светящаяся линия цвета фона: фон у самого края, насыщеннее и ярче. Ярче всего там,
    // где край смотрит на свет или прямо от него (вверху слева и внизу справа), почти не видна
    // на перпендикулярной диагонали. Сразу внутри — тончайшая тёмная линия.
    float rimW = max(light.w, 0.001);
    float band = saturate(rimW + 0.5 - inside);         // полоса rimW px со сглаженной внутренней границей
    float inner = saturate(1.0 - abs(inside - rimW - 0.75) / 0.75) * (1.0 - band);
    float2 L = normalize(light.xy);
    float facing = abs(dot(n, L));
    float s = rim2.y + (1.0 - rim2.y) * pow(facing, max(rim2.z, 0.01));
    // Основа кромки: фон сразу за краем (Пункт управления) или сам цвет стекла (Dock [M]: над чёрным 47 → 106,
    // над серым 128 → 168, над белым 221 → 237 — «экран» ≈ 0.3 поверх плашки)
    float3 edge = c;
    if (backdrop.z > 0.5 && extra2.z < 1.0)
        edge = lerp(bgTex.SampleLevel(bgSampler, (p + backdrop.xy + n * 1.0) / viewport.zw, adapt.w).rgb, c, extra2.z);
    float edgeLuma = dot(edge, W);
    edge = lerp(edgeLuma.xxx, edge, rim2.x);            // насыщеннее фона
    // «Плюсом» [M] боковая панель «Системных настроек»: кромка — стекло, сложенное само с собой (в sRGB вдвое ярче по
    // каждому каналу, оттенок стекла сохраняется)
    edge *= 1.0 + labB.w;
    // и ярче — больше там, где край «ловит» свет. Прибавкой (как у Dock и меню) или «экраном» [M] sc-volume-hud:
    // у тёмного стекла кромка — светлая линия даже над чёрным фоном и не выгорает над светлым
    float k = saturate(light.z * s);
    float3 rimC = lerp(edge + k, 1.0 - (1.0 - edge) * (1.0 - k), lens.w);
    // Кромка-свет [M] Dock в тёмном оформлении: прибавка с оттенком стекла, слабее над ярким стеклом — над чистым зелёным синий
    // канал кромки не растёт, над тёмно-фиолетовым она светлая (rimLight в Config.h)
    if (rim3.x > 0.0)
    {
        float top = max(max(edge.r, max(edge.g, edge.b)), 1e-3);
        rimC = edge + rim3.x * (1.0 - rim3.z * saturate(edgeLuma)) * (rim3.y + (1.0 - rim3.y) * edge / top);
    }
    float rimMix = saturate(extra.x * band * s);
    c = lerp(c, rimC, rimMix);
    c *= 1.0 - rim2.w * inner;
    c = saturate(c);

    if (debugMode == 1) c = float3(coverage, x, band);
    else if (debugMode == 2) c = float3(n * 0.5 + 0.5, 0);
    else if (debugMode == 3) c = float3(abs(disp) / max(lens.y * shape.w, 0.001), lensK);
    else if (debugMode == 4) c = (rimMix * s).xxx;

    // Профиль монитора [M] (как у macOS: материал в sRGB, на монитор — пересчитанным): «Системные настройки»
    if (display[0].w > 0.0)
    {
        float3 l = srgbToLinear(c);
        float3 d = saturate(float3(dot(display[0].xyz, l), dot(display[1].xyz, l), dot(display[2].xyz, l)));
        c = pow(d, float3(display[0].w, display[1].w, display[2].w));
    }

    float a = coverage * opacity;
    float4 glass = float4(c * a, a);
    float4 ring = float4(outline.rgb * outlineA, outlineA) * (1.0 - a);
    return (glass + ring + float4(0, 0, 0, shadowA) * (1.0 - a) * (1.0 - outlineA)) * clipC;
}
