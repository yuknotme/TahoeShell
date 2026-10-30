// Захват монитора через Windows.Graphics.Capture (как TahoeShell.exe --grab-screen, но по кадрам композитора):
// видно и окна DirectComposition, и слоистые окна-накладки — ровно то, что видит пользователь.
#pragma once
#include <windows.h>
#include <d3d11.h>

#include <cstdint>
#include <functional>
#include <memory>
#include <string>
#include <vector>

namespace tl {

struct Image {
    int w = 0, h = 0;
    std::vector<uint8_t> px; // BGRA, сверху вниз
    uint8_t* at(int x, int y) { return &px[((size_t)y * w + x) * 4]; }
    const uint8_t* at(int x, int y) const { return &px[((size_t)y * w + x) * 4]; }
};

bool savePng(const Image& img, const std::wstring& path);
Image zoomNearest(const Image& img, int k);
void blit(Image& dst, const Image& src, int x, int y);
void drawLabel(Image& img, int x, int y, const std::wstring& text, COLORREF color = RGB(255, 255, 255));

class MonitorCapture {
public:
    MonitorCapture();
    ~MonitorCapture();
    // onFrame — из потока захвата: текстура кадра и время его показа (QPC)
    bool start(HMONITOR mon, std::function<void(ID3D11Texture2D*, int64_t qpc)> onFrame);
    void stop();
    RECT monitorRect() const;
    // Прямоугольник кадра в экранных координатах → в память (только из onFrame)
    bool read(ID3D11Texture2D* tex, RECT screen, Image& out);
    int frames() const;

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

// Один свежий кадр: прямоугольник экрана (может захватить несколько мониторов не может — только тот, где середина)
bool grabRect(RECT screen, Image& out);

} // namespace tl
