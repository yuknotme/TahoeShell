#pragma once
#include "core/Config.h"
#include "platform/TrayHost.h"

#include <map>

namespace tahoe {

// Какие значки трея закреплены в строке меню, а какие — в полосе скрытых значков (кнопка-шеврон).
// Решение пользователя хранится в user.json → tray.pinned / tray.hidden по постоянному ключу значка
// («путь к exe|guid» или «путь к exe|#uID»). Порядок поиска решения:
//   1) точный ключ — значок уже закрепляли или убирали;
//   2) то же приложение (exe) — у некоторых программ номер значка меняется от запуска к запуску (Raycast,
//      WhatsApp получают новый GUID каждый раз);
//   3) выбор, сделанный в Windows для этого значка (Параметры → Панель задач → «Другие значки»), — чтобы при первом
//      запуске на строке были те же значки, что были на панели задач; затем — по exe;
//   4) иначе спрятан: новые значки не захламляют строку меню (как в Windows 11).
// Шаги «по exe» не годятся для программ-«хозяев» многих разных значков: у Explorer это громкость, сеть,
// Bluetooth, «Безопасное извлечение»… — для них решение только по самому значку.
class TrayPins {
public:
    // persist = false — для самопроверки: решения живут только в памяти, user.json не трогаем
    void load(Config* cfg, bool persist);
    bool isPinned(const TrayIcon& icon) const;
    void setPinned(const TrayIcon& icon, bool pinned);
    // Есть ли решение пользователя (а не умолчание)
    bool decided(const TrayIcon& icon) const;
    // Программа, у которой много разных значков (Explorer), — решения «по exe» к ней не применяются
    static bool multiIconHost(const std::wstring& exePath);

private:
    void save();
    void readWindowsChoices();

    Config* cfg_ = nullptr;
    bool persist_ = false;
    std::map<std::wstring, bool> keys_;         // точный ключ → закреплён
    std::map<std::wstring, bool> exes_;         // exe → последнее решение для этого приложения
    std::map<std::wstring, bool> windowsIcons_; // ключ значка → «показывать на панели задач» в Windows
    std::map<std::wstring, bool> windowsExes_;  // exe → то же, если хоть один его значок показан
};

} // namespace tahoe
