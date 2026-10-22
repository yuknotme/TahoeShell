#pragma once
#include "render/Device.h"

namespace tahoe {

// Значок приложения «Системные настройки» для Dock (PNG 256 px в папке данных): серый сквиркл с шестерёнкой, как у
// раздела «Основные». Рисуется один раз; пустая строка — не получилось
std::wstring settingsAppIconPath(Device& dev);
// Значок (HICON, например трея) в PNG в родном размере — для списков в «Системных настройках»
bool saveIconPng(Device& dev, HICON icon, const std::wstring& path);

} // namespace tahoe
