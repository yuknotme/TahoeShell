#pragma once
#include "common.h"

namespace tahoe {

// Дата по шаблону GetDateFormatEx («ddd, d MMM») на языке locale ("auto" — язык интерфейса TahoeShell, "" — регион
// Windows). Для русского сокращённый месяц — как у macOS (ICU): «окт.», «февр.», «сент.», «нояб.», «мая» (у Windows —
// «окт», «фев», «сен»)
std::wstring formatDate(const SYSTEMTIME& st, const std::wstring& format, const std::wstring& localeSetting);

// Шаблон даты строки меню на языке интерфейса: у русского Mac «Чт, 22 окт.», у английского — «Thu Oct 22»
// (настройки хранят русский шаблон; свой шаблон пользователя не трогаем)
std::wstring menuBarDateFormat(const std::wstring& format);

} // namespace tahoe
