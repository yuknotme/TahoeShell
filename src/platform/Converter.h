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

// Число из цифр, точек и запятых (без знака) — для конвертера и калькулятора Spotlight. «1.5» и русское «1,5» —
// полтора; запятые — разряды, когда это однозначно: их несколько («1,000,000»), за ними точка («12,500.75») или
// английский интерфейс и после запятой ровно три цифры («1,500»). Неразборчивое («1.2.3», «1,5,3», «1.500,25») —
// false: лучше без ответа, чем молча неверный (раньше «1,500 usd» в английском считалось как 1.5, «1,000,000+1» — 2)
bool parseNumber(const std::wstring& s, double& out);

// Курсы валют: из файла в папке данных, свежее 12 ч — сразу; иначе загрузить (сеть, только из фонового потока).
// ЦБ РФ (рубль ко всем), не ответил — open.er-api.com (доллар ко всем). cancel — заканчивать (выход оболочки):
// cancelFetch() из другого потока обрывает идущий запрос, и fetchRates сразу возвращает false
void loadCachedRates();
bool ratesStale();
bool fetchRates(const std::atomic<bool>& cancel);
void cancelFetch();

} // namespace tahoe::convert
