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
// Окно запроса прав администратора (consent.exe, UAC)
inline bool isConsentExe(const std::wstring& exePath) {
    return exePath.size() >= 12 && exePath.compare(exePath.size() - 12, 12, L"\\consent.exe") == 0;
}
// Программы на Squirrel (Discord, Slack, GitHub Desktop…): exe лежит в <корень>\app-<версия>\, рядом с папками версий —
// Update.exe. Каждое обновление — новая папка, старая удаляется: путь из закреплённого значка умирает.
// Ключ сравнения «та же программа»: путь без папки версии (для остальных — путь как есть), в нижнем регистре
std::wstring stableExeKey(const std::wstring& exePath);
// Путь того же exe в самой новой папке версии, где он есть; пусто — не Squirrel или не нашёлся
std::wstring currentSquirrelExe(const std::wstring& exePath);
std::wstring exePathForPid(DWORD pid);
// Человеческое имя: FileDescription из ресурса версии, иначе имя файла
std::wstring displayNameForExe(const std::wstring& exePath);
// Поле ресурса версии («CompanyName», «FileDescription»…); пусто — нет
std::wstring exeVersionField(const std::wstring& exePath, const wchar_t* field);
std::wstring displayNameForAumid(const std::wstring& aumid);

} // namespace tahoe
