#pragma once
#include "common.h"

#include <string>

namespace tahoe::sysover {

// Что «Остров» меняет в Windows, чтобы заменить её собственные окна, — и как всё вернуть.
//
// Баннеры уведомлений: у программ ShowBanner = 0 в HKCU\Software\Microsoft\Windows\CurrentVersion\Notifications\Settings\
// <AUMID> — тот же переключатель, что «Показывать баннеры уведомлений» в Параметрах Windows. Уведомления остаются в Центре
// уведомлений, остров их видит и показывает сам. Системные уведомления Windows (Bluetooth, Защитник, обновления — им
// бывают нужны кнопки) не трогаем. Что было до нас — в %LOCALAPPDATA%\TahoeShell\windows-overrides.json: выключили
// функцию, вышли, упали (watchdog, --restore-taskbar) — всё как было. Запись пережила падение — при следующем запуске
// она же и остаётся «как было» (поверх неё ничего не перезаписывается).
//
// Индикатор громкости и медиа-панель Windows ничего в системе не меняют: клавиши громкости и музыки берёт хук клавиатуры
// оболочки (InputHooks::setMediaKeys) — выключили функцию или вышли, хука нет, и всё снова как было.

inline bool shouldReplace(bool requested, bool readerReady, bool allowed, bool quitting) {
    return requested && readerReady && allowed && !quitting;
}
void applyBanners();                               // всем знакомым Windows программам — без баннеров Windows
void suppressBannerFor(const std::wstring& aumid); // программа прислала уведомление впервые — и ей
void restoreBanners();                             // всё как было (по записи); записи нет — ничего
bool bannersOverridden();                          // запись есть — что-то изменено нами
int overriddenCount();                             // скольким программам выключены баннеры (для настроек)

// «Восстановить Windows по умолчанию» и аварийный выход: всё, что меняли, — как было
void restoreAll();

} // namespace tahoe::sysover
