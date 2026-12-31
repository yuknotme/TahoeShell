#pragma once
#include "platform/IconLoader.h"
#include "render/Device.h"

#include <array>

namespace tahoe {

class Config;
class WindowCaptures;

// Окно поверх обоев в составном фоне: полный прямоугольник (как GetWindowRect, его размер у кадра захвата)
// и видимая часть без невидимых рамок (DWMWA_EXTENDED_FRAME_BOUNDS). Экранные координаты.
struct BackdropLayer {
    HWND hwnd = nullptr;
    RECT rect{};
    RECT frame{};
    // Тень окна: её рисует композитор, в захват окна она не попадает, и стекло её не видело. Две гауссовы тени
    // {непрозрачность, сигма px, сдвиг вниз px}; нули — тени нет (Backdrop::describeShadow)
    std::array<float, 6> shadow{};
};

// Захват одного монитора (Windows.Graphics.Capture) и вырезка областей под нашими панелями.
// Живой захват: наши окна исключены из захвата (WDA_EXCLUDEFROMCAPTURE), поэтому в кадре — то, что под ними.
// Режим обоев (startWallpaper): панели видны на скриншотах, а фоном служит картинка обоев монитора.
// Кадры приходят только когда экран меняется; если включены DirtyRegions (Windows 11 24H2+),
// область перекопируется, только если изменилось именно то, что под ней. Кадр рабочего стола (живые обои отдают
// весь экран каждый кадр) и кадр живого захвата монитора будят потребителей, только если уменьшенная копия области
// («отпечаток») заметно изменилась — сверка без остановки GPU, по сигналу готовности (WM_APP_BACKDROP окну
// notifyWindow). Кадр окна под стеклом будит сразу.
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
    // Режим «составной»: обои + захваты окон, лежащих под панелями (в z-порядке). Панели видны на
    // скриншотах, а стекло всё равно показывает то, что под ним. Захваты окон создаются по требованию.
    // desktopMaxFps — не чаще скольких кадров в секунду брать сам рабочий стол (живые обои отдают 60).
    // notifyWindow/tag — куда слать WM_APP_BACKDROP, когда сверка отпечатков готова (без окна — сверка с ожиданием GPU)
    bool startComposite(Device& dev, HMONITOR monitor, const RECT& monitorRect, WindowCaptures* captures, int desktopMaxFps,
                        HWND notifyWindow = nullptr, WPARAM tag = 0);
    // Самопроверка (--backdrop): вместо обоев Windows — эта картинка (кадр с Mac), чтобы стекло видело то же, что на Mac
    static void setWallpaperOverride(std::wstring path);
    static bool wallpaperOverridden();
    // Самопроверка: кадры этого окна сверяются, как кадры рабочего стола (nullptr — снова как обычные окна)
    static void setAmbientWindowForTest(HWND hwnd);
    void setLayers(const std::vector<BackdropLayer>& layers); // все окна экрана, верхнее первым
    // Заполнить тень слоя. [M] Тень есть у окон с рамкой, которую рисует композитор (DWMWA_NCRENDERING_ENABLED), и она одна на всех:
    // обычные окна и окна со своей рамкой (Chromium, Electron) не различаются; у окон без рамки и у развёрнутых её нет
    static void describeShadow(BackdropLayer& layer, const Config& cfg, bool active);
    std::vector<HWND> neededWindows() const;                  // окна под областями стекла — их захваты нужны
    bool compositeMode() const;
    void reloadWallpaper(); // обои сменились (WM_SETTINGCHANGE)
    ID3D11Texture2D* wallpaperTexture() const;
    bool wallpaperMode() const;
    // Кусок последнего кадра экрана (только живой захват монитора), уменьшенный до maxSide px
    bool readScreen(const RECT& screenRect, int maxSide, IconImage& out) const;
    // Копия куска последнего кадра экрана на GPU (только живой захват монитора)
    bool copyScreen(const RECT& screenRect, ComPtr<ID3D11Texture2D>& out) const;
    void stop();
    bool active() const;
    HMONITOR monitor() const { return monitor_; }

    // onChanged вызывается из update(), когда содержимое области обновилось
    int addRegion(std::function<void()> onChanged = {});
    void removeRegion(int region);
    // Прямоугольник в физических координатах монитора (относительно его левого верхнего угла).
    // Пустой прямоугольник выключает область.
    void setRegionRect(int region, const RECT& rc);
    // Где внутри области изменения фона действительно важны (координаты области); пусто — везде
    void setRegionWatch(int region, const RECT& watch);
    // Окно, чьё это стекло: область видит только окна ниже него в списке слоёв — не себя и не то, что над ним. Так
    // стекло окна настроек не видит само окно, а меню поверх окна — видят (своё окно — тоже слой). nullptr — все слои
    void setRegionOwner(int region, HWND owner);
    ID3D11ShaderResourceView* regionSrv(int region) const;
    ID3D11Texture2D* regionTexture(int region) const;
    SIZE regionSize(int region) const;
    // Самопроверка: сколько сверок отпечатка области было по кадрам «рабочего стола» и сколько из них нашли перемену
    struct RegionStats {
        uint32_t checks = 0, changes = 0;
    };
    RegionStats regionStats(int region) const;
    // Средняя яркость области 0..1 (по самому мелкому mip; ждёт GPU — вызывать редко), < 0 — нет данных
    float regionLuminance(int region) const;
    // Средняя яркость части области (координаты области), < 0 — нет данных
    float regionLuminance(int region, const RECT& sub) const;
    // Средний цвет части области (координаты области), rgb 0..1 как в текстуре (без пересчёта цвета); false — нет данных.
    // detail — сколько точек mip по большей стороне участка: 8 — быстро и грубо (края участка ± 1/8), больше — точнее.
    // linear — среднее в линейном свете (точки mip переводятся из гаммы sRGB, среднее — обратно в гамму): так усредняет
    // macOS [M] (фон окна «Системных настроек» по среднему цвету обоев — точнее, чем со средним в гамме)
    bool regionAverage(int region, const RECT& sub, float rgb[3], int detail = 8, bool linear = false) const;
    // Где лежит участок sub области на уровне mip, где он не больше detail px по большей стороне: текстура, уровень,
    // прямоугольник — для чтения без ожидания GPU (render/Readback.h)
    bool regionMip(int region, const RECT& sub, int detail, ID3D11Texture2D*& tex, UINT& level, D3D11_BOX& box) const;
    // Средний цвет пикселей BGRA (w × h, шаг строки pitch) — тот же счёт, что у regionAverage: общий у чтения с ожиданием и
    // без него (render/Readback.h), чтобы оба давали одно и то же
    static void averagePixels(const uint8_t* data, UINT pitch, UINT w, UINT h, bool linear, float rgb[3]);

    // Из UI-потока по WM_APP_BACKDROP (и при смене областей). Вызывает onChanged изменившихся областей.
    void update();

private:
    void updateOnce();
    struct Impl;
    std::unique_ptr<Impl> impl_;
    HMONITOR monitor_ = nullptr;
};

} // namespace tahoe
