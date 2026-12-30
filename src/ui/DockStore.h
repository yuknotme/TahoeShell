#pragma once
#include "common.h"

namespace tahoe {

// Закреплённые элементы Dock. Хранятся в %LOCALAPPDATA%\TahoeShell\dock.json.
// При первом запуске список берётся из MyDockFinder (ico.ini), если он установлен, иначе — Проводник.
struct PinnedEntry {
    enum class Kind { App, Separator, Trash, Stack, Window }; // Stack — папка-стопка (launch = путь папки); Window — свёрнутое окно (не сохраняется)
    Kind kind = Kind::App;
    std::wstring name;
    std::wstring launch;   // путь / url / "aumid:..."
    std::wstring args;
    std::wstring exe;      // для сопоставления с окнами (нижний регистр)
    std::wstring aumid;    // для сопоставления с окнами (нижний регистр)
    std::wstring icon;     // своя картинка (png), необязательно
    // Стопка: порядок файлов («Сортировать» в её меню, как у Mac): "added" (по умолчанию — свежие первыми),
    // "name", "modified", "kind"
    std::string sort;
    // Свой разделитель (Kind::Separator, в dock.json — "divider"): ставит пользователь — меню Dock «Добавить разделитель»,
    // перетаскивается и убирается, как значок. Без флага — разделитель приложений и Корзины (он один и на месте)
    bool divider = false;
};

class DockStore {
public:
    std::vector<PinnedEntry> load();
    void save(const std::vector<PinnedEntry>& entries);
    // Недавние приложения (последнее закрытое — первое): dock-recents.json рядом с dock.json
    std::vector<PinnedEntry> loadRecents();
    void saveRecents(const std::vector<PinnedEntry>& entries);

    static std::vector<PinnedEntry> importMyDockFinder();
    static std::vector<PinnedEntry> defaults();
    static bool normalizeSteam(std::vector<PinnedEntry>& entries);
    static bool normalizeSteamEntry(PinnedEntry& entry);
    static std::wstring findMyDockFinder();
    void ensureDownloadsStack(std::vector<PinnedEntry>& entries);

private:
    static std::wstring path();
};

} // namespace tahoe
