#pragma once
#include "core/Config.h"
#include "core/MotionStatus.h"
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
    // Изображение уже есть у стекла/Dock. Возвращает отдельную одномасштабную текстуру
    // лишь на время первого кадра. Затем DirectComposition меняет матрицу и прозрачность.
    using Frame = std::function<ComPtr<ID3D11Texture2D>(HWND,const RECT&,const RECT&)>;
    void setStillFrame(Frame get) { frame_=std::move(get); }
    void remember(HWND window, RECT rect, RECT visible);
    bool hidden(HWND window);
    void cancel();
    void setReport(std::function<void(CloseResult)> report) { report_=std::move(report); }
    void clearHistory() { front_={};previous_={};handled_=nullptr; }
    bool usesStill(HWND window) const {
        for (const auto& s : slots_) if (s->window==window && s->frozen) return true;
        return false;
    }

    // Крючок спрашивает: окно вот-вот появится или исчезнет. Ответ — tahoehook::TransitionReply или на сколько мс спрятать окно
    LRESULT opening(HWND window);
    LRESULT resizing(HWND window,bool maximize);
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
    friend struct GeometryTestPeer;
    enum class Stage { Free, Waiting, Playing, Resizing, Holding };
    struct Slot {
        HWND hwnd = nullptr;        // прозрачное окно поверх всего, что под окном программы
        Surface surface;            // тень
        HTHUMBNAIL thumb = nullptr; // живая картинка окна
        HWND window = nullptr;      // окно программы
        HWND above = nullptr;       // окно, под которым стоит накладка
        bool closing = false;
        bool frozen = false;
        bool seenHidden = false;
        ComPtr<ID2D1Bitmap1> first;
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
        float scale = 1, scaleY = 1, opacity = 1, offsetY = 0;
        CloseMotion close;
        motion::OpenPath open;
        motion::ResizePath layout;
        RECT cover{};
        bool resizing=false,maximizing=false;
        HMONITOR monitor=nullptr;
        double deadline=0;
        HANDLE cloak=nullptr; // номер именно нашего показа, а не последующего на том же окне
        bool dirty = false;
        bool shown = false;
    };

    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    bool suitable(HWND window) const;
    Slot* takeSlot();
    struct Saved {
        HWND window=nullptr;
        DWORD pid=0;
        RECT rect{},visible{};
        ULONGLONG expires=0;
    };
    Saved front_,previous_;
    HWND handled_=nullptr;
    ULONGLONG handledUntil_=0;
    Frame frame_;
    ComPtr<ID2D1DeviceContext> stillContext_;
    std::function<void(CloseResult)> report_;
    void report(CloseResult r) const { if (report_) report_(r); }
    bool still(const Saved& source, WindowPose initial);
    bool ensureWindow(Slot& s);
    bool ensurePipeline();
    bool attach(Slot& s, HWND window);
    bool place(Slot& s);          // накладка — на место окна, тень — под размер
    void keepAbove(Slot& s);      // накладка прямо над окном по порядку окон
    bool resizeFrame(Slot& s,double t);
    void transformShadow(Slot& s);
    bool applyThumbnail(Slot& s); // масштаб и прозрачность картинки
    float layerOpacity(const Slot& s) const;
    void draw(Slot& s);
    bool show(Slot& s);           // первый кадр на экран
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
