#pragma once
#include "render/Device.h"

namespace tahoe {

// Захват одного монитора (Windows.Graphics.Capture) и вырезка областей под нашими панелями.
// Наши окна исключены из захвата (WDA_EXCLUDEFROMCAPTURE), поэтому в кадре — то, что под ними.
// Кадры приходят только когда экран меняется; если включены DirtyRegions (Windows 11 24H2+),
// область перекопируется, только если изменилось именно то, что под ней.
class Backdrop {
public:
    Backdrop();
    ~Backdrop();
    bool start(Device& dev, HMONITOR monitor, HWND notifyWindow, WPARAM tag);
    void stop();
    bool active() const;

    int addRegion();
    // Прямоугольник в физических координатах монитора (относительно его левого верхнего угла)
    void setRegionRect(int region, const RECT& rc);
    ID3D11ShaderResourceView* regionSrv(int region) const;
    ID3D11Texture2D* regionTexture(int region) const;
    SIZE regionSize(int region) const;

    // Из UI-потока по WM_APP_BACKDROP (и при смене областей). Возвращает маску изменившихся областей.
    uint32_t update();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
};

} // namespace tahoe
