#pragma once
#include "platform/SearchService.h"

namespace tahoe::appcategories {

// Категории программ — плашки над сеткой «Приложений» Spotlight (у Mac — категории App Store; у Windows их нет):
// таблица config/app-categories.json — слова названия и других имён, имя exe, начало AUMID → категория. Перечитывается,
// только если файл поменялся
void load(const std::wstring& configDir);
// Категории в порядке плашек (строки интерфейса — переводятся при показе); последняя — «Другое»
const std::vector<std::wstring>& names();
// Номер категории программы в names(); без совпадений — последняя («Другое»)
int of(const SearchItem& app);

} // namespace tahoe::appcategories
