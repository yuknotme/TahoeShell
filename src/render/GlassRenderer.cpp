#include "render/GlassRenderer.h"
#include "core/Log.h"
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
    vs_ = vs;
    ps_ = ps;
    TLOG("glass: shader compiled");
    return true;
}

void GlassRenderer::draw(ID3D11RenderTargetView* rtv, UINT surfaceW, UINT surfaceH, const BackdropView& bg,
                         const GlassStyle& style, const GlassShape& s, float scale, GlassDebug debug) {
    if (!vs_ || !ps_ || s.rect.w <= 0 || s.rect.h <= 0) return;
    auto* ctx = dev_->ctx.Get();

    GlassCB cb{};
    const float blurPt = s.blurOverride >= 0 ? s.blurOverride : style.blur;
    const float bezelPt = s.bezelOverride >= 0 ? s.bezelOverride : style.bezel;
    const float refrPt = s.refractionOverride >= 0 ? s.refractionOverride : style.refraction;
    const float blurPx = blurPt * scale;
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
    cb.shape[3] = scale;
    cb.lens[0] = bezelPt * scale;
    cb.lens[1] = refrPt * scale;
    cb.lens[2] = style.refractionPower;
    cb.lens[3] = style.chroma;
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
    cb.light[3] = style.specularWidth * scale;
    cb.extra[0] = style.edgeHighlight;
    cb.extra[1] = style.shadowRadius * scale;
    cb.extra[2] = style.shadowOpacity;
    cb.extra[3] = style.shadowOffsetY * scale;

    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    memcpy(m.pData, &cb, sizeof(cb));
    ctx->Unmap(cb_.Get(), 0);

    D3D11_VIEWPORT vp{0, 0, (float)surfaceW, (float)surfaceH, 0, 1};
    ctx->RSSetViewports(1, &vp);
    ctx->RSSetState(raster_.Get());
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
