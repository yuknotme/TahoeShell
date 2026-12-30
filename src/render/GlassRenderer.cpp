#include "render/GlassRenderer.h"
#include "core/Log.h"
#include "render/ColorProfile.h"
#include "core/Paths.h"
#include "resource.h"

#include <d3dcompiler.h>

namespace tahoe {

namespace {

struct alignas(16) GlassCB {
    float rect[4];
    float viewport[4];
    float backdrop[4];
    float shape[4];
    float lens[4];
    float tone[4];
    float tint[4];
    float light[4];
    float extra[4];
    float outline[4];
    float rim2[4];
    float adapt[4];
    float glow[4];
    float lift[4];
    float extra2[4];   // clarity, clarityLod, rimFromGlass, adaptAmountDark
    float labA[4];     // материал окна: светлота ×, +, хрома ×, включено
    float labB[4];     // оттенок материала: a, b; светлота от хромы фона; кромка «плюсом» (rimPlus)
    float extra3[4];   // мягкий край (px), порог угла линзы (px), мягкий правый край: середина и σ (px)
    float edge[4];     // край окна: σ (px), «сердцевина» L, a, b
    float edgeRect[4]; // окно: левый, верхний, правый, нижний край (px поверхности)
    float lut[64];
    float display[12]; // пересчёт в профиль монитора: строки матрицы (линейный sRGB → линейный монитора), w — 1/γ канала
    float extend[4];   // строки фона вместо размытия: первая строка (px), сколько строк, ± px по горизонтали, включено
    float blobs[16];   // круги «жидкого» слияния: x, y, радиус, ширина перемычки (px поверхности)
    float blob[4];     // сколько кругов; σ и разлёт гауссовой тени; доля эллипса в самой фигуре
    float quad[4];     // что закрашивать (x, y, w, h): форма вместе с кругами; w = 0 — rect
    float region[4];   // окрашивание обоями: доля оттенка, уровень mip среднего цвета
    float rim3[4];     // кромка-свет: сила, доля белого, ослабление над ярким стеклом
    float blobHalf[4]; // капли-капсулы: половина прямого участка по горизонтали (0 — круг)
    float blobDir[16]; // перемычка — только в одну сторону: направление x, y, ширина перехода (px; 0 — во все стороны), —
    float clipBox[4];   // обрезка формой: левый, верхний, правый, нижний край (px поверхности)
    float clipShape[4]; // её угол, показатель угла, 1 — внутри / −1 — снаружи / 0 — нет, мягкость края (px)
};
static_assert(sizeof(GlassCB) % 16 == 0);

std::string loadResourceText(int id) {
    HMODULE mod = GetModuleHandleW(nullptr);
    HRSRC res = FindResourceW(mod, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10) /*RT_RCDATA*/);
    if (!res) return {};
    HGLOBAL h = LoadResource(mod, res);
    DWORD size = SizeofResource(mod, res);
    const char* data = static_cast<const char*>(LockResource(h));
    return data ? std::string(data, size) : std::string{};
}

// Смещение выборки фона по закону Снелла для выпуклого сквиркла (kube.io, n = 1.5).
// x = 0 — край формы, x = 1 — конец кромки. Возвращает максимум (px), out — нормированная таблица.
float snellTable(float thicknessPx, float bezelPx, float ior, float out[64]) {
    float raw[64];
    float maxD = 0;
    for (int i = 0; i < 64; ++i) {
        double x = std::max(1e-3, i / 63.0);
        double u = 1.0 - std::pow(1.0 - x, 4.0);
        double f = std::pow(u, 0.25);                                 // высота / T
        double fp = std::pow(std::max(u, 1e-9), -0.75) * std::pow(1.0 - x, 3.0); // df/dx
        double slope = (thicknessPx / std::max(1.0f, bezelPx)) * fp;
        double t1 = std::atan(slope);
        double t2 = std::asin(std::sin(t1) / ior);
        double d = thicknessPx * f * std::tan(t1 - t2);
        raw[i] = (float)d;
        maxD = std::max(maxD, raw[i]);
    }
    for (int i = 0; i < 64; ++i) out[i] = maxD > 0 ? raw[i] / maxD : 0.0f;
    return maxD;
}

// Профиль «полка» [M]: d = 1 на x < p, дальше (1 − (x − p)/(1 − p))^3 — быстрый спад с длинным хвостом.
// Максимум — толщина (в px), возвращается как maxD.
float plateauTable(float thicknessPx, float p, float out[64]) {
    p = std::clamp(p, 0.0f, 0.95f);
    for (int i = 0; i < 64; ++i) {
        float x = i / 63.0f;
        float s = x <= p ? 0.0f : (x - p) / (1.0f - p);
        float f = 1.0f - s;
        out[i] = f * f * f;
    }
    return thicknessPx;
}

// Плавный профиль [M] Dock Tahoe (малый Dock: 13, 11, 6, 3, 1.5 px на 1, 4, 6, 8, 12 px от края при кромке 12.5):
// d = 1 − smoothstep(x) = 1 − 3x² + 2x³ — без излома, «полка» у края и мягкий спад к концу кромки.
float smoothTable(float thicknessPx, float out[64]) {
    for (int i = 0; i < 64; ++i) {
        float x = i / 63.0f;
        out[i] = 1.0f - (3.0f * x * x - 2.0f * x * x * x);
    }
    return thicknessPx;
}

// Профиль из таблицы [M] (lensTable в theme.json): n значений через равные шаги от края (x = 0) до конца кромки
// (x = 1), пересчёт в 64 точки линейной интерполяцией. Максимум — смещение у края (px).
float tableLut(const GlassStyle& style, float edgePx, float out[64]) {
    const int n = std::max(2, style.lensTableSize);
    for (int i = 0; i < 64; ++i) {
        const float f = i / 63.0f * (n - 1);
        const int a = std::min((int)f, n - 2);
        const float t = f - a;
        out[i] = style.lensTable[a] + (style.lensTable[a + 1] - style.lensTable[a]) * t;
    }
    return edgePx;
}

} // namespace

