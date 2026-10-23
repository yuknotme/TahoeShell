#pragma once
#include "common.h"

// Названия языков и регионов на нужном языке — из ICU, встроенной в Windows 10 1903+ (icu.dll), как у Mac (CLDR):
// Windows отдаёт их на языке системы («United States»), а интерфейс у нас может быть другим. Нет icu.dll — пустая строка.
// Первая буква — заглавная («Английский (Соединенные Штаты)», как в списках Mac). in = nullptr — язык интерфейса TahoeShell.
namespace tahoe::localeNames {

std::wstring language(const std::wstring& tag, const char* in = nullptr);  // «en-US» → «Английский»
std::wstring country(const std::wstring& region, const char* in = nullptr); // «US» → «Соединенные Штаты»
std::wstring display(const std::wstring& tag, const char* in = nullptr);   // «en-US» → «Английский (Соединенные Штаты)»
std::wstring native(const std::wstring& tag);                           // «en-US» → «English», «ru» → «Русский»

} // namespace tahoe::localeNames
