#pragma once
#include "common.h"

namespace tahoe {

// Запуск при входе в Windows: HKCU\Software\Microsoft\Windows\CurrentVersion\Run → «TahoeShell».
bool autostartEnabled();
bool setAutostart(bool enabled, const std::wstring& commandLine);

} // namespace tahoe