bool GlassRenderer::init(Device& dev, const std::wstring& shaderDir) {
    dev_ = &dev;
    if (!shaderDir.empty() && fileExists(shaderDir + L"\\glass.hlsl")) shaderPath_ = shaderDir + L"\\glass.hlsl";

    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(GlassCB);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(dev.d3d->CreateBuffer(&bd, nullptr, &cb_))) return false;

    D3D11_BLEND_DESC blend{};
    auto& rt = blend.RenderTarget[0];
    rt.BlendEnable = TRUE;
    rt.SrcBlend = D3D11_BLEND_ONE;
    rt.DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
    rt.BlendOp = D3D11_BLEND_OP_ADD;
    rt.SrcBlendAlpha = D3D11_BLEND_ONE;
    rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    dev.d3d->CreateBlendState(&blend, &blend_);

    D3D11_SAMPLER_DESC sd{};
    sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
    sd.AddressU = sd.AddressV = sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
    sd.MaxLOD = D3D11_FLOAT32_MAX;
    dev.d3d->CreateSamplerState(&sd, &sampler_);

    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    dev.d3d->CreateRasterizerState(&rd, &raster_);
    rd.ScissorEnable = TRUE; // фигура, обрезанная прямоугольником (плитки в прокручиваемой области окна)
    dev.d3d->CreateRasterizerState(&rd, &rasterClip_);

    return reloadShader();
}

bool GlassRenderer::reloadShader() {
    std::string src;
    if (!shaderPath_.empty()) {
        bool ok = false;
        src = readFileUtf8(shaderPath_, &ok);
        if (!ok) src.clear();
    }
    if (src.empty()) src = loadResourceText(IDR_GLASS_HLSL);
    if (src.empty()) {
        TLOG("glass: no shader source");
        return false;
    }
    return compile(src);
}

