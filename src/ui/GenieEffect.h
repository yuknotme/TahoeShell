#pragma once
#include "core/Config.h"
#include "render/Surface.h"

namespace tahoe {

// «Джинн» при сворачивании окна (как в macOS): снимок окна вытягивается в воронку к своему месту в Dock
// и втягивается в него. Отдельное окно поверх всего, прозрачное для мыши; картинка — сетка с текстурой
// кадра окна, вершины считаются на CPU каждый кадр (сетка маленькая), рисует D3D11.
class GenieEffect {
public:
    void init(Device& dev, Config& cfg, std::function<void()> requestFrame);
    void destroy();

    // frame — кадр окна (копия, которой владеет эффект), crop — видимая часть окна в пикселях кадра,
    // from — где окно стояло на экране, to — место в Dock (экранные координаты), edge — у какого края Dock: воронка
    // течёт к нему (вниз, влево или вправо), window — само окно. Первый кадр рисуется сразу.
    void start(ComPtr<ID3D11Texture2D> frame, const RECT& crop, const RECT& from, const RECT& to, DockEdge edge = DockEdge::Bottom,
               HWND window = nullptr);
    bool active() const { return active_; }
    bool tick(double dt);
    void render();

    // [M] Окно вот-вот свернут (нажали его кнопку «Свернуть», Win+↓, наше «Скрыть»): анимации DWM окна выключаются
    // заранее. Во время сворачивания (HSHELL_GETMINRECT) уже поздно — Windows успевает начать своё растворение окна на
    // месте, и оно ~0.2 с просвечивает там, где воронка уже сузилась (самопроверка: окно на 33 % прозрачности через 0.15 с).
    // Опыт: выключенные хотя бы за миг до ShowWindow — окно исчезает сразу. Включаются обратно, когда «Джинн» доиграл,
    // или через kPrepareMs, если окно так и не свернули (expirePrepared)
    void prepare(HWND window);
    bool expirePrepared(); // true — ещё ждём сворачивания
    HWND prepared() const { return prepared_; }
    bool tookPrepared() const { return tookPrepared_; } // последний «Джинн» — у окна, подготовленного заранее (самопроверка)
    static constexpr ULONGLONG kPrepareMs = 1500;

private:
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    bool ensureWindow(const RECT& bounds);
    bool ensurePipeline();
    void buildMesh(float t, std::vector<float>& verts) const;
    void restoreTransitions();

    Device* dev_ = nullptr;
    Config* cfg_ = nullptr;
    std::function<void()> requestFrame_;
    HWND hwnd_ = nullptr;
    Surface surface_;
    RECT bounds_{};
    ComPtr<ID3D11Texture2D> frame_;
    ComPtr<ID3D11ShaderResourceView> frameSrv_;
    RECT crop_{}, from_{}, to_{};
    DockEdge edge_ = DockEdge::Bottom;
    double time_ = 0;
    bool active_ = false;
    HWND transitionsOff_ = nullptr; // окно, у которого на время «Джинна» выключены анимации DWM
    HWND prepared_ = nullptr;       // окно, которое вот-вот свернут (анимации DWM уже выключены)
    ULONGLONG preparedAt_ = 0;
    bool tookPrepared_ = false;
    bool dirty_ = false;
    // Конвейер
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> ps_;
    ComPtr<ID3D11InputLayout> layout_;
    ComPtr<ID3D11Buffer> vb_, ib_, cb_;
    ComPtr<ID3D11SamplerState> sampler_;
    ComPtr<ID3D11BlendState> blend_;
    ComPtr<ID3D11RasterizerState> raster_;
    UINT indexCount_ = 0;
};

} // namespace tahoe
