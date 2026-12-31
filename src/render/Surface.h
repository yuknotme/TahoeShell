#pragma once
#include "render/Device.h"

#include <atomic>
#include <mutex>

namespace tahoe {

// Содержимое окна через DirectComposition: D3D и D2D рисуют кадр в свою текстуру (премультиплицированная альфа), present()
// копирует его в поверхность DirectComposition (IDCompositionSurface) — содержимое визуала окна — и отдаёт композитору.
// [M] Не цепочка кадров (swapchain): Windows пропускает за одно обновление экрана только один Present на устройство D3D, а
// кадр за тик отдают несколько окон (Dock, «Джинн», строки меню, Dock второго монитора) — каждый следующий Present ждал
// обновления экрана, и при трёх окнах анимации шли 81 кадр в секунду вместо 240 (прототип 29.10.2026: цепочки — 81 и 41
// кадр при 3 и 6 окнах, поверхности DirectComposition — 240 и 239; отдельное устройство на окно — тоже 238, но картинки,
// значки и стекло живут на общем). Отсюда и «Джинн подлагивает» пользователя (журнал «hitch:»)
class Surface {
public:
    // urgentVisibility — показать и спрятать кадры (setContentVisible, подкладка) композитору сразу, а не в конце кадра:
    // так делает и другой поток (GenieEffect: сторож сворачиваний). Устройство DirectComposition — общее (Device::dcomp):
    // второе на том же устройстве D3D отдавало бы свои кадры только через обновление экрана (прототип 29.10.2026: 120
    // кадров в секунду вместо 240)
    bool create(Device& dev, HWND hwnd, UINT width, UINT height, bool urgentVisibility = false);
    void destroy();
    bool resize(UINT width, UINT height);
    // Запас буферов (перетаскивание края окна): пока он задан, буферы не меньше него и не пересоздаются на каждом шаге —
    // окно показывает свою часть, остальное прозрачно и обрезано окном. 0, 0 — снова ровно по окну
    bool reserve(UINT width, UINT height);

    // Можно ли рисовать новый кадр (поверхность создана, прошлый кадр отдан, монитор окна уже показал прошлый). Не блокирует.
    bool ready();
    // То же без темпа монитора — кадр нужен сейчас (окно сейчас покажут). ms — прежний смысл (ожидание очереди), не нужен
    bool waitReady(DWORD ms);
    // Кадр окна вышел без этой поверхности (слои окна-приложения: сдвиг полотна, AppWindowLayers.cpp) — темп монитора
    // (ready) считает и его, как beginFrame
    void markFrame() { QueryPerformanceCounter(&lastFrame_); }
    // Последний present() дошёл до поверхности композитора (не ждёт повтора из ready)
    bool delivered() const { return !undelivered_; }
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
    // Масштаб вокруг середины окна и прозрачность всего содержимого — одной командой композитору, без перерисовки (окно «Системных настроек»)
    void setAppearance(float scale, float opacity, float offsetY = 0, float scaleY = -1, float offsetX=0);
    bool beginThemeFade(double seconds);
    bool tickThemeFade(double dt);
    // Показывать ли кадры вообще (пустая обрезка визуала окна — или никакой). Окно может оставаться показанным, пустым, —
    // показать картинку тогда быстрее, чем ShowWindow (GenieEffect::stage). [M] Не SetContent(nullptr): кадр, присланный в
    // цепочку, отцепленную от визуала, композитор не забирает — цепочка «застревала» (ожидание кадра — навсегда, картинка
    // наготове больше не рисовалась: самопроверка, «swap chain busy» в журнале). И не прозрачность эффектом
    // (IDCompositionEffectGroup): картинка с ним не появлялась вовсе (--genie-lab)
    void setContentVisible(bool on);
    bool contentVisible() const { return contentVisible_.load(); }
    // [M] Подкладка (GenieEffect::underlay): то же содержимое — ещё и в другом окне (своя цель на том же устройстве DComp),
    // со сдвигом; одна поверхность у двух визуалов — DirectComposition так умеет (--genie-lab). Только с urgentVisibility.
    // Показ основного содержимого (setContentVisible(true)) убирает подкладку той же командой композитору: нет кадра ни
    // без обоих, ни с обоими
    bool addMirror(HWND hwnd);
    void setMirror(bool on, float offsetX = 0, float offsetY = 0);
    bool mirrorVisible() const { return mirrorOn_.load(); }

