#pragma once
#include "core/Config.h"
#include "core/CloseMotion.h"
#include "core/Spring.h"
#include "render/Surface.h"

namespace tahoe {

// Открытие и закрытие окон программ, как у Mac. [M] refs-2 (E1, E2): окно появляется сразу непрозрачным в 0.98 размера и
// дорастает, закрывается — гаснет вместе с тенью, уменьшаясь к 0.98, около середины; анимации Windows (0.885 размера и
// проявление ~0.25 с) совсем не похожи. Настоящее чужое окно масштабировать нельзя, поэтому на эти доли секунды крючок прячет
// его (DWMWA_CLOAK, hook/MinimizeHook.cpp), а здесь на его месте — живая картинка: эскиз DWM в прозрачном окне прямо над ним
// по порядку окон, с тенью — эскиз её не содержит. [M] Прототип 30.10.2026: спрятанное окно эскиз показывает, углы скруглены,
// картинка появляется сразу, кадр за кадром живая; CreateSurfaceFromHwnd чужое окно не берёт (E_INVALIDARG).
class WindowTransition {
public:
    void init(Device& dev, Config& cfg, std::function<void()> requestFrame);
    // Захват окна: по его кадрам видно, когда программа дорисовала спрятанное окно (want — нужен захват, frames — сколько кадров пришло)
    void setCapture(std::function<void(HWND)> want, std::function<uint64_t(HWND)> frames) {
        wantCapture_ = std::move(want);
        captureFrames_ = std::move(frames);
    }
    void destroy();

    // Крючок спрашивает: окно вот-вот появится или исчезнет. Ответ — tahoehook::TransitionReply или на сколько мс спрятать окно
    LRESULT opening(HWND window);
    LRESULT closing(HWND window);
    // Окна этого процесса исчезают сразу, без анимации, ms миллисекунд: [M] E4 — у Mac при выходе из программы окна исчезают
    // одним кадром
    void quitting(DWORD pid, DWORD ms = 1000);

    bool tick();
    void render();
    bool active() const;
    int played() const { return played_; } // сколько анимаций доиграло (самопроверка)
    HWND overlayOf(HWND window) const;     // окно-накладка анимации этого окна (самопроверка)

private:
    enum class Stage { Free, Waiting, Playing, Holding };
    struct Slot {
        HWND hwnd = nullptr;        // прозрачное окно поверх всего, что под окном программы
        Surface surface;            // тень
        HTHUMBNAIL thumb = nullptr; // живая картинка окна
        HWND window = nullptr;      // окно программы
        HWND above = nullptr;       // окно, под которым стоит накладка
        bool closing = false;
        bool alert = false;         // окно-предупреждение: вырастает с перелётом
        bool fill = false;          // под картинкой — форма окна сплошным цветом
        Stage stage = Stage::Free;
        Spring progress;
        double started = 0;         // когда началась стадия, с
        double last = 0;            // прошлый tick
        double uncloakedAt = 0;     // когда увидели окно снова на экране
        double shownAt = 0;         // когда окно показалось (спрятанным)
        double lastFrame = 0;       // когда программа рисовала в последний раз
        uint64_t frames = 0;
        RECT vis{};                 // видимая часть окна
        RECT bounds{};              // накладка на экране
        float scale = 1, opacity = 1, offsetY = 0;
        CloseMotion close;
        bool dirty = false;
        bool shown = false;
    };

    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    bool suitable(HWND window) const;
    Slot* takeSlot();
    bool ensureWindow(Slot& s);
    bool ensurePipeline();
    bool attach(Slot& s, HWND window);
    bool place(Slot& s);          // накладка — на место окна, тень — под размер
    void keepAbove(Slot& s);      // накладка прямо над окном по порядку окон
    void applyThumbnail(Slot& s); // масштаб и прозрачность картинки
    float layerOpacity(const Slot& s) const;
    void draw(Slot& s);
    void show(Slot& s);           // первый кадр на экран
    void finish(Slot& s);
    double now() const;

    Device* dev_ = nullptr;
    Config* cfg_ = nullptr;
    std::function<void()> requestFrame_;
    std::function<void(HWND)> wantCapture_;
    std::function<uint64_t(HWND)> captureFrames_;
    std::vector<std::unique_ptr<Slot>> slots_;
    ComPtr<ID3D11VertexShader> vs_;
    ComPtr<ID3D11PixelShader> ps_;
    ComPtr<ID3D11Buffer> cb_;
    ComPtr<ID3D11RasterizerState> raster_;
    ComPtr<ID3D11BlendState> blend_;
    std::unordered_map<DWORD, ULONGLONG> quitting_; // процесс → до какого времени его окна исчезают сразу
    int played_ = 0;
};

} // namespace tahoe
