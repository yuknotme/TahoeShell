#pragma once
#include "common.h"
#include "core/Json.h"

#include <vector>

// Значки Apple для программ, которых нет на Mac пользователя. Два пути, оба кладут значки в выгрузку значков Apple
// (%LOCALAPPDATA%\TahoeShell\AppleIcons, указатель index-extra.json; platform/AppleIcons):
// - скрипт для Mac: TahoeShell вписывает список программ этого ПК в config/mac/export-app-icons.js; скрипт на Mac скачивает
//   Mac-версии этих программ (каталог Homebrew, без установки), снимает значки во всех стилях и делает архив
//   TahoeIcons4.zip — он принимается сюда (importArchive);
// - App Store (platform/AppStoreIcons): картинка программы из Mac App Store, если пользователь это включил.
namespace tahoe::macicons {

struct WantedApp {
    std::wstring name;      // как в Windows («Telegram Desktop», «FL Studio 21»)
    std::wstring exe;       // имя exe, если известно
    std::wstring publisher; // издатель («Valve Corporation»; у пакетов Store — начало имени пакета), если известен
    bool renamed = false;   // название в Dock дал сам пользователь (FL Studio → «Logic Pro»): верим названию, не издателю
};

// Программы Dock и меню «Пуск», у которых ещё нет значка Apple: по одной на название, сначала — из Dock. upgradeAppStore —
// и те, у кого значок пока из App Store (для скрипта: снятый на Mac есть во всех стилях, у App Store — только обычный)
std::vector<WantedApp> wantedApps(bool upgradeAppStore = false);
// Скрипт для Mac со вписанным списком — в папку «Загрузки»; путь к файлу (пусто — не вышло)
std::wstring writeMacScript(const std::wstring& configDir, const std::vector<WantedApp>& apps, const std::wstring& outPath = {});
// Принять архив с Mac (TahoeIcons4.zip): значки — в выгрузку (dest; пусто — appleicons::root()), программы — в
// index-extra.json. Сколько программ добавлено; −1 — не вышло (error — почему)
int importArchive(const std::wstring& zip, std::wstring* error, const std::wstring& dest = {});

// Ключ программы для сравнения названий — как key() в скрипте для Mac: без скобок, разрядности, версии на конце и
// «Desktop», «Browser», «App». «REAPER (x64)» = «Reaper», «FL Studio 21» = «FL Studio»
std::wstring appKey(const std::wstring& name);
// Тот же ли издатель: слово из «Компании» exe (без общих — Inc, Software…; с марками владельца: Microsoft — Mojang) есть
// в тексте о программе (идентификатор, адрес, продавец). Издатель не известен — true
bool samePublisher(const std::wstring& publisher, const std::wstring& vendorText);
// Дописать программы в index-extra.json выгрузки dest (та же программа Windows — заменяется)
bool mergeIndex(const std::wstring& dest, const std::vector<Json>& entries);

// Программа этого ПК со значком из архива с Mac или из App Store (index-extra.json)
struct ExtraApp {
    std::wstring windows;  // название в Windows
    std::wstring mac;      // программа Mac, чей это значок
    std::wstring folder;   // папка значка в выгрузке (Default\apps\…)
    bool appStore = false; // из App Store (иначе — из архива с Mac)
    bool off = false;      // выключен пользователем: у программы её значок Windows
};
std::vector<ExtraApp> extraList();
// Выключить значок программы (не та программа) или включить снова — Настройки → Оформление
bool setExtraOff(const std::wstring& windows, bool off);
// Размеры значков выгрузки (icon@N.png), как в скриптах для Mac
const std::vector<int>& iconSizes();

} // namespace tahoe::macicons
