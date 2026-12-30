#pragma once
#include "core/Config.h"
#include "render/Device.h"

namespace tahoe {
struct DisplayTransform;
}

namespace tahoe {

// Одна стеклянная фигура. Геометрия — в физических пикселях поверхности.
struct GlassShape {
    RectF rect;
    float radius = 0;
    float cornerExponent = 2.8f;   // 2 — обычная дуга, больше — «непрерывный» угол Apple
    float opacity = 1;
    float blurOverride = -1;       // pt; < 0 — из стиля
    float bezelOverride = -1;
    float refractionOverride = -1;   // множитель линзы; < 0 — из стиля
    float tintBoost = 0;           // добавка к плотности тинта
    float feather = 0;             // px: > 0 — край не резкий, а растворяется внутрь на feather (слой размытия)
    // Мягкий правый край, px поверхности: форма гаснет вправо по гауссу — середина fadeX, σ = fadeSigma (0 — нет)
    float fadeX = 0, fadeSigma = 0;
    // Свечение изнутри (наведение, нажатие): центр и радиус — px поверхности, сила 0..1
    float glowX = 0, glowY = 0, glowRadius = 0, glow = 0;
    // Обрезка прямоугольником, px поверхности (плитки в прокручиваемой части окна); пустой — без обрезки
    RECT clip{};
    // Окно, за краем которого стекло видит обои (GlassStyle::edgeSigma), px поверхности; пустой — без края
    RectF edgeRect{};
    // Стекло считается в sRGB и сразу пересчитывается в профиль монитора (render/ColorProfile.h); nullptr — как есть
    const DisplayTransform* toDisplay = nullptr;
    // Круги, «жидко» слитые с формой (кнопки режимов Spotlight выплывают из строки каплей): центр и радиус — px
    // поверхности; k — ширина перемычки (px): где край круга ближе к уже собранной форме, они перетекают друг в друга
    struct Blob {
        float x = 0, y = 0, r = 0, k = 0;
        float hx = 0; // > 0 — капсула: круг, растянутый по горизонтали на ±hx (кнопка, из которой выплёскивается окошко)
        // soft > 0 — перемычка только в сторону (nx, ny) (единичный вектор): поперёк середины капли она набирается на
        // ±soft px; с другой стороны — без перемычки (сглаженный минимум там раздувал бы кнопку)
        float nx = 0, ny = 0, soft = 0;
    };
    Blob blobs[4];
    int blobCount = 0;
    // Насколько сама фигура — эллипс в rect, а не прямоугольник со скруглёнными углами (0…1): окошко, перетекающее каплей
    // (render/LiquidMorph.h)
    float ellipse = 0;
    // Обрезка формой — скруглённым прямоугольником (остров), px поверхности: clipMode 1 — стекло только внутри, −1 — только
    // снаружи, 0 — без обрезки; clipFeather — мягкость края, px
    RectF clipRect{};
    float clipRadius = 0, clipExponent = 2, clipFeather = 0.5f;
    int clipMode = 0;
};

// Свечение изнутри для GlassPopup::glassShape — в координатах содержимого, px
struct GlassGlow {
    float x = 0, y = 0, radius = 0, amount = 0;
};

// Круги, «жидко» слитые с фигурой GlassPopup::glassShape (GlassShape::blobs) — в координатах содержимого, px
struct GlassBlobs {
    GlassShape::Blob blob[4];
    int count = 0;
    float ellipse = 0; // GlassShape::ellipse
};

struct BackdropView {
    ID3D11ShaderResourceView* srv = nullptr;
    UINT width = 0, height = 0;
    float offsetX = 0, offsetY = 0; // положение поверхности внутри текстуры фона
};

// Цвет развёрнутого окна в строке меню. Поля слева и справа — физические пиксели со значком
// и кнопками заголовка, которые не должны влиять на цвет даже под курсором.
struct ImmersiveBand {
    float firstRow = 2, rows = 5, spread = 48, reject = 0.12f;
    float left = 0, right = 0, opacity = 1;
};

class GlassRenderer {
public:
    // shaderDir — если задан и там есть glass.hlsl, шейдер берётся оттуда (горячая перезагрузка)
    bool init(Device& dev, const std::wstring& shaderDir);
    bool reloadShader();
    const std::wstring& shaderPath() const { return shaderPath_; }

    void draw(ID3D11RenderTargetView* rtv, UINT surfaceW, UINT surfaceH, const BackdropView& bg,
              const GlassStyle& style, const GlassShape& shape, float scale, GlassDebug debug);
    void drawImmersive(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, const ImmersiveBand& band);

private:
    bool compile(const std::string& source);

    Device* dev_ = nullptr;
    std::wstring shaderPath_;
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> ps_;
    ComPtr<ID3D11PixelShader> psRow_, psFill_;
    ComPtr<ID3D11RenderTargetView> rowTarget_;
    ComPtr<ID3D11ShaderResourceView> rowView_;
    UINT rowCapacity_ = 0;
    ComPtr<ID3D11Buffer> cb_;
    ComPtr<ID3D11BlendState> blend_;
    ComPtr<ID3D11SamplerState> sampler_;
    ComPtr<ID3D11RasterizerState> raster_, rasterClip_;
};

} // namespace tahoe
