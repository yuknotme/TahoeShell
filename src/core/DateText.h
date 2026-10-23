#pragma once
#include "common.h"

namespace tahoe {

// Дата по шаблону GetDateFormatEx («ddd, d MMM») на языке locale ("" — регион Windows). Для русского сокращённый
// месяц — как у macOS (ICU): «окт.», «февр.», «сент.», «нояб.», «мая» (у Windows — «окт», «фев», «сен»)
std::wstring formatDate(const SYSTEMTIME& st, const std::wstring& format, const std::wstring& locale);

} // namespace tahoe