bool GlassRenderer::compile(const std::string& source) {
    auto build = [&](const char* entry, const char* target, ComPtr<ID3DBlob>& out) {
        ComPtr<ID3DBlob> err;
        HRESULT hr = D3DCompile(source.data(), source.size(), "glass.hlsl", nullptr, nullptr, entry, target,
                                D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &out, &err);
        if (FAILED(hr)) {
            TLOG("glass: compile %s failed: %s", entry, err ? (const char*)err->GetBufferPointer() : "?");
            return false;
        }
        return true;
    };
    ComPtr<ID3DBlob> vsb, psb;
    if (!build("VSMain", "vs_5_0", vsb) || !build("PSMain", "ps_5_0", psb)) return false;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    if (FAILED(dev_->d3d->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs))) return false;
    if (FAILED(dev_->d3d->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps))) return false;
    ComPtr<ID3DBlob> rowCode, fillCode;
    ComPtr<ID3D11PixelShader> row, fill;
    if (!build("PSImmersiveRow", "ps_5_0", rowCode) || !build("PSImmersiveFill", "ps_5_0", fillCode)) return false;
    if (FAILED(dev_->d3d->CreatePixelShader(rowCode->GetBufferPointer(), rowCode->GetBufferSize(), nullptr, &row)) ||
        FAILED(dev_->d3d->CreatePixelShader(fillCode->GetBufferPointer(), fillCode->GetBufferSize(), nullptr, &fill))) return false;
    psRow_ = row;
    psFill_ = fill;
    vs_ = vs;
    ps_ = ps;
    TLOG("glass: shader compiled");
    return true;
}

void GlassRenderer::drawImmersive(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, const ImmersiveBand& band) {
    if (!rtv || !bg.srv || !w || !h || !bg.width || !bg.height || !vs_ || !psRow_ || !psFill_ || band.opacity <= 0) return;
    // Одна строка на весь рендерер. На мониторах разной ширины повторно используем самую широкую.
    if (rowCapacity_ < w) {
        D3D11_TEXTURE2D_DESC d{};
        d.Width = w;
        d.Height = d.ArraySize = d.MipLevels = d.SampleDesc.Count = 1;
        d.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
        d.Usage = D3D11_USAGE_DEFAULT;
        d.BindFlags = D3D11_BIND_RENDER_TARGET | D3D11_BIND_SHADER_RESOURCE;
        ComPtr<ID3D11Texture2D> row;
        ComPtr<ID3D11ShaderResourceView> view;
        ComPtr<ID3D11RenderTargetView> target;
        if (FAILED(dev_->d3d->CreateTexture2D(&d, nullptr, &row)) ||
            FAILED(dev_->d3d->CreateRenderTargetView(row.Get(), nullptr, &target)) ||
            FAILED(dev_->d3d->CreateShaderResourceView(row.Get(), nullptr, &view))) return;
        rowTarget_ = std::move(target);
        rowView_ = std::move(view);
        rowCapacity_ = w;
    }
    GlassCB cb{};
    cb.rect[2] = cb.viewport[0] = (float)w;
    cb.rect[3] = cb.viewport[1] = (float)h;
    cb.viewport[2] = (float)bg.width;
    cb.viewport[3] = (float)bg.height;
    const float padLimit = std::floor((float)(bg.width - 1) * 0.47f);
    cb.shape[0] = std::clamp(std::ceil(band.left), 0.0f, padLimit);
    cb.shape[1] = (float)bg.width - 1 - std::clamp(std::ceil(band.right), 0.0f, padLimit);
    cb.shape[2] = std::clamp(band.opacity, 0.0f, 1.0f);
    cb.extend[0] = std::clamp(std::floor(band.firstRow), 0.0f, (float)bg.height - 1);
    cb.extend[1] = std::clamp(std::round(band.rows), 1.0f, std::min(12.0f, (float)bg.height - cb.extend[0]));
    cb.extend[2] = std::clamp(std::round(band.spread), 0.0f, 192.0f);
    cb.extend[3] = band.reject > 0 ? band.reject : 100.0f;
    auto* ctx = dev_->ctx.Get();
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    memcpy(m.pData, &cb, sizeof(cb));
    ctx->Unmap(cb_.Get(), 0);
    D3D11_VIEWPORT vp{0, 0, (float)w, 1, 0, 1};
    ctx->RSSetState(raster_.Get());
    ctx->RSSetViewports(1, &vp);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->IASetInputLayout(nullptr);
    ctx->VSSetShader(vs_.Get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, cb_.GetAddressOf());
    ctx->PSSetConstantBuffers(0, 1, cb_.GetAddressOf());
    ctx->OMSetBlendState(nullptr, nullptr, 0xFFFFFFFF);
    ctx->OMSetRenderTargets(1, rowTarget_.GetAddressOf(), nullptr);
    ctx->PSSetShader(psRow_.Get(), nullptr, 0);
    ctx->PSSetShaderResources(0, 1, &bg.srv);
    ctx->Draw(4, 0);

    vp.Height = (float)h;
    ctx->RSSetViewports(1, &vp);
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    ctx->OMSetBlendState(blend_.Get(), nullptr, 0xFFFFFFFF);
    ctx->PSSetShader(psFill_.Get(), nullptr, 0);
    ctx->PSSetShaderResources(0, 1, rowView_.GetAddressOf());
    ctx->Draw(4, 0);
    ID3D11ShaderResourceView* none = nullptr;
    ctx->PSSetShaderResources(0, 1, &none);
}

