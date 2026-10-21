#pragma once
#include "common.h"

#include <map>

namespace tahoe {

// Что Windows 11 помнит о значках трея: HKCU\Control Panel\NotifyIconSettings\<id> — путь к программе, номер
// значка (UID) или его GUID (IconGuid), «показывать на панели задач» (IsPromoted), первая подпись (InitialTooltip)
// и снимок картинки (IconSnapshot, PNG). Записей у программы бывает несколько: старые версии и разные значки —
// у Explorer их десяток (громкость, сеть, «Безопасное извлечение», Bluetooth…).
struct WindowsTrayIcon {
    bool promoted = false;
    std::wstring tooltip;
    std::vector<uint8_t> snapshot; // PNG
};

// Ключ — как TrayIcon::key: «путь к exe в нижнем регистре|{GUID}» или «…|#uID»
std::map<std::wstring, WindowsTrayIcon> readWindowsTrayIcons();

// Путь к exe (нижний регистр) из ключа значка
inline std::wstring trayKeyExe(const std::wstring& key) {
    size_t bar = key.rfind(L'|');
    return bar == std::wstring::npos ? key : key.substr(0, bar);
}

// Картинка из снимка (PNG) — значок, который можно нарисовать, как присланный программой; nullptr — не вышло
HICON iconFromPng(const std::vector<uint8_t>& png);

} // namespace tahoe