    UINT width() const { return width_; }
    UINT height() const { return height_; }
    HWND hwnd() const { return hwnd_; }
    // Визуал окна (под ним — слои каркаса, render/LayerSurface) и текстура последнего кадра (самопроверка слоёв)
    IDCompositionVisual* visual() const { return visual_.Get(); }
    ID3D11Texture2D* frameTexture() const { return frame_.Get(); }

private:
    friend struct SurfaceTestPeer;
    bool createTargets(); // текстура кадра, её RTV и цель D2D
    void releaseTargets();
    bool applySize();
    bool deliver();       // текстура кадра → поверхность DirectComposition, Commit; false — не вышло (ещё раз из ready)
    // Отдать изменения композитору (под замком устройства): срочное и окно, которое ещё не показано (первый кадр до
    // ShowWindow), — сразу; остальное — одним Commit в конце кадра (Device::deferCommit)
    void commit(bool urgent = false);
    std::recursive_mutex& compLock() { return dev_ ? dev_->dcompLock : noDevice_; }
    std::recursive_mutex noDevice_;
    bool own_ = false;
    bool failCreate(HWND hwnd, bool urgentVisibility); // не создалась: всё, что успели, — прочь; попробовать позже (ready)
    void retryCreate();
    // Не создалась (драйвер занят, сбой видеопамяти) — ещё раз из ready(), не чаще раза в kRetryMs и не больше kRetries раз
    HWND retryHwnd_ = nullptr;
    bool retryOwn_ = false;
    ULONGLONG retryAt_ = 0;
    int retries_ = 0;
    UINT wantW_ = 0, wantH_ = 0;       // размер окна (resize)
    UINT reserveW_ = 0, reserveH_ = 0; // запас (reserve)
    // Смена размера не удалась (applySize) — ещё раз из ready(), не чаще раза в kResizeRetryMs [≈]: чаще незачем
    // (видеопамять не освобождается за кадр), реже — окно дольше остаётся пустым
    static constexpr ULONGLONG kResizeRetryMs = 250;
    ULONGLONG resizeRetryAt_ = 0;
    bool resizeFailed_ = false;

    Device* dev_ = nullptr;
    HWND hwnd_ = nullptr;
    UINT width_ = 0, height_ = 0;
    ComPtr<ID3D11Texture2D> frame_;        // кадр: в него рисуют D3D и D2D
    ComPtr<IDCompositionVisual> fadeLayer_;
    ComPtr<IDCompositionEffectGroup> fadeOpacity_;
    double fadeAge_=0,fadeDuration_=0;
    void endThemeFade();
    ComPtr<IDCompositionSurface> comp_;    // то, что показывает визуал окна
    bool compFresh_ = false;               // поверхность новая (создана, сменился размер) — визуалу её отдать с первым кадром
    bool undelivered_ = false;             // кадр нарисован, а в поверхность не попал — ещё раз из ready()
    bool deliverLogged_ = false;
    ComPtr<ID3D11RenderTargetView> rtv_;
    ComPtr<ID2D1Bitmap1> d2dTarget_;
    ComPtr<IDCompositionTarget> target_;
    ComPtr<ID2D1Effect> cm_;
    ComPtr<ID3D11Texture2D> cmTex_;     // копия кадра — вход эффекта
    ComPtr<ID2D1Bitmap1> cmBitmap_;
    bool finished_ = false;
    // Темп своего монитора: кадры не чаще его обновления (Surface::paced)
    bool paced();
    LARGE_INTEGER lastFrame_{}; // начало прошлого кадра (beginFrame)
    HMONITOR periodMonitor_ = nullptr;
    double periodS_ = 0;
    ULONGLONG periodAt_ = 0;
    std::atomic<bool> contentVisible_{true};
    ComPtr<IDCompositionDevice> dcomp_; // общее устройство (Device::dcomp)
    ComPtr<IDCompositionVisual> visual_;
    ComPtr<IDCompositionEffectGroup> effect_; // setAppearance
    ComPtr<IDCompositionTarget> mirrorTarget_; // подкладка (addMirror)
    ComPtr<IDCompositionVisual> mirror_;
    std::atomic<bool> mirrorOn_{false};
};

} // namespace tahoe
