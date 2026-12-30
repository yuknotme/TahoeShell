#include "render/IslandShape.h"
#include "core/Config.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "resource.h"

#include <d3dcompiler.h>

namespace tahoe {

namespace {

struct alignas(16) IslandCB {
    float viewport[4];
    float body[4];
    float corner[4];
    float bubble[4];
    float other[4];
    float outer[4];
    float shadow[4];
    float fill[4];
    float rim[4];
};
static_assert(sizeof(IslandCB) % 16 == 0);

std::string resourceText(int id) {
    HMODULE mod = GetModuleHandleW(nullptr);
    HRSRC res = FindResourceW(mod, MAKEINTRESOURCEW(id), MAKEINTRESOURCEW(10) /*RT_RCDATA*/);
    if (!res) return {};
    HGLOBAL h = LoadResource(mod, res);
    const char* data = static_cast<const char*>(LockResource(h));
    return data ? std::string(data, SizeofResource(mod, res)) : std::string{};
}

} // namespace

bool IslandShape::init(Device& dev, const std::wstring& shaderDir) {
    dev_ = &dev;
    if (!shaderDir.empty() && fileExists(shaderDir + L"\\island.hlsl")) shaderPath_ = shaderDir + L"\\island.hlsl";
    D3D11_BUFFER_DESC bd{};
    bd.ByteWidth = sizeof(IslandCB);
    bd.Usage = D3D11_USAGE_DYNAMIC;
    bd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
    bd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
    if (FAILED(dev.d3d->CreateBuffer(&bd, nullptr, &cb_))) return false;
    D3D11_BLEND_DESC blend{};
    auto& rt = blend.RenderTarget[0];
    rt.BlendEnable = TRUE;
    rt.SrcBlend = rt.SrcBlendAlpha = D3D11_BLEND_ONE;
    rt.DestBlend = rt.DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
    rt.BlendOp = rt.BlendOpAlpha = D3D11_BLEND_OP_ADD;
    rt.RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
    dev.d3d->CreateBlendState(&blend, &blend_);
    D3D11_RASTERIZER_DESC rd{};
    rd.FillMode = D3D11_FILL_SOLID;
    rd.CullMode = D3D11_CULL_NONE;
    dev.d3d->CreateRasterizerState(&rd, &raster_);
    return reloadShader();
}

bool IslandShape::reloadShader() {
    if (!dev_) return false;
    std::string src;
    if (!shaderPath_.empty()) {
        bool ok = false;
        src = readFileUtf8(shaderPath_, &ok);
        if (!ok) src.clear();
    }
    if (src.empty()) src = resourceText(IDR_ISLAND_HLSL);
    if (src.empty()) {
        TLOG("island: no shader source");
        return false;
    }
    auto build = [&](const char* entry, const char* target, ComPtr<ID3DBlob>& out) {
        ComPtr<ID3DBlob> err;
        if (FAILED(D3DCompile(src.data(), src.size(), "island.hlsl", nullptr, nullptr, entry, target, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &out, &err))) {
            TLOG("island: compile %s failed: %s", entry, err ? (const char*)err->GetBufferPointer() : "?");
            return false;
        }
        return true;
    };
    ComPtr<ID3DBlob> vsb, psb;
    if (!build("VSMain", "vs_5_0", vsb) || !build("PSMain", "ps_5_0", psb)) return false;
    ComPtr<ID3D11VertexShader> vs;
    ComPtr<ID3D11PixelShader> ps;
    if (FAILED(dev_->d3d->CreateVertexShader(vsb->GetBufferPointer(), vsb->GetBufferSize(), nullptr, &vs)) ||
        FAILED(dev_->d3d->CreatePixelShader(psb->GetBufferPointer(), psb->GetBufferSize(), nullptr, &ps)))
        return false;
    vs_ = vs;
    ps_ = ps;
    return true;
}

void IslandShape::draw(ID3D11RenderTargetView* rtv, UINT width, UINT height, const Params& p) {
    if (!vs_ || !ps_ || !rtv || p.height <= 0.05f) return;
    auto* ctx = dev_->ctx.Get();
    IslandCB cb{};
    const float vp[4] = {(float)width, (float)height, p.screenTop, p.shapeTop};
    const float body[4] = {p.centerX, p.width, p.height, p.drop};
    const float corner[4] = {p.radius, p.exponent, p.shoulder, 0};
    const float bubble[4] = {p.bubbleX, p.bubbleY, p.bubbleR, p.goo};
    const float shadow[4] = {p.shadowOpacity, p.shadowSigma, p.shadowOffsetY, 0};
    const float fill[4] = {p.fill[0], p.fill[1], p.fill[2], p.opacity};
    const float rim[4] = {p.rimOpacity, p.rimWidth, 0, 0};
    memcpy(cb.viewport, vp, sizeof(vp));
    memcpy(cb.body, body, sizeof(body));
    memcpy(cb.corner, corner, sizeof(corner));
    memcpy(cb.bubble, bubble, sizeof(bubble));
    const float other[4]={p.otherX,p.otherY,p.otherR,p.goo};
    memcpy(cb.other,other,sizeof(other));
    const float outer[4]={p.outerX,p.outerY,p.outerR,p.goo};
    memcpy(cb.outer,outer,sizeof(outer));
    memcpy(cb.shadow, shadow, sizeof(shadow));
    memcpy(cb.fill, fill, sizeof(fill));
    memcpy(cb.rim, rim, sizeof(rim));
    D3D11_MAPPED_SUBRESOURCE m{};
    if (FAILED(ctx->Map(cb_.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &m))) return;
    memcpy(m.pData, &cb, sizeof(cb));
    ctx->Unmap(cb_.Get(), 0);
    D3D11_VIEWPORT v{0, 0, (float)width, (float)height, 0, 1};
    ctx->RSSetViewports(1, &v);
    ctx->RSSetState(raster_.Get());
    ctx->OMSetRenderTargets(1, &rtv, nullptr);
    const float bf[4] = {0, 0, 0, 0};
    ctx->OMSetBlendState(blend_.Get(), bf, 0xffffffff);
    ctx->IASetInputLayout(nullptr);
    ctx->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
    ctx->VSSetShader(vs_.Get(), nullptr, 0);
    ctx->PSSetShader(ps_.Get(), nullptr, 0);
    ctx->PSSetConstantBuffers(0, 1, cb_.GetAddressOf());
    ctx->Draw(3, 0);
}

} // namespace tahoe
