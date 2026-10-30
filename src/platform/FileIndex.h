#pragma once
#include "platform/SearchService.h"

namespace tahoe::fileindex {

// Файлы и папки для Spotlight — прямо из индекса поиска Windows (SystemIndex через OLE DB, как поиск «Пуска»): по
// всем проиндексированным местам, а не только по папке пользователя, за 5–40 мс. Сначала — по имени (каждое слово
// запроса — начало слова имени), потом — по содержимому. Выше — точное начало имени, свои папки (Рабочий стол,
// Документы, Загрузки), недавно изменённые; ниже — служебное (AppData, Program Files, Windows, .dll и т. п.).
// [M] Раньше — выдача окна поиска Проводника по папке пользователя (search-ms:): «Hackintosh» в Загрузках находилось,
// а файлы на других дисках и в индексированных папках вне профиля — нет. false — индекса нет (служба поиска отключена)
bool search(const std::wstring& query, std::vector<SearchItem>& out, const std::function<bool()>& cancelled);

} // namespace tahoe::fileindex
