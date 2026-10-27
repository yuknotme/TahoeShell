#pragma once
#include "setup/SetupWindow.h"

#include <mutex>
#include <thread>

namespace tahoe::setup {

// Куда ставить. Самопроверка пишет в свою папку и систему не трогает (system = false)
struct InstallTargets {
    std::wstring userJson;     // личные настройки (Config::userPath())
    std::wstring doneMarker;   // отметка «ассистент пройден» — рядом с ними
    std::wstring autostartCmd; // команда запуска при входе в Windows
    bool system = true;        // тема Windows, запуск при входе, журнал буфера обмена
};

// Отметка о пройденном ассистенте (%LOCALAPPDATA%\TahoeShell\setup-done)
std::wstring doneMarkerPath();
// Первый запуск: ни личных настроек, ни отметки — ассистент открывается до оболочки
bool needed();
// Выбор в ассистенте → поля user.json (поверх того, что там уже есть)
void applyChoices(const Choices& ch, const Config& cfg, Json& user);
// Есть ли SF Pro (в Windows или в папке fonts программы) и значки Apple (своя выгрузка или папка AppleIcons программы)
bool fontsAvailable(IDWriteFactory* dw);
bool iconsAvailable();

// Установка в фоне: шаги по порядку (шрифты, значки, настройки, запуск при входе), после каждого — WM_APP_SETUP окну
// notify. Шрифты и значки ничего не копируют — программа берёт их из своей папки; шаги лишь проверяют, что они на месте
class Installer {
public:
    ~Installer();
    void start(const Choices& ch, const Config& cfg, const InstallTargets& t, const InstallState& found, HWND notify);
    InstallState state() const;

private:
    void step(HWND notify, const std::function<void(InstallState&)>& change);
    std::thread thread_;
    mutable std::mutex mutex_;
    InstallState state_;
};

} // namespace tahoe::setup
