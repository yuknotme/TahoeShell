#pragma once
#include "common.h"

namespace tahoe::convert {

// Конвертер Spotlight, как у Mac: «5 km in miles», «72 f», «2 гб в мб», «10 usd», «100 евро в рублях», «$50».
// Без второй единицы — в привычную пару (км → мили, °C → °F, валюта → валюта региона Windows, она же → доллары).
// result — «3,11 mi», copy — число для буфера обмена, note — откуда курс («ЦБ РФ, 29.10»)
struct Result {
    std::wstring result, copy, note;
    bool currency = false;
};
bool run(const std::wstring& query, Result& out);

// Курсы валют: из файла в папке данных, свежее 12 ч — сразу; иначе загрузить (сеть, только из фонового потока).
// ЦБ РФ (рубль ко всем), не ответил — open.er-api.com (доллар ко всем)
void loadCachedRates();
bool ratesStale();
bool fetchRates();

} // namespace tahoe::convert
