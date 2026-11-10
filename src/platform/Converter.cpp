#include "platform/Converter.h"
#include "core/Json.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "core/Paths.h"

#include <winhttp.h>

#include <cmath>
#include <fstream>
#include <map>
#include <mutex>
#include <sstream>

#pragma comment(lib, "winhttp.lib")

namespace tahoe::convert {

namespace {

// Единицы: значение в базовой единице измерения = v·factor + offset (смещение — только у температуры, база — кельвины).
// pair — во что переводить, если вторую единицу не набрали
struct Unit {
    const wchar_t* symbol;
    int dimension; // 0 длина, 1 масса, 2 температура, 3 объём, 4 скорость, 5 данные, 6 время, 7 площадь
    double factor, offset;
    const wchar_t* names; // через «|», строчными
    const wchar_t* pair;
};
const Unit kUnits[] = {
    {L"mm", 0, 0.001, 0, L"mm|мм|millimeter|millimeters|миллиметр|миллиметра|миллиметров", L"in"},
    {L"cm", 0, 0.01, 0, L"cm|см|centimeter|centimeters|сантиметр|сантиметра|сантиметров", L"in"},
    {L"m", 0, 1, 0, L"m|м|meter|meters|metre|metres|метр|метра|метров", L"ft"},
    {L"km", 0, 1000, 0, L"km|км|kilometer|kilometers|kilometre|kilometres|километр|километра|километров", L"mi"},
    {L"in", 0, 0.0254, 0, L"in|inch|inches|дюйм|дюйма|дюймов|\"", L"cm"},
    {L"ft", 0, 0.3048, 0, L"ft|foot|feet|фут|фута|футов", L"m"},
    {L"yd", 0, 0.9144, 0, L"yd|yard|yards|ярд|ярда|ярдов", L"m"},
    {L"mi", 0, 1609.344, 0, L"mi|mile|miles|миля|мили|миль|милях", L"km"},
    {L"nmi", 0, 1852, 0, L"nmi|nautical mile|nautical miles|морская миля|морских миль", L"km"},
    {L"mg", 1, 1e-6, 0, L"mg|мг|milligram|milligrams|миллиграмм|миллиграмма|миллиграммов", L"g"},
    {L"g", 1, 0.001, 0, L"g|г|гр|gram|grams|грамм|грамма|граммов", L"oz"},
    {L"kg", 1, 1, 0, L"kg|кг|kilogram|kilograms|килограмм|килограмма|килограммов|кило", L"lb"},
    {L"t", 1, 1000, 0, L"t|т|ton|tons|tonne|tonnes|тонна|тонны|тонн", L"lb"},
    {L"oz", 1, 0.028349523125, 0, L"oz|ounce|ounces|унция|унции|унций", L"g"},
    {L"lb", 1, 0.45359237, 0, L"lb|lbs|pound|pounds|фунт|фунта|фунтов", L"kg"},
    {L"°C", 2, 1, 273.15, L"c|°c|celsius|цельсий|цельсия|градус цельсия|градуса цельсия|градусов цельсия|°", L"°F"},
    {L"°F", 2, 5.0 / 9, 459.67 * 5.0 / 9, L"f|°f|fahrenheit|фаренгейт|фаренгейта|градус фаренгейта|градусов фаренгейта", L"°C"},
    {L"K", 2, 1, 0, L"k|kelvin|кельвин|кельвина|кельвинов", L"°C"},
    {L"ml", 3, 0.001, 0, L"ml|мл|milliliter|milliliters|миллилитр|миллилитра|миллилитров", L"fl oz"},
    {L"l", 3, 1, 0, L"l|л|liter|liters|litre|litres|литр|литра|литров", L"gal"},
    {L"gal", 3, 3.785411784, 0, L"gal|gallon|gallons|галлон|галлона|галлонов", L"l"},
    {L"fl oz", 3, 0.0295735295625, 0, L"fl oz|floz|fluid ounce|fluid ounces", L"ml"},
    {L"cup", 3, 0.2365882365, 0, L"cup|cups|стакан|стакана|стаканов", L"ml"},
    {L"km/h", 4, 1 / 3.6, 0, L"km/h|kmh|kph|км/ч|кмч", L"mph"},
    {L"mph", 4, 0.44704, 0, L"mph|mi/h", L"km/h"},
    {L"m/s", 4, 1, 0, L"m/s|м/с", L"km/h"},
    {L"kn", 4, 0.514444, 0, L"kn|knot|knots|узел|узла|узлов", L"km/h"},
    // Как Проводник: килобайт — 1024 байта
    {L"B", 5, 1, 0, L"b|byte|bytes|байт|байта|байтов", L"KB"},
    {L"KB", 5, 1024.0, 0, L"kb|кб|kilobyte|kilobytes|килобайт|килобайта|килобайтов", L"MB"},
    {L"MB", 5, 1048576.0, 0, L"mb|мб|megabyte|megabytes|мегабайт|мегабайта|мегабайтов", L"GB"},
    {L"GB", 5, 1073741824.0, 0, L"gb|гб|gigabyte|gigabytes|гигабайт|гигабайта|гигабайтов", L"MB"},
    {L"TB", 5, 1099511627776.0, 0, L"tb|тб|terabyte|terabytes|терабайт|терабайта|терабайтов", L"GB"},
    {L"s", 6, 1, 0, L"s|sec|second|seconds|сек|секунда|секунды|секунд", L"min"},
    {L"min", 6, 60, 0, L"min|minute|minutes|мин|минута|минуты|минут", L"h"},
    {L"h", 6, 3600, 0, L"h|hr|hour|hours|ч|час|часа|часов", L"min"},
    {L"d", 6, 86400, 0, L"d|day|days|день|дня|дней|сутки|суток", L"h"},
    {L"wk", 6, 604800, 0, L"wk|week|weeks|неделя|недели|недель", L"d"},
    {L"m²", 7, 1, 0, L"m2|m²|sq m|м2|м²|кв м|кв. м|квадратный метр|квадратных метров", L"ft²"},
    {L"ft²", 7, 0.09290304, 0, L"ft2|ft²|sq ft|square feet|квадратный фут|квадратных футов", L"m²"},
    {L"ha", 7, 10000, 0, L"ha|hectare|hectares|га|гектар|гектара|гектаров", L"acre"},
    {L"acre", 7, 4046.8564224, 0, L"acre|acres|акр|акра|акров", L"ha"},
    {L"km²", 7, 1e6, 0, L"km2|km²|км2|км²|кв км", L"mi²"},
    {L"mi²", 7, 2589988.110336, 0, L"mi2|mi²|sq mi|square miles", L"km²"},
};

struct Currency {
    const wchar_t* code;
    const wchar_t* sign;  // как показывать после числа
    const wchar_t* names; // строчными, через «|»
};
const Currency kCurrencies[] = {
    {L"USD", L"$", L"usd|$|доллар|доллара|долларов|долларах|доллары|бакс|бакса|баксов|dollar|dollars"},
    {L"EUR", L"€", L"eur|€|евро|euro|euros"},
    {L"RUB", L"₽", L"rub|₽|р|руб|рубль|рубля|рублей|рублях|рубли|ruble|rubles|rouble|roubles"},
    {L"GBP", L"£", L"gbp|£|фунт стерлингов|фунтов стерлингов|фунта стерлингов|pound sterling|pounds sterling|british pound"},
    {L"CNY", L"¥", L"cny|yuan|rmb|юань|юаня|юаней|юанях"},
    {L"JPY", L"¥", L"jpy|yen|иена|иены|иен|йена|йены|йен"},
    {L"KZT", L"₸", L"kzt|tenge|тенге|₸"},
    {L"UAH", L"₴", L"uah|hryvnia|гривна|гривны|гривен|грн|₴"},
    {L"BYN", L"Br", L"byn|белорусский рубль|белорусских рублей|белорусского рубля"},
    {L"TRY", L"₺", L"try|lira|лира|лиры|лир|₺"},
    {L"CHF", L"CHF", L"chf|franc|francs|франк|франка|франков"},
    {L"PLN", L"zł", L"pln|zloty|злотый|злотых|злотого"},
    {L"CAD", L"C$", L"cad|canadian dollar|канадский доллар|канадских долларов"},
    {L"AUD", L"A$", L"aud|australian dollar|австралийский доллар|австралийских долларов"},
    {L"INR", L"₹", L"inr|rupee|rupees|рупия|рупии|рупий|₹"},
    {L"KRW", L"₩", L"krw|won|вона|воны|вон|₩"},
    {L"AED", L"AED", L"aed|dirham|дирхам|дирхама|дирхамов"},
    {L"GEL", L"₾", L"gel|lari|лари|₾"},
    {L"AMD", L"֏", L"amd|dram|драм|драма|драмов"},
    {L"AZN", L"₼", L"azn|manat|манат|маната|манатов"},
    {L"UZS", L"UZS", L"uzs|сум|сума|сумов|soum"},
    {L"KGS", L"KGS", L"kgs|сом|сома|сомов"},
    {L"THB", L"฿", L"thb|baht|бат|бата|батов|฿"},
    {L"BRL", L"R$", L"brl|real|reais|реал|реала|реалов"},
    {L"SEK", L"kr", L"sek|шведская крона|шведских крон"},
    {L"NOK", L"kr", L"nok|норвежская крона|норвежских крон"},
    {L"CZK", L"Kč", L"czk|чешская крона|чешских крон"},
    {L"DKK", L"kr", L"dkk|датская крона|датских крон"},
    {L"ILS", L"₪", L"ils|шекель|шекеля|шекелей|₪"},
    {L"MDL", L"MDL", L"mdl|лей|лея|леев"},
    {L"HUF", L"Ft", L"huf|форинт|форинта|форинтов"},
    {L"VND", L"₫", L"vnd|донг|донгов"},
    {L"TJS", L"TJS", L"tjs|сомони"},
};

std::mutex g_mx;
std::map<std::wstring, double> g_perRub; // сколько рублей за единицу валюты (RUB — 1)
std::wstring g_source, g_date;
double g_fetched = 0;                    // секунды с 1970

double nowSeconds() {
    FILETIME ft;
    GetSystemTimeAsFileTime(&ft);
    return (double)((((ULONGLONG)ft.dwHighDateTime << 32) | ft.dwLowDateTime) / 10000000ULL) - 11644473600.0;
}

std::wstring ratesPath() { return appDataDir() + L"\\spotlight-rates.txt"; }

std::wstring lower(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}

std::wstring trim(std::wstring s) {
    while (!s.empty() && (iswspace(s.back()) || s.back() == L'.' || s.back() == L'?')) s.pop_back();
    size_t i = 0;
    while (i < s.size() && iswspace(s[i])) ++i;
    s.erase(0, i);
    // Подряд пробелы — один
    std::wstring out;
    for (wchar_t c : s)
        if (!(c == L' ' && !out.empty() && out.back() == L' ')) out += c;
    return out;
}

bool inList(const wchar_t* names, const std::wstring& name) {
    const std::wstring n = names;
    size_t start = 0;
    while (start <= n.size()) {
        const size_t bar = n.find(L'|', start);
        if (n.compare(start, bar == std::wstring::npos ? std::wstring::npos : bar - start, name) == 0) return true;
        if (bar == std::wstring::npos) break;
        start = bar + 1;
    }
    return false;
}

const Unit* findUnit(const std::wstring& name) {
    if (name.empty()) return nullptr;
    for (const Unit& u : kUnits)
        if (inList(u.names, name)) return &u;
    return nullptr;
}

const Unit* unitBySymbol(const wchar_t* symbol) {
    for (const Unit& u : kUnits)
        if (!wcscmp(u.symbol, symbol)) return &u;
    return nullptr;
}

// Код валюты по имени («евро», «$», «usd»); любой трёхбуквенный код из курсов — тоже
std::wstring findCurrency(const std::wstring& name) {
    if (name.empty()) return {};
    for (const Currency& c : kCurrencies)
        if (inList(c.names, name)) return c.code;
    if (name.size() == 3) {
        std::wstring up = name;
        CharUpperBuffW(up.data(), 3);
        std::lock_guard lk(g_mx);
        if (g_perRub.count(up)) return up;
    }
    return {};
}

std::wstring signOf(const std::wstring& code) {
    for (const Currency& c : kCurrencies)
        if (code == c.code) return c.sign;
    return code;
}

// Во что переводить, если вторую валюту не набрали: валюта региона Windows. [M] У пользователя Windows и регион —
// английские (валюта региона — доллар), а пишет он по-русски: есть русская раскладка — рубль
std::wstring regionCurrency() {
    wchar_t buf[16] = {};
    std::wstring region = GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SINTLSYMBOL, buf, (int)std::size(buf)) && buf[0] ? buf : L"USD";
    if (region == L"USD" || region == L"EUR") {
        HKL layouts[32];
        const int n = GetKeyboardLayoutList((int)std::size(layouts), layouts);
        for (int i = 0; i < n; ++i)
            if (LOWORD((UINT_PTR)layouts[i]) == MAKELANGID(LANG_RUSSIAN, SUBLANG_RUSSIAN_RUSSIA)) return L"RUB";
    }
    return region;
}

// Число по-человечески: десятичных — по величине, тысячи — узким пробелом, запятая в русском интерфейсе
std::wstring format(double v, int decimals) {
    wchar_t buf[64];
    swprintf_s(buf, L"%.*f", decimals, v);
    std::wstring s = buf;
    if (s.find(L'.') != std::wstring::npos) {
        while (!s.empty() && s.back() == L'0') s.pop_back();
        if (!s.empty() && s.back() == L'.') s.pop_back();
    }
    const size_t dot = s.find(L'.');
    std::wstring intPart = s.substr(0, dot), frac = dot == std::wstring::npos ? L"" : s.substr(dot + 1);
    const bool neg = !intPart.empty() && intPart[0] == L'-';
    if (neg) intPart.erase(0, 1);
    if (intPart.size() > 4)
        for (int i = (int)intPart.size() - 3; i > 0; i -= 3) intPart.insert((size_t)i, 1, L' ');
    std::wstring out = (neg ? L"-" : L"") + intPart;
    if (!frac.empty()) out += (lang::en() ? L"." : L",") + frac;
    return out;
}

int decimalsFor(double v) {
    const double a = std::fabs(v);
    return a >= 1000 ? 1 : a >= 100 ? 2 : a >= 1 ? 3 : a >= 0.01 ? 4 : 6;
}

std::wstring plain(double v, int decimals) {
    wchar_t buf[64];
    swprintf_s(buf, L"%.*f", decimals, v);
    std::wstring s = buf;
    if (s.find(L'.') != std::wstring::npos) {
        while (!s.empty() && s.back() == L'0') s.pop_back();
        if (!s.empty() && s.back() == L'.') s.pop_back();
    }
    if (!lang::en())
        for (auto& c : s)
            if (c == L'.') c = L',';
    return s;
}

// Идущий запрос курсов: cancelFetch() закрывает его из другого потока, и ожидание ответа обрывается (как в
// platform/AppStoreIcons). Без этого выход оболочки ждал сеть — до 26 с на адрес при «висящем» соединении
std::mutex g_reqMx;
HINTERNET g_req = nullptr;

bool httpGet(const std::wstring& url, std::string& body, const std::atomic<bool>& cancel) {
    wchar_t host[256] = {}, path[2048] = {};
    URL_COMPONENTS uc{sizeof(uc)};
    uc.lpszHostName = host;
    uc.dwHostNameLength = (DWORD)std::size(host);
    uc.lpszUrlPath = path;
    uc.dwUrlPathLength = (DWORD)std::size(path);
    if (!WinHttpCrackUrl(url.c_str(), 0, 0, &uc)) return false;
    HINTERNET session = WinHttpOpen(L"TahoeShell", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return false;
    WinHttpSetTimeouts(session, 5000, 5000, 8000, 8000);
    HINTERNET conn = WinHttpConnect(session, host, uc.nPort, 0);
    HINTERNET req = conn ? WinHttpOpenRequest(conn, L"GET", path, nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES,
                                              uc.nScheme == INTERNET_SCHEME_HTTPS ? WINHTTP_FLAG_SECURE : 0)
                         : nullptr;
    if (req) {
        std::lock_guard l(g_reqMx);
        if (cancel) {
            WinHttpCloseHandle(req);
            req = nullptr;
        }
        g_req = req;
    }
    bool ok = req && WinHttpSendRequest(req, WINHTTP_NO_ADDITIONAL_HEADERS, 0, WINHTTP_NO_REQUEST_DATA, 0, 0, 0) && WinHttpReceiveResponse(req, nullptr);
    if (ok) {
        DWORD status = 0, len = sizeof(status);
        ok = WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &len,
                                 WINHTTP_NO_HEADER_INDEX) &&
             status == 200;
    }
    while (ok) {
        DWORD avail = 0;
        if (!WinHttpQueryDataAvailable(req, &avail)) ok = false;
        if (!ok || !avail || body.size() > (2u << 20)) break;
        const size_t at = body.size();
        body.resize(at + avail);
        DWORD got = 0;
        if (!WinHttpReadData(req, body.data() + at, avail, &got)) ok = false;
        body.resize(at + got);
    }
    {
        std::lock_guard l(g_reqMx);
        if (req && g_req == req) WinHttpCloseHandle(req); // иначе его уже закрыл cancelFetch()
        g_req = nullptr;
    }
    if (conn) WinHttpCloseHandle(conn);
    WinHttpCloseHandle(session);
    return ok && !body.empty();
}

// <Valute> из XML ЦБ: код, номинал, курс в рублях (запятая — десятичная)
bool parseCbr(const std::string& xml, std::map<std::wstring, double>& out, std::wstring& date) {
    auto tag = [](const std::string& s, size_t from, const char* name, size_t& end) -> std::string {
        const std::string open = std::string("<") + name + ">", close = std::string("</") + name + ">";
        const size_t a = s.find(open, from);
        if (a == std::string::npos) return {};
        const size_t b = s.find(close, a);
        if (b == std::string::npos) return {};
        end = b;
        return s.substr(a + open.size(), b - a - open.size());
    };
    if (const size_t d = xml.find("Date=\""); d != std::string::npos) date = widen(xml.substr(d + 6, 10));
    for (size_t at = xml.find("<Valute"); at != std::string::npos; at = xml.find("<Valute", at + 7)) {
        const size_t stop = xml.find("</Valute>", at);
        if (stop == std::string::npos) break;
        const std::string v = xml.substr(at, stop - at);
        size_t e = 0;
        const std::string code = tag(v, 0, "CharCode", e), nominal = tag(v, 0, "Nominal", e);
        std::string value = tag(v, 0, "Value", e);
        for (auto& c : value)
            if (c == ',') c = '.';
        const double n = atof(nominal.c_str()), r = atof(value.c_str());
        if (code.size() == 3 && n > 0 && r > 0) out[widen(code)] = r / n;
    }
    out[L"RUB"] = 1;
    return out.size() > 10;
}

// Запасной источник: доллар ко всем (open.er-api.com) — пересчёт в «рублей за единицу»
bool parseErApi(const std::string& body, std::map<std::wstring, double>& out, std::wstring& date) {
    const Json j = Json::parse(body);
    const Json& rates = j["rates"];
    const double rub = rates["RUB"].num(0);
    if (rub <= 0 || !rates.isObject()) return false;
    for (const auto& [code, v] : rates.fields())
        if (v.num(0) > 0) out[widen(code)] = rub / v.num(0);
    const std::string when = j["time_last_update_utc"].str(); // «Wed, 29 Oct 2026 00:02:31 +0000»
    date = widen(when.size() > 16 ? when.substr(5, 11) : when);
    return out.size() > 10;
}

void saveRates() {
    std::wstringstream ss;
    ss.imbue(std::locale::classic());
    ss.precision(10);
    ss << (long long)g_fetched << L"\n" << g_source << L"|" << g_date << L"\n";
    for (const auto& [code, v] : g_perRub) ss << code << L" " << v << L"\n";
    std::ofstream f(ratesPath(), std::ios::binary);
    f << narrow(ss.str());
}

} // namespace

