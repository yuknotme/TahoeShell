#pragma once
#include "render/Device.h"

#include <atomic>
#include <mutex>

namespace tahoe {

// Содержимое окна через DirectComposition: composition swapchain (премультиплицированная альфа)
// прикреплён к визуалу окна. D3D и D2D рисуют в один и тот же back buffer.
class Surface {
public:
    // ownComposition — своё устройство DirectComposition и замок к нему: показать и спрятать кадры
    // (setContentVisible) можно и из другого потока (GenieEffect: сторож сворачиваний)
    bool create(Device& dev, HWND hwnd, UINT width, UINT height, bool ownComposition = false);
    void destroy();
    bool resize(UINT width, UINT height);
    // Запас буферов (перетаскивание края окна): пока он задан, буферы не меньше него и не пересоздаются на каждом шаге —
    // окно показывает свою часть, остальное прозрачно и обрезано окном. 0, 0 — снова ровно по окну
    bool reserve(UINT width, UINT height);

    // Можно ли рисовать новый кадр (очередь swapchain не переполнена). Не блокирует.
    bool ready();
    // То же, но подождать до ms — когда кадр нужен обязательно (окно сейчас покажут)
    bool waitReady(DWORD ms);
    // Начать кадр: очистить в прозрачный цвет и вернуть цели
    ID3D11RenderTargetView* beginFrame();
    ID2D1Bitmap1* d2dTarget() { return d2dTarget_.Get(); }
    // Цветовое управление (render/ColorProfile.h): весь кадр перед показом пересчитывается этим эффектом в профиль
    // монитора. finish() — применить сейчас (до снимка кадра); present() сделает это сам, если не сделано
    void setColorManagement(ComPtr<ID2D1Effect> fx) { cm_ = std::move(fx); }
    void finish();
    void present();
    // Сдвиг изображения окна (визуала DirectComposition) без перерисовки — выезд строки меню
    void setOffset(float x, float y);
    // Показывать ли кадры вообще (пустая обрезка визуала окна — или никакой). Окно может оставаться показанным, пустым, —
    // показать картинку тогда быстрее, чем ShowWindow (GenieEffect::stage). [M] Не SetContent(nullptr): кадр, присланный в
    // цепочку, отцепленную от визуала, композитор не забирает — цепочка «застревала» (ожидание кадра — навсегда, картинка
    // наготове больше не рисовалась: самопроверка, «swap chain busy» в журнале). И не прозрачность эффектом
    // (IDCompositionEffectGroup): картинка с ним не появлялась вовсе (--genie-lab)
    void setContentVisible(bool on);
    bool contentVisible() const { return contentVisible_.load(); }

    UINT width() const { return width_; }
    UINT height() const { return height_; }
    HWND hwnd() const { return hwnd_; }

private:
    bool createTargets();
    void releaseTargets();
    bool applySize();
    UINT wantW_ = 0, wantH_ = 0;       // размер окна (resize)
    UINT reserveW_ = 0, reserveH_ = 0; // запас (reserve)

    Device* dev_ = nullptr;
    HWND hwnd_ = nullptr;
    UINT width_ = 0, height_ = 0;
    ComPtr<IDXGISwapChain2> swap_;
    HANDLE waitable_ = nullptr;
    ComPtr<ID3D11RenderTargetView> rtv_;
    ComPtr<ID2D1Bitmap1> d2dTarget_;
    ComPtr<IDCompositionTarget> target_;
    ComPtr<ID2D1Effect> cm_;
    ComPtr<ID3D11Texture2D> cmTex_;     // копия кадра — вход эффекта
    ComPtr<ID2D1Bitmap1> cmBitmap_;
    bool finished_ = false;
    std::atomic<bool> contentVisible_{true};
    ComPtr<IDCompositionDevice> dcomp_; // общее устройство (Device::dcomp) или своё (ownComposition)
    std::mutex dcompLock_;              // вызовы dcomp_ и визуала — по одному (ownComposition: из разных потоков)
    ComPtr<IDCompositionVisual> visual_;
};

} // namespace tahoe
