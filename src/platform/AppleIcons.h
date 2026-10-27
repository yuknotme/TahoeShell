#pragma once
#include "common.h"

// Значки Apple с Mac пользователя. Свои картинки Apple мы не распространяем: каждый выгружает их со своего Mac
// скриптами tools/mac (export-icons.js — программы, разделы Настроек, папки; export-icon-styles.js — стили «Темное» и
// «Прозрачное»; export-icon-types.js — системные типы значков, «Однотонное», цвета папок), архивы распаковываются в
// %LOCALAPPDATA%\TahoeShell\AppleIcons. Здесь — указатель по этой выгрузке: программа Mac, пакет «Системных настроек»
// или системный тип → PNG нужного стиля и размера. Нет выгрузки — пустые пути, и значки остаются прежними.
namespace tahoe::appleicons {

// Стиль «Оформления значков и виджетов» (theme.iconAppearance: default | dark | clear | tinted). «Прозрачное» и
// «Однотонное» у Mac светлые и тёмные — по оформлению системы (ClearDark, TintedDark)
enum class Style { Default, Dark, Clear, Tinted, ClearDark, TintedDark };
Style styleFrom(const std::string& s, bool darkMode);

// Прочитать выгрузку (index-<Стиль>.json, index-extra.json) и таблицу соответствий config/apple-icons.json; повторный
// вызов — заново, только если файлы поменялись
void load(const std::wstring& configDir);
bool available();
// Папка выгрузки (%LOCALAPPDATA%\TahoeShell\AppleIcons; бывает и с вложенной TahoeIcons; у переносной версии без своей
// выгрузки — AppleIcons в папке программы)
std::wstring root();
// Сколько программ этого ПК со значками их Mac-версий (архив с Mac — platform/MacIcons), со значками из App Store
// (platform/AppStoreIcons) и программ самого Mac
int extraApps();
int appStoreApps();
int macApps();
// Растёт, когда выгрузка или таблица соответствий поменялись (load увидел другие файлы) — пора перезагрузить значки
int generation();
// Есть ли в выгрузке этот стиль (а не подмена стилем «По умолчанию»); для «Прозрачного» и «Однотонного» — любой вариант
bool hasStyle(Style style);
// Цвет «Однотонного» — у Mac это цвет акцента (многоцветный — синий): прозрачные значки перекрашиваются в него
void setTint(float r, float g, float b);
// Значки из App Store (platform/AppStoreIcons; theme.appStoreIcons): выключены — их записи в index-extra.json не в счёт.
// Сменили — указатель перечитывается сразу
void setAppStore(bool on);

// Значок по описанию. «Wi-Fi.appex» или «settings:Wi-Fi.appex» — пакет «Системных настроек», «app:Calculator» —
// программа Mac (имя пакета, название или id), «type:com.apple.graphic-icon.gear» — системный тип значка,
// «bundle:<пакет>» — пакет с графическим значком (элементы Пункта управления). Несколько через «|» — первый, что есть.
// visiblePx — видимый размер значка (сквиркл без полей сетки Apple; у Mac значок 20 pt боковой панели — холст 24 px);
// canvasPx — сколько пикселей при рисовании занимает вся картинка (равно её размеру — рисовать 1:1)
std::wstring icon(const std::wstring& spec, Style style, int visiblePx, float* canvasPx);

// Программа Mac (имя пакета, его название на Mac или id): PNG ближайшего размера не меньше px в стиле; если в этом
// стиле её нет — в стиле «По умолчанию»
std::wstring app(const std::wstring& macName, Style style, int px);
// Программа Windows → значок её двойника на Mac: по таблице (Проводник → Finder, «Калькулятор» → Calculator…), затем
// по совпадению названий (Telegram, Discord, Steam — если стоят и на Mac). Пусто — двойника нет
std::wstring forWindowsApp(const std::wstring& name, const std::wstring& exe, const std::wstring& aumid, Style style, int px);
// Имя программы Mac — двойника программы Windows (для описаний «app:…»); пусто — двойника нет
std::wstring macTwin(const std::wstring& name, const std::wstring& exe, const std::wstring& aumid);
// Расширение «Системных настроек» (имя пакета: «Wi-Fi.appex»…): значок пакета
std::wstring settings(const std::wstring& bundle, Style style, int px);
// То же, но по видимому размеру (см. icon)
std::wstring settingsIcon(const std::wstring& bundle, Style style, int visiblePx, float* canvasPx);
// Папка: folder | downloads | documents | desktop | home | applications; цветом color (ключ акцента; пусто — как у Mac
// по умолчанию). Стили папкам не нужны: их цвет — «Цвет папок»
std::wstring folder(const std::string& kind, const std::string& color, int px);
// Вид папки Mac для папки Windows: «Загрузки», «Документы», «Рабочий стол», домашняя, остальные — folder
std::string folderKind(const std::wstring& path);
// Цвет папок для folder(): «Цвет папок» (theme.folderColor), «auto» — цветом акцента; синий и многоцветный — пусто
// (синие папки Mac, как их рисует Finder)
std::string folderColor(const std::string& setting, const std::string& accent);
// Корзина Dock, пустая или полная (CoreTypes: TrashIcon / FullTrashIcon — полупрозрачное «стекло», как в Dock Tahoe)
std::wstring trash(bool full, Style style, int px);
// Картинка каталога Assets.car пакета Mac из выгрузки: assets\<пакет>\<файл> («Appearance.appex», «GlassClear@2x.png»);
// пусто — её нет
std::wstring asset(const std::wstring& bundle, const std::wstring& file);

} // namespace tahoe::appleicons
