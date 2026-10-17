#pragma once
#include "common.h"

namespace tahoe {

std::wstring exeDir();          // каталог TahoeShell.exe
std::wstring appDataDir();      // %LOCALAPPDATA%\TahoeShell (создаётся)
bool fileExists(const std::wstring& path);
bool dirExists(const std::wstring& path);
FILETIME fileWriteTime(const std::wstring& path);

} // namespace tahoe
