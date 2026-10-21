#pragma once
#include "common.h"

namespace tahoe {

// Запуск при входе в Windows: задача планировщика «TahoeShell» (при входе пользователя, без задержки) плюс запасная
// запись HKCU\Software\Microsoft\Windows\CurrentVersion\Run → «TahoeShell». Проверка: TahoeShell.exe --autostart on|off
bool autostartEnabled();
bool setAutostart(bool enabled, const std::wstring& commandLine);

} // namespace tahoe
