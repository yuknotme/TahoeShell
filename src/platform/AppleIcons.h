#pragma once
#include "common.h"

// Значки Apple с Mac пользователя. Свои картинки Apple мы не распространяем: каждый выгружает их со своего Mac
// скриптом tools/mac/export-icons.js (по разу на стиль «Оформления значков»), архив TahoeIcons.zip распаковывается в
// %LOCALAPPDATA%\TahoeShell\AppleIcons. Здесь — указатель по этой выгрузке: программа Mac или пакет «Системных
// настроек» → PNG нужного стиля и размера. Нет выгрузки — пустые пути, и значки остаются прежними.
namespace tahoe::appleicons {

// Стиль «Оформления значков и виджетов» (theme.iconAppearance): default | dark | clear | tinted
enum class Style { Default, Dark, Clear, Tinted };
Style styleFrom(const std::string& s);

// Прочитать выгрузку (index-<Стиль>.json) и таблицу соответствий config/apple-icons.json; повторный вызов — заново
void load(const std::wstring& configDir);
bool available();
// Растёт, когда выгрузка или таблица соответствий поменялись (load увидел другие файлы) — пора перезагрузить значки
int generation();

// Программа Mac (имя пакета, его название на Mac или id): PNG ближайшего размера не меньше px в стиле; если в этом
// стиле её нет — в стиле «По умолчанию»
std::wstring app(const std::wstring& macName, Style style, int px);
// Программа Windows → значок её двойника на Mac: по таблице (Проводник → Finder, «Калькулятор» → Calculator…), затем
// по совпадению названий (Telegram, Discord, Steam — если стоят и на Mac). Пусто — двойника нет
std::wstring forWindowsApp(const std::wstring& name, const std::wstring& exe, const std::wstring& aumid, Style style, int px);
// Расширение «Системных настроек» (имя пакета: «Wi-Fi.appex»…): значок пакета
std::wstring settings(const std::wstring& bundle, Style style, int px);
// То же, но по видимому размеру — сквиркл без полей сетки Apple (значок 20 pt боковой панели Mac — холст 24 px).
// canvasPx — сколько пикселей при рисовании занимает вся картинка (равно её размеру — рисовать 1:1)
std::wstring settingsIcon(const std::wstring& bundle, Style style, int visiblePx, float* canvasPx);
// Папка: folder | downloads | documents | desktop | home | applications
std::wstring folder(const std::string& kind, Style style, int px);
// Корзина Dock, пустая или полная (CoreTypes: TrashIcon / FullTrashIcon — полупрозрачное «стекло», как в Dock Tahoe)
std::wstring trash(bool full, Style style, int px);
// Картинка каталога Assets.car пакета Mac из выгрузки: assets\<пакет>\<файл> («Appearance.appex», «GlassClear@2x.png»);
// пусто — её нет
std::wstring asset(const std::wstring& bundle, const std::wstring& file);
// Есть ли в выгрузке этот стиль (а не подмена стилем «По умолчанию»)
bool hasStyle(Style style);

} // namespace tahoe::appleicons
