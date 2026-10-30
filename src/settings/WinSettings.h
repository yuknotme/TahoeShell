#pragma once
#include "common.h"

// Настройки Windows для «Системных настроек»: реестр, SystemParametersInfo, рассылка изменений.
// Только документированные пути Windows (или широко известные ключи реестра, которые «Параметры» пишут сами).
namespace tahoe::win {

DWORD regDword(HKEY root, const wchar_t* path, const wchar_t* name, DWORD def);
bool setRegDword(HKEY root, const wchar_t* path, const wchar_t* name, DWORD value);
std::wstring regString(HKEY root, const wchar_t* path, const wchar_t* name, const std::wstring& def = {});
bool setRegString(HKEY root, const wchar_t* path, const wchar_t* name, const std::wstring& value);
bool regExists(HKEY root, const wchar_t* path);
std::vector<std::wstring> regSubkeys(HKEY root, const wchar_t* path);
std::vector<uint8_t> regBinary(HKEY root, const wchar_t* path, const wchar_t* name);

// Рассылка «настройка изменилась» (WM_SETTINGCHANGE) — без ожидания зависших окон
void broadcastSetting(const wchar_t* area = nullptr, UINT spi = 0);

// SystemParametersInfo
UINT spiUint(UINT action, UINT def = 0);
bool spiBool(UINT action);
bool setSpi(UINT action, UINT uiParam, void* pv = nullptr); // с записью в профиль и рассылкой

// Оформление Windows: светлое/тёмное для приложений и системы
bool windowsDark();
void setWindowsDark(bool dark);
bool transparencyOn();
void setTransparency(bool on);

// Компьютер
std::wstring computerName();
std::wstring windowsVersion();      // «Windows 11 Pro 25H2 (26200.1234)»
std::wstring cpuName();
std::wstring gpuName();
uint64_t memoryBytes();
std::wstring memoryDescription();             // «32 ГБ 3200 MHz DDR4» (SMBIOS: частота и тип модулей); без них — только объём
std::wstring formatBytes(uint64_t bytes);   // «16 ГБ», «186,82 ГБ»
std::wstring biosSerial();                   // серийный номер (WMI Win32_BIOS), может быть пусто
std::wstring modelName();                    // производитель и модель
std::wstring productName();                  // как «MacBook Pro» в «Описании»: модель или «Настольный компьютер» у самосборного
std::wstring boardName();                    // системная плата (производитель и модель)
// То же из строк SMBIOS (производитель и модель системы, производитель и модель платы) — для проверки без реестра:
// переменная окружения TAHOE_ABOUT_TEST="произв.|модель|произв. платы|плата" подменяет их в «Об этом компьютере»
std::wstring productNameFrom(const std::wstring& maker, const std::wstring& model, const std::wstring& board);
std::wstring boardNameFrom(const std::wstring& maker, const std::wstring& model);
std::wstring currentWallpaper();             // картинка рабочего стола; пусто — сплошной цвет
std::wstring monitorWallpaper(const RECT& monitorRect); // картинка этого монитора (при разных обоях); пусто — нет (живые обои)
COLORREF desktopColor();                     // цвет рабочего стола (вокруг картинки или без неё)
std::wstring userName();                     // отображаемое имя пользователя
std::wstring userDisplayName();              // имя из учётной записи Microsoft / «Полное имя» (WinUser.cpp); пусто — нет
// Формат региона пользователя (HKCU\Control Panel\International → regName), иначе — значение языка по умолчанию.
// GetLocaleInfoEx в своей программе после SetLocaleInfo отдаёт старое значение из кэша — поэтому реестр
std::wstring intlValue(LCTYPE type, const wchar_t* regName);
// Заставка: включена ли и через сколько секунд; задать (0 — выключить). На части сборок Windows 11 системный вызов
// заставки отклоняется (ошибка 329) — тогда значения пишутся в реестр, как это делает классическое окно «Заставка»
bool screenSaverActive();
UINT screenSaverTimeout();
void setScreenSaver(UINT seconds);
bool screenSaverSecure();
void setScreenSaverSecure(bool on);
std::wstring userEmail();                    // учётная запись Microsoft, если есть
std::wstring userPicture();                  // путь к фото учётной записи (если есть)
bool isAdmin();

// Запустить себя с правами администратора для одного действия (запрос UAC, как замок на Mac); true — выполнено
bool runElevated(const std::wstring& args);

// «Песочница» для обхода всех кнопок (--click-all): пока она включена, запись в реестр, системные параметры, запуск
// программ, команды оболочке, запись user.json, права администратора и подключение к сетям не выполняются, а только
// пишутся в журнал. sandboxBlocks(что) — true: действие заблокировано (и записано)
void setSandbox(std::function<void(const std::wstring&)> log);   // пусто — выключить
bool sandboxBlocks(const std::wstring& what);

} // namespace tahoe::win
