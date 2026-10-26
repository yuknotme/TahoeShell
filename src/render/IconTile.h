#pragma once
#include "core/Config.h"
#include "platform/IconLoader.h"
#include "render/Device.h"

namespace tahoe {

// Значок программы плиткой в сетке Apple — одна на Dock, переключатель программ и Spotlight. Плитка N × N px, видимый
// сквиркл значка — N·dock.iconFraction по центру:
//  Apple    — значок из выгрузки Mac: его холст (сквиркл 824/1024) растягивается так, чтобы сквиркл был ровно сквирклом
//             плитки;
//  Original — картинка как есть во всю плитку (паки значков, Корзина, стопки, «Как есть»);
//  Plate    — подложка Tahoe: серый сквиркл, картинка внутри на plateContent его стороны, светлая кромка по краю, тень;
//  Auto     — квадратная картинка «во всю плитку» обрезается сквирклом, остальные — на подложку (как Tahoe поступает со
//             значками, не вписанными в сквиркл)
enum class IconTileKind { Apple, Original, Plate, Auto };

// Плитка в sRGB (без пересчёта в профиль монитора); nullptr — не вышло. Рисует общим контекстом D2D устройства —
// звать вне BeginDraw/EndDraw другой цели
ComPtr<ID2D1Bitmap1> renderIconTile(Device& dev, const Config& cfg, const IconImage& img, IconTileKind kind, float N);
// Значки программ Windows по настройке Dock «Значки программ Windows»: Авто / На подложке / Как есть
IconTileKind windowsIconKind(const Config& cfg);
// Подложка тёмная? Она — по стилю значков Apple, а не по оформлению системы: у Mac стиль «По умолчанию» светлый и в
// тёмном оформлении (значки Apple рядом — тоже светлые), «Тёмное» и тёмные «Прозрачное»/«Однотонное» — на тёмной
bool darkIconPlate(const Config& cfg);
// Картинка «во всю плитку» (квадрат или скруглённый квадрат) — её обрезают сквирклом; иначе — на подложку
bool isFullBleed(const IconImage& img);
// Непрозрачная часть картинки (px картинки)
D2D1_RECT_F opaqueBounds(const IconImage& img);

} // namespace tahoe
