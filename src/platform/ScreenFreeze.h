#pragma once
#include "common.h"

namespace tahoe {

// Кадр монитора в памяти: BGRA, строка за строкой, альфа — 255; rect — где монитор на экране (физические точки)
struct FrozenScreen {
    HMONITOR monitor = nullptr;
    RECT rect{};
    UINT width = 0, height = 0;
    std::vector<uint8_t> bgra;
};

// Снимок мониторов для «Снимка экрана» (ui/CaptureOverlay, docs/architecture.md → «Снимок экрана в острове»): Windows.Graphics.Capture
// в своём потоке и со своим устройством D3D — первый кадр захвата ждут (десятки мс), а общее устройство рисует в потоке
// интерфейса. Окна, которых не должно быть на снимке (остров), исключают из захвата до вызова (WDA_EXCLUDEFROMCAPTURE).
// Готово — PostMessage(notify, msg, tag, new std::vector<FrozenScreen>) (пустой — не вышло); cursor — с указателем мыши
void freezeScreens(std::vector<std::pair<HMONITOR, RECT>> monitors, bool cursor, HWND notify, UINT msg, WPARAM tag);

// Точки снятых мониторов в прямоугольнике want (экран) → BGRA w×h: только то, что есть на мониторах (окно, заехавшее за
// край, — его видимая часть). corner > 0 и прямоугольник целиком на мониторах — углы прозрачные по кругу этого радиуса
// (цвет под ними остаётся: вставка без прозрачности — обычная вырезка)
bool cropFrozen(const std::vector<const FrozenScreen*>& frames, const RECT& want, float corner, std::vector<uint8_t>& bgra, UINT& w, UINT& h);

} // namespace tahoe
