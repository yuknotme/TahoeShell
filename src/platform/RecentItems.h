#pragma once
#include "common.h"

namespace tahoe {

// Недавние объекты (меню-логотип → «Недавние объекты», как у macOS). Только чтение:
//   программы — журнал запусков Windows (UserAssist: по нему «Пуск» показывает недавние; время последнего запуска);
//   документы — ярлыки папки «Недавние» Windows (FOLDERID_Recent), только файлы, которые ещё есть.
// Звать из фонового потока с COM (STA): разбор ярлыков и имён программ ждёт оболочку
struct RecentItem {
    std::wstring name;
    std::wstring launch;     // путь (exe, ярлык, документ) или "aumid:<AUMID>"
    uint64_t time = 0;       // FILETIME последнего запуска / открытия
};

struct RecentLists {
    std::vector<RecentItem> apps, docs;
};

// count — сколько показать в каждом разделе; clearedAt — FILETIME «Очистить меню»: что раньше — не показываем
RecentLists readRecentItems(size_t count, uint64_t clearedAt);
// То же с разным числом программ и документов (Spotlight: пять недавних программ и все недавние документы)
RecentLists readRecentItems(size_t apps, size_t docs, uint64_t clearedAt);
// Программа, которая открывает файл по двойному щелчку («Фотографии», «Блокнот»); пусто — не назначена
std::wstring defaultAppName(const std::wstring& path);
// Значок программы по умолчанию для файла — источник для IconLoader: «aumid:<id>» у программ Store, путь к exe у
// обычных; пусто — не нашлась
std::wstring defaultAppIcon(const std::wstring& path);
uint64_t fileTimeNow();

} // namespace tahoe