void loadCachedRates() {
    std::ifstream f(ratesPath(), std::ios::binary);
    if (!f) return;
    std::stringstream ss;
    ss << f.rdbuf();
    std::wistringstream in(widen(ss.str()));
    in.imbue(std::locale::classic());
    long long t = 0;
    std::wstring head;
    in >> t;
    std::getline(in, head);
    std::getline(in, head);
    std::map<std::wstring, double> rates;
    std::wstring code;
    double v = 0;
    while (in >> code >> v)
        if (v > 0) rates[code] = v;
    if (rates.size() < 5) return;
    std::lock_guard lk(g_mx);
    g_perRub = std::move(rates);
    g_fetched = (double)t;
    const size_t bar = head.find(L'|');
    g_source = head.substr(0, bar);
    g_date = bar == std::wstring::npos ? L"" : head.substr(bar + 1);
}

bool ratesStale() {
    std::lock_guard lk(g_mx);
    return g_perRub.empty() || nowSeconds() - g_fetched > 12 * 3600;
}

bool fetchRates(const std::atomic<bool>& cancel) {
    std::map<std::wstring, double> rates;
    std::wstring date, source;
    std::string body;
    if (httpGet(L"https://www.cbr.ru/scripts/XML_daily.asp", body, cancel) && parseCbr(body, rates, date)) {
        source = L"cbr";
    } else {
        if (cancel) return false;
        body.clear();
        rates.clear();
        if (httpGet(L"https://open.er-api.com/v6/latest/USD", body, cancel) && parseErApi(body, rates, date)) source = L"er-api";
    }
    if (source.empty()) {
        TLOG("search: currency rates not loaded");
        return false;
    }
    std::lock_guard lk(g_mx);
    g_perRub = std::move(rates);
    g_source = source;
    g_date = date;
    g_fetched = nowSeconds();
    saveRates();
    TLOG("search: %zu currency rates (%s, %s)", g_perRub.size(), narrow(source).c_str(), narrow(date).c_str());
    return true;
}

