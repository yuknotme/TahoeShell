#pragma once
#include "render/Device.h"

namespace tahoe {

// Силуэт «Острова» на GPU (shaders/island.hlsl): вырез с «непрерывными» углами и вогнутыми плечами, «капля» второй
// активности, тень и кромка — одним проходом. Геометрия — в пикселях поверхности
class IslandShape {
public:
    struct Params {
        float screenTop = 0;              // где верхний край экрана в поверхности, px
        float shapeTop = 0;               // верх формы от верха экрана, px: > 0 — отдельная форма с зазором, 0 — вырез у края
        float centerX = 0, width = 0, height = 0, drop = 0; // drop — сдвиг вниз всего острова (уход «за край»)
        float radius = 0, exponent = 2.6f, shoulder = 0;
        float bubbleX = 0, bubbleY = 0, bubbleR = 0, goo = 0;
        float otherX=0, otherY=0, otherR=0;
        float outerX=0, outerY=0, outerR=0;
        float shadowOpacity = 0, shadowSigma = 1, shadowOffsetY = 0;
        float fill[3] = {0, 0, 0};
        float opacity = 1;
        float rimOpacity = 0, rimWidth = 1;
    };
    // shaderDir — если там есть island.hlsl, шейдер берётся оттуда (горячая перезагрузка)
    bool init(Device& dev, const std::wstring& shaderDir);
    bool reloadShader();
    void draw(ID3D11RenderTargetView* rtv, UINT width, UINT height, const Params& p);

private:
    Device* dev_ = nullptr;
    std::wstring shaderPath_;
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> ps_;
    ComPtr<ID3D11Buffer> cb_;
    ComPtr<ID3D11BlendState> blend_;
    ComPtr<ID3D11RasterizerState> raster_;
};

} // namespace tahoe
