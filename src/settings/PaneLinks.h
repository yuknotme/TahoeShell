#pragma once
#include "common.h"

namespace tahoe::prefs {

// Раздел «Системных настроек» для поиска вне приложения (Spotlight оболочки): тот же список, что в боковой панели
// приложения, — без страниц, только названия, слова для поиска и значки. Открыть — openSettingsApp(id)
struct PaneLink {
    std::string id;
    std::wstring title;                  // по-русски, как в коде (перевод — таблица языка)
    std::vector<std::wstring> keywords;
    std::wstring apple;                  // значок Mac из выгрузки (platform/AppleIcons)
    std::string symbol;                  // символ SF, если выгрузки нет
};
std::vector<PaneLink> paneLinks(); // разделы, которые есть на этом компьютере (PanesIndex.cpp)

} // namespace tahoe::prefs
