#pragma once
#include "common.h"

namespace tahoe {

// source: путь к exe/lnk/url или "aumid:<AUMID>". Запуск идёт в фоновом потоке — ShellExecute бывает медленным.
void launchApp(const std::wstring& source, const std::wstring& args = {});
// Вывести окно на передний план (восстановив, если свернуто).
void activateWindow(HWND hwnd);
void minimizeWindow(HWND hwnd);
// Вежливо закрыть окно (как «Завершить» в macOS — приложение может спросить про сохранение)
void closeWindow(HWND hwnd);
// Открыть папку/объект шелла (Корзина и т.п.)
void openShellPath(const std::wstring& path);
// Показать файл в Проводнике (аналог «Показать в Finder»)
void revealInExplorer(const std::wstring& path);
// Все окна приложения на передний план (как клик по значку в Dock macOS): windows — в z-порядке, верхнее первым
void activateWindows(const std::vector<HWND>& windows);
// Завершить процесс окна принудительно (как «Завершить принудительно» в macOS)
void killWindowProcess(HWND hwnd);
// «Открывать при входе»: ярлык в папке автозагрузки пользователя (shell:startup) с именем name
bool loginItemEnabled(const std::wstring& name);
void setLoginItem(const std::wstring& name, const std::wstring& source, const std::wstring& args, bool on);

} // namespace tahoe
