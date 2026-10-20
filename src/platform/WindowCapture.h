#pragma once
#include "platform/IconLoader.h"
#include "render/Device.h"

namespace tahoe {

// Захват одного окна (Windows.Graphics.Capture, CreateForWindow): кадры приходят только когда окно
// перерисовывается, текстура живёт на GPU. Нужен там, где стекло должно видеть окна под панелями,
// а захват всего экрана увидел бы и сами панели (они видны на скриншотах), и для миниатюры окна,
// которое сворачивается в Dock (в момент сворачивания окно с экрана уже снято).
class WindowCapture {
public:
    WindowCapture();
    ~WindowCapture();
    // minIntervalMs > 0 — не получать кадры чаще (Windows 11 24H2+)
    bool start(Device& dev, HWND hwnd, HWND notify, WPARAM tag, int minIntervalMs = 0);
    void stop();
    HWND window() const { return hwnd_; }
    // В UI-потоке: забрать свежий кадр из пула; true — текстура обновилась
    bool fetch();
    ID3D11Texture2D* texture() const; // последний кадр (nullptr — ещё нет)
    SIZE size() const;                // размер содержимого кадра
    uint64_t frameCount() const { return frames_; }
    // Что изменилось в окне с последнего clearDirty() (экранные координаты); allDirty — система не сообщает
    const std::vector<RECT>& dirty() const { return dirty_; }
    bool allDirty() const { return allDirty_; }
    void clearDirty() { dirty_.clear(); allDirty_ = false; }

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    HWND hwnd_ = nullptr;
    uint64_t frames_ = 0;
    std::vector<RECT> dirty_;
    bool allDirty_ = false;
};

// Набор захватов окон, общий для всех мониторов: создаются по требованию, лишние закрываются.
class WindowCaptures {
public:
    void init(Device& dev, HWND notify);
    WindowCapture* ensure(HWND hwnd, int minIntervalMs = 0); // запустить захват, если его ещё нет (nullptr — не удалось)
    WindowCapture* get(HWND hwnd) const;
    void prune(const std::vector<HWND>& keep); // закрыть захваты окон не из списка и исчезнувших окон
    bool fetchAll();                           // по WM_APP_WINCAPTURE; true — есть новые кадры
    void clearDirty();                         // после того как все потребители учли свежие кадры
    void stopAll();
    size_t count() const { return captures_.size(); }
    // Последний кадр окна в память, уменьшенный до maxSide px по большей стороне (миниатюра для Dock).
    // visible — видимая часть окна на экране (без невидимых рамок), windowRect — его полный прямоугольник
    bool readback(HWND hwnd, const RECT& windowRect, const RECT& visible, int maxSide, IconImage& out);
    // Копия последнего кадра окна (текстура на GPU) и видимая часть окна в её пикселях
    bool copyFrame(HWND hwnd, const RECT& windowRect, const RECT& visible, ComPtr<ID3D11Texture2D>& out, RECT& crop);

private:
    Device* dev_ = nullptr;
    HWND notify_ = nullptr;
    std::vector<std::unique_ptr<WindowCapture>> captures_;
    std::unordered_map<HWND, ULONGLONG> failedAt_; // окна, захват которых не удался: не пробовать чаще раза в секунду
};

// BGRA-картинка из памяти → IconImage, уменьшенная усреднением по квадратам до maxSide по большей стороне
void downscaleBGRA(const uint8_t* src, size_t pitch, int w, int h, int maxSide, IconImage& out, bool opaque);

} // namespace tahoe
