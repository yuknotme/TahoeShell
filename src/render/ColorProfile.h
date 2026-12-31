#pragma once
#include "render/Device.h"

#include <string>

namespace tahoe {

class Config;

// Цветовое управление, как у macOS: macOS рисует в sRGB и пересчитывает всё в профиль монитора, Windows отдаёт цвета
// программ на монитор как есть. Эффект D2D ColorManagement sRGB → профиль монитора с этим именем устройства
// («\\.\DISPLAY1»): код модели монитора (PnP, «WAM2700») ищется в theme.colorProfiles. Нет профиля — пусто.
// inverse — обратно: из цветов монитора в sRGB (фон с экрана Windows — для стекла окна, которое пересчитывается целиком)
ComPtr<ID2D1Effect> makeColorManagement(Device& dev, const Config& cfg, const std::wstring& monitorDevice, bool inverse = false);

// Тот же пересчёт sRGB → профиль монитора, но прямо в шейдере стекла (без отдельного прохода по кадру): линейный sRGB ×
// матрица (по строкам) → линейный цвет монитора → степень 1/γ канала
struct DisplayTransform {
    float m[9] = {1, 0, 0, 0, 1, 0, 0, 0, 1};
    float gamma[3] = {2.2f, 2.2f, 2.2f};
};
// Профиль монитора как матрица и гамма (основные цвета rXYZ/gXYZ/bXYZ, кривые — одна степень). false — профиля нет или он
// сложнее (кривые таблицей) — тогда только эффект makeColorManagement
bool makeDisplayTransform(const Config& cfg, const std::wstring& monitorDevice, DisplayTransform& out);

// Содержимое окна (текст, значки, подсветки — всё, что рисует D2D поверх стекла) в цветах монитора: D2D рисует в слой,
// а на поверхность слой ложится через пересчёт. Стекло (шейдер) сюда не входит — оно подобрано прямо по снимкам экрана
// Mac, то есть уже в цветах монитора. Без профиля для монитора — рисование идёт прямо в поверхность, ничего лишнего
class ColorLayer {
public:
    // Монитор окна; true — пересчёт сменился (другой монитор или профиль появился/пропал)
    bool setMonitor(Device& dev, const Config& cfg, const std::wstring& monitorDevice);
    bool active() const { return fx_ != nullptr; }
    ID2D1Effect* effect() const { return fx_.Get(); }
    // Куда рисует содержимое между begin и end: слой (nullptr — пересчёта нет, рисование прямо в поверхность)
    ID2D1Image* target() const { return layer_.Get(); }
    // Окно со слоями (ui/AppWindow, Spec.layeredContent): слой — всегда, и без профиля (его части стирают — там лежат
    // отдельные слои), а пересчёт ложится на поверхность через промежуточную картинку — округлённым до 8 бит, как его
    // же части в слоях DirectComposition: полная перерисовка и слои дают одни и те же пиксели
    void setExact(bool on) { exact_ = on; }
    // SetTarget (слой или сама поверхность) + BeginDraw; слой очищается
    void begin(ID2D1DeviceContext* d2d, ID2D1Bitmap1* surface);
    // EndDraw; со слоем — положить его на поверхность через пересчёт (поверх того, что там уже есть). Код EndDraw
    HRESULT end(ID2D1DeviceContext* d2d, ID2D1Bitmap1* surface);
    // Готовая картинка в цветах монитора (значки из кэша): новая картинка или та же, если пересчёта нет
    ComPtr<ID2D1Bitmap1> convert(ID2D1DeviceContext* d2d, ID2D1Bitmap1* image);

private:
    std::wstring device_;
    bool known_ = false;
    ComPtr<ID2D1Effect> fx_;
    ComPtr<ID2D1Bitmap1> layer_, out_;
    bool exact_ = false;
};

} // namespace tahoe
