#pragma once
#include "common.h"
#include "finder/FinderInbox.h"

// Боковая панель Finder — что в ней (docs/finder-app.md §5 Sidebar): «Избранное» — известные папки Windows (Рабочий стол,
// Документы, Загрузки, Изображения, Музыка, Видео, домашняя), «Места» — диски с их именами. Читается в фоне: имя
// отключённого сетевого диска Windows ищет десятки секунд — окно в это время уже работает, имя приходит потом.
namespace tahoe::finder {

struct Place {
    std::wstring title;      // подпись
    bool uiString = false;   // подпись — строка интерфейса TahoeShell (переводится), иначе — как есть (имя диска, пользователя)
    std::wstring path;
    std::string symbol;      // символ SF (как у Finder Tahoe)
    std::wstring macIcon;    // запасной значок из выгрузки Mac (CoreTypes: SidebarDocumentsFolder…) — если нет шрифта символов
    int section = 0;         // 0 — «Избранное», 1 — «Места»
};

struct Places {std::vector<Place> items;bool ready=false;};
using PlacesInbox=Inbox<Places>;
void loadPlacesAsync(SerialJobs& jobs, PlacesInbox::Ticket ticket);

} // namespace tahoe::finder
