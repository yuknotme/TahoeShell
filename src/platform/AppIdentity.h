#pragma once
#include "common.h"

namespace tahoe {

// Кому принадлежит окно: путь к exe и/или AppUserModelID (UWP, упакованные и многие Win32-приложения).
struct AppIdentity {
    std::wstring exePath;   // в нижнем регистре
    std::wstring aumid;
    DWORD pid = 0;

    bool empty() const { return exePath.empty() && aumid.empty(); }
    // Ключ группировки окон в одну иконку Dock
    std::wstring key() const { return !aumid.empty() ? L"aumid:" + aumid : L"exe:" + exePath; }
};

AppIdentity identifyWindow(HWND hwnd);
std::wstring exePathForPid(DWORD pid);
// Человеческое имя: FileDescription из ресурса версии, иначе имя файла
std::wstring displayNameForExe(const std::wstring& exePath);
// Поле ресурса версии («CompanyName», «FileDescription»…); пусто — нет
std::wstring exeVersionField(const std::wstring& exePath, const wchar_t* field);
std::wstring displayNameForAumid(const std::wstring& aumid);

} // namespace tahoe