void cancelFetch() {
    std::lock_guard l(g_reqMx);
    if (g_req) WinHttpCloseHandle(g_req);
    g_req = nullptr;
}

bool parseNumber(const std::wstring& s, double& out) {
    if (std::none_of(s.begin(), s.end(), [](wchar_t c) { return iswdigit(c) != 0; })) return false;
    const size_t dot = s.find(L'.');
    if (dot != std::wstring::npos && s.find(L'.', dot + 1) != std::wstring::npos) return false; // «1.2.3»
    // Целая часть разбита запятыми на разряды: первая группа — 1–3 цифры (не с нуля: «0,500» — половина), остальные — по три
    auto grouped = [](const std::wstring& w) {
        size_t start = 0;
        for (bool first = true;; first = false) {
            const size_t end = std::min(w.find(L',', start), w.size());
            const size_t len = end - start;
            if (first ? (len < 1 || len > 3 || w[start] == L'0') : len != 3) return false;
            for (size_t k = start; k < end; ++k)
                if (!iswdigit(w[k])) return false;
            if (end == w.size()) return true;
            start = end + 1;
        }
    };
    const auto commas = std::count(s.begin(), s.end(), L',');
    bool thousands = false;
    if (commas > 0) {
        if (dot != std::wstring::npos && s.find(L',', dot) != std::wstring::npos) return false; // запятая после точки: «1.500,25»
        const std::wstring whole = s.substr(0, dot);
        if (commas > 1 || dot != std::wstring::npos) {
            if (!grouped(whole)) return false; // «1,5,3», «1,5.3» — не угадываем
            thousands = true;
        } else {
            // Одна запятая: в английском интерфейсе «1,500» — тысяча пятьсот, иначе — десятичная, как пишут по-русски
            thousands = lang::en() && grouped(whole);
        }
    }
    std::wstring digits;
    for (wchar_t c : s) {
        if (c != L',') digits += c;
        else if (!thousands) digits += L'.';
    }
    out = _wtof(digits.c_str());
    return true;
}

