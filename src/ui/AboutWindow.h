#pragma once
#include "design/Design.h"
#include "platform/IconLoader.h"
#include "ui/TahoeWindow.h"

namespace tahoe {

// «Об этом компьютере» — «Об этом Mac» Tahoe [M] запись Mac пользователя 2026-10-25 23.53.43: окно без заголовка
// (светофор — только «закрыть», жёлтая и зелёная серые), фон — материал окна; картинка устройства (у нас — монитор или
// ноутбук с обоями рабочего стола на экране), модель жирным, под ней системная плата; строки «Процессор, Графика,
// Память, Серийный номер, Windows» — подпись по правому краю колонки, значение тусклее с переносом; «Подробнее…» —
// «Системные настройки» → «Основные» → «Описание»; внизу копирайт. Одно на всю оболочку (повторно — вперёд)
class AboutWindow : public TahoeWindow {
public:
    AboutWindow() {
        windowTitle = L"Об этом компьютере";
        minimizable_ = false;
    }
    void setAppWindow(HWND app) { app_ = app; }
    // desktop — фон монитора «только рабочий стол» (составной без окон: живые обои Wallpaper Engine тоже, Backdrop::
    // startComposite; или картинка обоев): по нему цвет фона окна, как у Mac, — окна позади его не окрашивают; из него же
    // картинка для экрана устройства, если у обоев нет файла
    void openOn(const MonitorInfo& monitor, Backdrop* desktop);
    // Фоны мониторов пересоздаются — свою область на старом не трогать (сам фон, возможно, уже удалён)
    void forgetMaterial() {
        source_ = regionOn_ = nullptr;
        region_ = picRegion_ = -1;
        material_.Reset();
    }

    // Самопроверка
    int testRowCount() const { return (int)rows_.size(); }
    RectF testButton() const { return button_; }
    bool testPressButton(); // «Подробнее…» без открытия настроек: true — нажалась бы

protected:
    void drawBody(ID2D1DeviceContext* d2d, float a) override;
    void drawGlass(ID3D11RenderTargetView* rtv, UINT w, UINT h, const BackdropView& bg, float a) override;
    void onHide() override;
    void onRelocated(Backdrop* b) override;
    bool bodyMouse(UINT msg, POINT p) override;

private:
    struct Row {
        std::wstring label, value;
        bool mono = false;   // серийный номер — моноширинным, как у Mac
        float baseline = 0;  // первая строка, px от верха окна
        int lines = 1;
    };
    void collect();              // сведения о компьютере (быстрые: реестр, DXGI, SMBIOS)
    float layoutRows();          // базовые линии строк; высота окна, pt
    void loadWallpaper();        // картинка рабочего стола для экрана устройства — в фоне
    Font monoFont(float sizePt) const;
    ComPtr<IDWriteTextLayout> valueLayout(const Row& r) const;

    HWND app_ = nullptr;
    std::wstring model_, subtitle_;
    std::vector<Row> rows_;
    bool laptop_ = false;
    Color desktop_{0.2f, 0.3f, 0.5f, 1};
    // Фон окна [M] как у Mac: обои под окном, размытые далеко за его края (aboutBlur) и переведённые в CIELAB
    // (aboutLab*) — по каждой точке. Считается на процессоре по уменьшенной копии фона (своя область фона с запасом
    // вокруг окна), заново — когда окно сдвинули. false — фона ещё нет
    bool computeMaterial();
    Backdrop* source_ = nullptr;   // откуда фон: «только обои» или захват экрана монитора
    Backdrop* regionOn_ = nullptr; // на каком фоне заведена своя область
    int region_ = -1;
    RECT materialFor_{};           // для какого места окна посчитан
    bool frameDirty_ = false;      // пришёл новый кадр рабочего стола (живые обои) — пересчитать, не чаще aboutRefresh
    ULONGLONG computedAt_ = 0;
    ComPtr<ID2D1Bitmap> material_;
    float materialCell_ = 1;       // px окна на клетку картинки фона
    ComPtr<ID2D1Bitmap> wallpaper_;
    uint64_t wallpaperGen_ = 0;
    bool wallpaperFromDesktop_ = false; // у обоев нет файла — картинка устройства из фона рабочего стола
    int picRegion_ = -1;                // своя область фона на весь монитор — для неё
    float buttonTop_ = 0, copyrightTop_ = 0; // pt
    RectF button_;                           // px
    bool pressed_ = false, testMode_ = false;
};

} // namespace tahoe
