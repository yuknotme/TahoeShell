#pragma once
#include "core/Config.h"
#include "platform/TrayHost.h"

#include <map>

namespace tahoe {

// Какие значки трея закреплены в строке меню, а какие спрятаны в окно трея (кнопка-шеврон).
// Решение пользователя хранится в user.json → tray.pinned / tray.hidden по постоянному ключу значка
// («путь к exe|guid» или «путь к exe|#uID»). Порядок поиска решения:
//   1) точный ключ — значок уже закрепляли или убирали;
//   2) то же приложение (exe) — у некоторых программ номер значка меняется от запуска к запуску;
//   3) выбор, сделанный в Windows (Параметры → Панель задач → «Другие значки»), — чтобы при первом
//      запуске на строке были те же значки, что были на панели задач;
//   4) иначе спрятан: новые значки не захламляют строку меню (как в Windows 11).
class TrayPins {
public:
    // persist = false — для самопроверки: решения живут только в памяти, user.json не трогаем
    void load(Config* cfg, bool persist);
    bool isPinned(const TrayIcon& icon) const;
    void setPinned(const TrayIcon& icon, bool pinned);
    // Есть ли решение пользователя (а не умолчание)
    bool decided(const TrayIcon& icon) const;

private:
    void save();
    void readWindowsChoices();

    Config* cfg_ = nullptr;
    bool persist_ = false;
    std::map<std::wstring, bool> keys_;    // точный ключ → закреплён
    std::map<std::wstring, bool> exes_;    // exe → последнее решение для этого приложения
    std::map<std::wstring, bool> windows_; // exe → «показывать на панели задач» в Windows
};

} // namespace tahoe