void GlassRenderer::draw(ID3D11RenderTargetView* rtv, UINT surfaceW, UINT surfaceH, const BackdropView& bg,
                         const GlassStyle& style, const GlassShape& s, float scale, GlassDebug debug) {
    if (!vs_ || !ps_ || s.rect.w <= 0 || s.rect.h <= 0) return;
    auto* ctx = dev_->ctx.Get();

    GlassCB cb{};
    const float blurPt = s.blurOverride >= 0 ? s.blurOverride : style.blur;
    const float bezelPt = s.bezelOverride >= 0 ? s.bezelOverride : style.bezel;
    const float refrScale = s.refractionOverride >= 0 ? s.refractionOverride : style.refraction;
    float blurPx = blurPt * scale;
    // Крупное стекло мутнее [M] (Пункт управления: плитка и панель 82 px — 5, панель 180 px — ~6.5)
    if (s.blurOverride < 0 && style.blurRatio > 0) blurPx = std::max(blurPx, style.blurRatio * std::min(s.rect.w, s.rect.h));
    const float lod = blurPx > 1.0f ? std::log2(blurPx) : 0.0f;
    const float angle = style.lightAngle * (float)kPi / 180.0f;

    float r[4] = {s.rect.x, s.rect.y, s.rect.w, s.rect.h};
    memcpy(cb.rect, r, sizeof(r));
    cb.viewport[0] = (float)surfaceW;
    cb.viewport[1] = (float)surfaceH;
    cb.viewport[2] = (float)std::max(1u, bg.width);
    cb.viewport[3] = (float)std::max(1u, bg.height);
    cb.backdrop[0] = bg.offsetX;
    cb.backdrop[1] = bg.offsetY;
    cb.backdrop[2] = bg.srv ? 1.0f : 0.0f;
    cb.backdrop[3] = (float)(int)debug;
    cb.shape[0] = s.radius;
    cb.shape[1] = s.cornerExponent;
    cb.shape[2] = s.opacity;
    cb.shape[3] = refrScale;
    // Толщина ограничена размером фигуры: тонкая капсула не может быть толще своей половины
    const float minSide = std::min(s.rect.w, s.rect.h);
    float bezelPx = style.bezelRatio > 0 && s.bezelOverride < 0 ? style.bezelRatio * minSide : bezelPt * scale;
    if (style.bezelMax > 0 && s.bezelOverride < 0) bezelPx = std::min(bezelPx, style.bezelMax * scale);
    bezelPx = std::min(bezelPx, minSide * 0.5f);
    const bool table = style.lensProfile == 3 && style.lensTableSize >= 2;
    // У профиля-таблицы смещение у края — не толщина: Tahoe берёт картинку и с другой половины формы [M]
    const float thickRaw = style.thicknessRatio > 0 ? style.thicknessRatio * minSide : style.thickness * scale;
    const float thickPx = table ? std::min(style.thickness * scale, style.thicknessRatio > 0 ? style.thicknessRatio * minSide : 1e9f)
                                : std::min(thickRaw, minSide * 0.5f);
    cb.lens[0] = bezelPx;
    cb.lens[1] = table                    ? tableLut(style, thickPx, cb.lut)
                 : style.lensProfile == 1 ? plateauTable(thickPx, style.lensPlateau, cb.lut)
                 : style.lensProfile == 2 ? smoothTable(thickPx, cb.lut)
                                          : snellTable(thickPx, bezelPx, style.ior, cb.lut);
    cb.lens[2] = style.chroma;
    cb.lens[3] = style.rimScreen;
    cb.tone[0] = lod;
    cb.tone[1] = style.saturation;
    cb.tone[2] = style.brightness;
    cb.tone[3] = style.innerGlow;
    cb.tint[0] = style.tint.r;
    cb.tint[1] = style.tint.g;
    cb.tint[2] = style.tint.b;
    cb.tint[3] = std::clamp(style.tint.a + s.tintBoost, 0.0f, 1.0f);
    cb.light[0] = std::cos(angle);
    cb.light[1] = std::sin(angle);
    cb.light[2] = style.specular;
    cb.light[3] = style.rimWidth * scale;
    cb.extra[0] = style.rim;
    // Гауссова тень: поле под неё (вершинный шейдер берёт 2·extra.y) — 3σ и запас контура
    cb.extra[1] = style.shadowSigma > 0 ? (style.shadowSigma * 1.5f + std::max(0.0f, style.shadowSpread) * 0.5f) * scale : style.shadowRadius * scale;
    cb.blob[1] = style.shadowSigma * scale;
    cb.blob[2] = style.shadowSpread * scale;
    cb.extra[2] = style.shadowOpacity;
    cb.extra[3] = style.shadowOffsetY * scale;
    cb.outline[0] = style.outline.r;
    cb.outline[1] = style.outline.g;
    cb.outline[2] = style.outline.b;
    cb.outline[3] = style.outline.a;
    cb.rim2[0] = style.rimSaturation;
    cb.rim2[1] = style.rimBase;
    cb.rim2[2] = style.rimPower;
    cb.rim2[3] = style.innerLine;
    cb.adapt[0] = style.adaptTarget;
    cb.adapt[1] = style.adaptAmount;
    cb.adapt[2] = style.outlineWidth * scale;
    cb.adapt[3] = style.rimLod;
    cb.glow[0] = s.glowX;
    cb.glow[1] = s.glowY;
    cb.glow[2] = s.glowRadius;
    cb.glow[3] = std::clamp(s.glow, 0.0f, 1.0f);
    cb.lift[0] = style.lift;
    cb.lift[1] = style.liftWidth;
    cb.lift[2] = style.vibrance;
    const float clarityPx = style.clarityBlur * scale;
    cb.extra2[0] = std::clamp(style.clarity, 0.0f, 1.0f);
    cb.extra2[1] = clarityPx > 1.0f ? std::log2(clarityPx) : 0.0f;
    cb.extra2[2] = std::clamp(style.rimFromGlass, 0.0f, 1.0f);
    cb.extra2[3] = style.adaptAmountDark < 0 ? style.adaptAmount : std::clamp(style.adaptAmountDark, 0.0f, 1.0f);
    cb.labA[0] = style.labScale;
    cb.labA[1] = style.labOffset;
    cb.labA[2] = style.labChroma;
    cb.labA[3] = style.labScale > 0 ? 1.0f : 0.0f;
    cb.labB[0] = style.labTintA;
    cb.labB[1] = style.labTintB;
    cb.labB[2] = style.labChromaLight;
    cb.labB[3] = std::max(0.0f, style.rimPlus);
    cb.rim3[0] = std::max(0.0f, style.rimLight);
    cb.rim3[1] = std::clamp(style.rimLightWhite, 0.0f, 1.0f);
    cb.rim3[2] = std::clamp(style.rimLightFade, 0.0f, 1.0f);
    if (style.regionTint > 0) {
        const float regionPx = style.regionBlur > 0 ? style.regionBlur * scale : std::max(s.rect.w, s.rect.h);
        cb.region[0] = style.regionTint;
        cb.region[1] = std::log2(std::max(2.0f, regionPx));
    }
    if (s.toDisplay) {
        for (int row = 0; row < 3; ++row) {
            for (int k = 0; k < 3; ++k) cb.display[row * 4 + k] = s.toDisplay->m[row * 3 + k];
            cb.display[row * 4 + 3] = 1.0f / std::max(0.1f, s.toDisplay->gamma[row]);
        }
    }
    if (s.clipMode != 0) {
        cb.clipBox[0] = s.clipRect.x;
        cb.clipBox[1] = s.clipRect.y;
        cb.clipBox[2] = s.clipRect.right();
        cb.clipBox[3] = s.clipRect.bottom();
        cb.clipShape[0] = s.clipRadius;
        cb.clipShape[1] = s.clipExponent;
        cb.clipShape[2] = s.clipMode > 0 ? 1.0f : -1.0f;
        cb.clipShape[3] = s.clipFeather;
    }
    if (s.blobCount > 0) {
        // Круги слияния и общий прямоугольник, который закрашивает шейдер (с ними форма выходит за rect)
        const int n = std::min(s.blobCount, 4);
        float x0 = s.rect.x, y0 = s.rect.y, x1 = s.rect.right(), y1 = s.rect.bottom(), kMax = 0;
        for (int i = 0; i < n; ++i) {
            const GlassShape::Blob& b = s.blobs[i];
            cb.blobs[i * 4] = b.x;
            cb.blobs[i * 4 + 1] = b.y;
            cb.blobs[i * 4 + 2] = b.r;
            cb.blobs[i * 4 + 3] = std::max(0.0f, b.k);
            cb.blobHalf[i] = std::max(0.0f, b.hx);
            cb.blobDir[i * 4] = b.nx;
            cb.blobDir[i * 4 + 1] = b.ny;
            cb.blobDir[i * 4 + 2] = std::max(0.0f, b.soft);
            x0 = std::min(x0, b.x - b.hx - b.r);
            y0 = std::min(y0, b.y - b.r);
            x1 = std::max(x1, b.x + b.hx + b.r);
            y1 = std::max(y1, b.y + b.r);
            kMax = std::max(kMax, b.k);
        }
        cb.blob[0] = (float)n;
        cb.quad[0] = x0 - kMax;
        cb.quad[1] = y0 - kMax;
        cb.quad[2] = x1 - x0 + kMax * 2;
        cb.quad[3] = y1 - y0 + kMax * 2;
    }
    cb.blob[3] = std::clamp(s.ellipse, 0.0f, 1.0f);
    cb.extra3[0] = std::max(0.0f, s.feather);
    cb.extra3[1] = style.lensCorner > 0 ? style.lensCorner * bezelPx : 0.0f;
    cb.extra3[2] = s.fadeX;
    cb.extra3[3] = std::max(0.0f, s.fadeSigma);
    if (style.edgeSigma > 0 && s.edgeRect.w > 0 && s.edgeRect.h > 0) {
        cb.edge[0] = style.edgeSigma * scale;
        cb.edge[1] = style.edgeL;
        cb.edge[2] = style.edgeA;
        cb.edge[3] = style.edgeB;
        cb.edgeRect[0] = s.edgeRect.x;
        cb.edgeRect[1] = s.edgeRect.y;
        cb.edgeRect[2] = s.edgeRect.right();
        cb.edgeRect[3] = s.edgeRect.bottom();
    }

    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    memcpy(m.pData, &cb, sizeof(cb));
    ctx->Unmap(cb_.Get(), 0);

    D3D11_VIEWPORT vp{0, 0, (float)surfaceW, (float)surfaceH, 0, 1};
    ctx->RSSetViewports(1, &vp);
    const bool clip = s.clip.right > s.clip.left && s.clip.bottom > s.clip.top;
    ctx->RSSetState(clip ? rasterClip_.Get() : raster_.Get());
    if (clip) ctx->RSSetScissorRects(1, &s.clip);
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    const float blendFactor[4] = {0, 0, 0, 0};
    ctx->OMSetBlendState(blend_.Get(), blendFactor, 0xFFFFFFFF);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLESTRIP);
    ctx->IASetInputLayout(nullptr);
    ctx->VSSetShader(vs_.Get(), nullptr, 0);
    ctx->PSSetShader(ps_.Get(), nullptr, 0);
    ctx->VSSetConstantBuffers(0, 1, cb_.GetAddressOf());
    ctx->PSSetConstantBuffers(0, 1, cb_.GetAddressOf());
    ID3D11ShaderResourceView* srv = bg.srv;
    ctx->PSSetShaderResources(0, 1, &srv);
    ctx->PSSetSamplers(0, 1, sampler_.GetAddressOf());
    ctx->Draw(4, 0);
    ID3D11ShaderResourceView* none = nullptr;
    ctx->PSSetShaderResources(0, 1, &none);
}

} // namespace tahoe
