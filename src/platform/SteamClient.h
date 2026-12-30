#pragma once
#include "platform/AppIdentity.h"

namespace tahoe::steam {

// PID и HWND остаются у WebHelper. Для группировки, названия, значка и запуска нужен steam.exe.
bool isClient(std::wstring_view path);
std::wstring clientForHelper(const std::wstring& path);
void normalizeWindow(AppIdentity& app);
bool isGameCommand(const std::wstring& command);
HWND mainWindow(const std::vector<HWND>& windows);
inline constexpr wchar_t mainArgs[] = L"-- \"steam://open/main\"";

} // namespace tahoe::steam
