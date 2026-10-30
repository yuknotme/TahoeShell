#pragma once
#include "platform/SearchService.h"

namespace tahoe::syssearch {

// Что есть в Windows, но нет в «Пуске», — Spotlight находит и это (как «Системные настройки» у Mac): элементы Панели
// управления («Диспетчер устройств», «Программы и компоненты», «Звук»…) и её задачи («Изменение переменных среды»,
// «Создание и форматирование разделов жёсткого диска»…) — названия на языке Windows, плюс русские и английские имена
// и слова из своих таблиц (Windows на английском, а набирают по-русски — и наоборот); страницы «Параметров Windows»,
// которых нет в «Системных настройках». Медленно (оболочка) — только из потока поиска
std::vector<SearchItem> enumerate();

// Слова страниц «Параметров Windows» для своих разделов «Системных настроек» («разрешение экрана» → «Дисплеи»):
// {раздел, слово}
std::vector<std::pair<std::string, std::wstring>> paneKeywords();

// Другие имена системных программ «Пуска» на обоих языках по имени их exe или оснастки («regedit» → «Редактор реестра»,
// «services.msc» → «Службы»)
void addToolNames(SearchItem& app, const std::wstring& fileNameLower, void (*add)(SearchItem&, std::wstring));

// Открыть элемент или задачу Панели управления («cpl:…»); false — это не такая цель
bool open(const std::wstring& target);

} // namespace tahoe::syssearch
