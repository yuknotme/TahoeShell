#pragma once
#include "common.h"

namespace tahoe {

// Запуск при входе в Windows: задача планировщика «TahoeShell» (при входе пользователя, без задержки) плюс запасная
// запись HKCU\Software\Microsoft\Windows\CurrentVersion\Run → «TahoeShell». Проверка: TahoeShell.exe --autostart on|off
bool autostartEnabled();
bool setAutostart(bool enabled, const std::wstring& commandLine);

// Задача планировщика с наивысшими правами — без расписания, только по запросу оболочки (schtasks /Run из обычных прав
// запускает её с правами администратора, без вопроса). Создать или убрать её можно только с правами администратора —
// Windows спросит (UAC). Проверка: TahoeShell.exe --elevated-helper on|off
bool elevatedTaskExists(const std::wstring& name);
std::wstring taskProgram(const std::wstring& name); // программа задачи («» — задачи нет)
bool setElevatedTask(const std::wstring& name, bool enabled, const std::wstring& exe, const std::wstring& args, const std::wstring& description);
bool runTask(const std::wstring& name);

} // namespace tahoe
