#pragma once
#include "render/Device.h"

namespace tahoe {

// Захват одного монитора (Windows.Graphics.Capture) и вырезка областей под нашими панелями.
// Живой захват: наши окна исключены из захвата (WDA_EXCLUDEFROMCAPTURE), поэтому в кадре — то, что под ними.
// Режим обоев (startWallpaper): панели видны на скриншотах, а фоном служит картинка обоев монитора.
// Кадры приходят только когда экран меняется; если включены DirtyRegions (Windows 11 24H2+),
// область перекопируется, только если изменилось именно то, что под ней.
// Один захват на монитор — общий для Dock, Menu Bar и выпадающих меню.
class Backdrop {
public:
    Backdrop();
    ~Backdrop();
    // minIntervalMs > 0 — не получать кадры чаще (для мониторов, где фон нужен только для цвета текста)
    bool start(Device& dev, HMONITOR monitor, HWND notifyWindow, WPARAM tag, int minIntervalMs = 0);
    // Режим «обои»: вместо захвата экрана фон — картинка обоев этого монитора (как её рисует Windows).
    // Нужен, когда наши окна видны на скриншотах и демонстрации экрана: захват видел бы и их самих.
    bool startWallpaper(Device& dev, HMONITOR monitor, const RECT& monitorRect);
    void reloadWallpaper(); // обои сменились (WM_SETTINGCHANGE)
    bool wallpaperMode() const;
    void stop();
    bool active() const;
    HMONITOR monitor() const { return monitor_; }

    // onChanged вызывается из update(), когда содержимое области обновилось
    int addRegion(std::function<void()> onChanged = {});
    // Прямоугольник в физических координатах монитора (относительно его левого верхнего угла).
    // Пустой прямоугольник выключает область.
    void setRegionRect(int region, const RECT& rc);
    // Где внутри области изменения фона действительно важны (координаты области); пусто — везде
    void setRegionWatch(int region, const RECT& watch);
    ID3D11ShaderResourceView* regionSrv(int region) const;
    ID3D11Texture2D* regionTexture(int region) const;
    SIZE regionSize(int region) const;
    // Средняя яркость области 0..1 (по самому мелкому mip; ждёт GPU — вызывать редко), < 0 — нет данных
    float regionLuminance(int region) const;

    // Из UI-потока по WM_APP_BACKDROP (и при смене областей). Возвращает маску изменившихся областей
    // и вызывает их onChanged.
    uint32_t update();

private:
    struct Impl;
    std::unique_ptr<Impl> impl_;
    HMONITOR monitor_ = nullptr;
};

} // namespace tahoe
