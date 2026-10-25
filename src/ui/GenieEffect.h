#pragma once
#include "core/Config.h"
#include "render/Surface.h"

namespace tahoe {

// «Джинн» при сворачивании окна (как в macOS): снимок окна вытягивается в воронку к своему месту в Dock
// и втягивается в него. Отдельное окно, прозрачное для мыши, — сразу под Dock (setUnder): как у Mac, окно уходит под
// стекло Dock, а сквозь стекло видна его размытая часть (drawInto — в фон стекла). Картинка — сетка с текстурой кадра
// окна, вершины считаются на CPU каждый кадр (сетка маленькая), рисует D3D11; края сетки сглажены в шейдере.
class GenieEffect {
public:
    void init(Device& dev, Config& cfg, std::function<void()> requestFrame);
    void destroy();

    // frame — кадр окна (копия, которой владеет эффект), crop — видимая часть окна в пикселях кадра,
    // from — где окно стояло на экране, to — место в Dock (экранные координаты), edge — у какого края Dock: воронка
    // течёт к нему (вниз, влево или вправо), window — само окно. Первый кадр рисуется сразу.
    void start(ComPtr<ID3D11Texture2D> frame, const RECT& crop, const RECT& from, const RECT& to, DockEdge edge = DockEdge::Bottom,
               HWND window = nullptr);
    // Обратно — окно разворачивают из Dock: картинка вытекает из места from в Dock к месту окна to, а само окно
    // разворачивается в самом конце, точно под последним кадром (atEnd), — анимации Windows у него на это время
    // выключены. Чужое окно не спрятать, пока идёт своя анимация (DWMWA_CLOAK — отказ), поэтому окно ждёт свёрнутым
    bool startReverse(ComPtr<ID3D11Texture2D> frame, const RECT& crop, const RECT& to, const RECT& from, DockEdge edge, HWND window,
                      std::function<void()> atEnd);
    bool active() const { return active_; }
    bool visible() const { return active_ || prepared_; }
    // Кадр текущего «Джинна» (Dock хранит его с миниатюрой — для обратного «Джинна»)
    const ComPtr<ID3D11Texture2D>& frame() const { return frame_; }
    const RECT& crop() const { return crop_; }
    bool tick(double dt);
    void render();
    // Окно эффекта держится сразу под этим окном (визуальное окно Dock)
    void setUnder(HWND window) { under_ = window; }
    // Текущий кадр «Джинна» — в чужую цель (фон стекла Dock); target — где эта цель на экране. false — рисовать нечего
    bool drawInto(ID3D11RenderTargetView* rtv, UINT w, UINT h, const RECT& target);

    // [M] Окно вот-вот свернут (нажали его кнопку «Свернуть», Win+↓, наше «Скрыть»). Анимации DWM окна выключаются
    // заранее: во время сворачивания (HSHELL_GETMINRECT) уже поздно — Windows успевает начать растворение окна на месте,
    // и оно ~0.2 с просвечивало там, где воронка уже сузилась. Опыт: выключенные хотя бы за миг до ShowWindow — окно
    // исчезает сразу. Но тогда и «Джинн» начинается позже, по асинхронному EVENT_SYSTEM_MINIMIZESTART, — окно
    // мигало (пропадало на кадр до первого кадра «Джинна», заметил пользователь). Поэтому картинка окна показывается
    // заранее, на его же месте («ожидание»): окно исчезает под ней, и «Джинн» продолжается из неё (launch).
    // area — куда «Джинн» дотянется (Dock), чтобы окно эффекта потом не менять. Не свернули к сроку — картинка уходит,
    // анимации возвращаются (expirePrepared)
    bool prepare(HWND window, ComPtr<ID3D11Texture2D> frame, const RECT& crop, const RECT& from, const RECT& area, DWORD timeoutMs);
    bool launch(HWND window, const RECT& to, DockEdge edge); // подготовленное окно свернулось: «Джинн» к месту to
    void extendPrepared(DWORD timeoutMs);                    // отпустили кнопку: ждать сворачивания не дольше этого
    void cancelPrepared();
    bool expirePrepared(); // true — ещё ждём сворачивания
    HWND prepared() const { return prepared_; }
    bool tookPrepared() const { return tookPrepared_; } // последний «Джинн» — из ожидания (самопроверка)

private:
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    bool ensureWindow(const RECT& bounds);
    bool ensurePipeline();
    float progress() const; // 0…1 — доля «Джинна» (в ожидании — 0)
    void buildMesh(float t, const RECT& target, std::vector<float>& verts) const;
    bool draw(ID3D11RenderTargetView* rtv, UINT w, UINT h, const RECT& target);
    bool renderFrame(bool wait);
    void showWithFrame(); // показать окно эффекта — только с уже нарисованным кадром
    void hideWindow();    // спрятать, оставив в нём пустой кадр
    void restoreTransitions();

    Device* dev_ = nullptr;
    Config* cfg_ = nullptr;
    std::function<void()> requestFrame_;
    HWND hwnd_ = nullptr;
    HWND under_ = nullptr;
    Surface surface_;
    RECT bounds_{};
    ComPtr<ID3D11Texture2D> frame_;
    ComPtr<ID3D11ShaderResourceView> frameSrv_;
    RECT crop_{}, from_{}, to_{};
    DockEdge edge_ = DockEdge::Bottom;
    double time_ = 0;
    bool active_ = false;
    bool reverse_ = false;            // окно разворачивают: время идёт от конца к началу
    std::function<void()> atEnd_;     // обратный «Джинн» доиграл — развернуть окно
    HWND reverseWindow_ = nullptr;
    double shownFor_ = 0;             // сколько окно уже развёрнуто под последним кадром
    HWND transitionsOff_ = nullptr; // окно, у которого на время «Джинна» выключены анимации DWM
    HWND prepared_ = nullptr;       // окно в ожидании: анимации DWM выключены, его картинка — на его месте
    ULONGLONG preparedUntil_ = 0;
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
