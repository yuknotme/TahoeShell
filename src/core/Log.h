#pragma once
#include "common.h"

namespace tahoe {

// Лог в %LOCALAPPDATA%\TahoeShell\log.txt и в отладчик.
void logInit(const std::wstring& path);
void logLine(const char* fmt, ...);

#define TLOG(...) ::tahoe::logLine(__VA_ARGS__)

} // namespace tahoe