bool run(const std::wstring& queryIn, Result& out) {
    std::wstring q = trim(lower(queryIn));
    if (q.empty()) return false;
    // «$50», «€ 20» — знак валюты перед числом
    static const std::wstring prefixSigns = L"$€£¥₽₸₴₺₹₩";
    if (prefixSigns.find(q[0]) != std::wstring::npos) {
        const std::wstring sign(1, q[0]);
        size_t i = 1;
        while (i < q.size() && q[i] == L' ') ++i;
        if (i < q.size() && iswdigit(q[i])) {
            size_t j = i;
            while (j < q.size() && (iswdigit(q[j]) || q[j] == L'.' || q[j] == L',')) ++j;
            q = q.substr(i, j - i) + L" " + sign + q.substr(j);
        }
    }
    // Число
    size_t i = 0;
    if (i < q.size() && (q[i] == L'-' || q[i] == L'+')) ++i;
    const size_t numStart = i;
    while (i < q.size() && (iswdigit(q[i]) || q[i] == L'.' || q[i] == L',')) ++i;
    if (i == numStart || !iswdigit(q[numStart == 0 ? 0 : numStart])) return false;
    double value = 0;
    if (!parseNumber(q.substr(numStart, i - numStart), value)) return false;
    if (q[0] == L'-') value = -value;
    const std::wstring rest = trim(q.substr(i));
    if (rest.empty()) return false;

    // Единица целиком; не она — делим на «что» и «во что» по первому подходящему разделителю
    std::wstring fromName = rest, toName;
    auto isThing = [](const std::wstring& n) { return findUnit(n) || !findCurrency(n).empty(); };
    if (!isThing(fromName)) {
        bool split = false;
        for (const wchar_t* sep : {L" in ", L" to ", L" into ", L" в ", L" во ", L"->", L"→", L"=", L" > "}) {
            for (size_t at = rest.find(sep); at != std::wstring::npos && !split; at = rest.find(sep, at + 1)) {
                const std::wstring a = trim(rest.substr(0, at)), b = trim(rest.substr(at + wcslen(sep)));
                if (isThing(a) && isThing(b)) fromName = a, toName = b, split = true;
            }
            if (split) break;
        }
        if (!split) return false;
    }

    // Валюта
    const std::wstring fromCur = findCurrency(fromName);
    if (!fromCur.empty() && !findUnit(fromName)) {
        std::wstring toCur = toName.empty() ? std::wstring() : findCurrency(toName);
        if (!toName.empty() && toCur.empty()) return false;
        if (toCur.empty()) {
            toCur = regionCurrency();
            if (toCur == fromCur) toCur = fromCur == L"USD" ? L"EUR" : L"USD";
        }
        std::lock_guard lk(g_mx);
        const auto a = g_perRub.find(fromCur), b = g_perRub.find(toCur);
        if (a == g_perRub.end() || b == g_perRub.end()) return false;
        const double v = value * a->second / b->second;
        out.currency = true;
        out.result = format(v, 2) + L" " + signOf(toCur);
        out.copy = plain(v, 2);
        out.note = (g_source == L"cbr" ? lang::tr(L"ЦБ РФ") : std::wstring(L"open.er-api.com")) + (g_date.empty() ? L"" : L", " + g_date);
        return true;
    }

    // Единицы
    const Unit* from = findUnit(fromName);
    if (!from) return false;
    const Unit* to = toName.empty() ? unitBySymbol(from->pair) : findUnit(toName);
    if (!to || to->dimension != from->dimension || to == from) return false;
    const double base = value * from->factor + from->offset;
    const double v = (base - to->offset) / to->factor;
    out.result = format(v, decimalsFor(v)) + L" " + to->symbol;
    out.copy = plain(v, decimalsFor(v));
    return true;
}

} // namespace tahoe::convert
