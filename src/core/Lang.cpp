#include "core/Lang.h"
#include "core/Json.h"

#include <windows.h>

#include <atomic>
#include <cmath>
#include <cstdio>
#include <fstream>
#include <mutex>
#include <sstream>
#include <unordered_map>

namespace tahoe::lang {

namespace {

// Поиск по string_view без лишней строки (C++20: прозрачные хэш и сравнение)
struct Hash {
    using is_transparent = void;
    size_t operator()(std::wstring_view s) const noexcept { return std::hash<std::wstring_view>{}(s); }
};
struct Eq {
    using is_transparent = void;
    bool operator()(std::wstring_view a, std::wstring_view b) const noexcept { return a == b; }
};

std::mutex g_mutex;
std::unordered_map<std::wstring, std::wstring, Hash, Eq> g_en;
std::set<std::wstring> g_missing;
std::atomic<int> g_lang{(int)Lang::Ru};
std::atomic<uint64_t> g_gen{1};
std::string g_setting = "auto", g_forced;
std::wstring g_loadedPath;
FILETIME g_loadedTime{};

std::wstring widenUtf8(const std::string& s) {
    if (s.empty()) return {};
    const int n = MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), nullptr, 0);
    std::wstring w(n, L'\0');
    MultiByteToWideChar(CP_UTF8, 0, s.data(), (int)s.size(), w.data(), n);
    return w;
}

bool hasCyrillic(std::wstring_view s) {
    for (wchar_t c : s)
        if (c >= 0x0400 && c <= 0x04FF) return true;
    return false;
}

Lang resolve(const std::string& s) {
    if (s == "ru") return Lang::Ru;
    if (s == "en") return Lang::En;
    return system();
}

void apply() {
    const Lang l = resolve(g_forced.empty() ? g_setting : g_forced);
    if ((int)l != g_lang.exchange((int)l)) ++g_gen;
}

// Таблица: { "русская строка": "английская", … } (комментарии // разрешены)
void loadTable(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA fa{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) return;
    if (path == g_loadedPath && CompareFileTime(&fa.ftLastWriteTime, &g_loadedTime) == 0) return; // не менялась
    std::ifstream f(path, std::ios::binary);
    if (!f) return;
    std::stringstream ss;
    ss << f.rdbuf();
    std::string text = ss.str();
    if (text.size() >= 3 && (unsigned char)text[0] == 0xEF) text.erase(0, 3); // BOM
    const Json j = Json::parse(text);
    if (!j.isObject()) return;
    std::unordered_map<std::wstring, std::wstring, Hash, Eq> table;
    table.reserve(j.fields().size());
    for (const auto& [k, v] : j.fields())
        if (v.isString() && !v.str().empty()) table[widenUtf8(k)] = widenUtf8(v.str());
    {
        std::lock_guard<std::mutex> l(g_mutex);
        g_en = std::move(table);
        g_missing.clear();
    }
    g_loadedPath = path;
    g_loadedTime = fa.ftLastWriteTime;
    ++g_gen;
}

} // namespace

void configure(const std::wstring& configDir, const std::string& setting) {
    loadTable(configDir + L"\\lang\\en.json");
    g_setting = setting.empty() ? "auto" : setting;
    apply();
}

void force(const std::string& lang) {
    g_forced = lang;
    apply();
}

Lang current() { return (Lang)g_lang.load(); }

Lang system() {
    // Язык интерфейса пользователя Windows (то, на чём написаны её меню и окна)
    return PRIMARYLANGID(GetUserDefaultUILanguage()) == LANG_RUSSIAN ? Lang::Ru : Lang::En;
}

uint64_t generation() { return g_gen.load(); }

// Под замком: перевод ru (нет — сама строка, а кириллица запоминается как непереведённая)
static std::wstring lookupLocked(std::wstring_view ru) {
    auto it = g_en.find(ru);
    if (it != g_en.end()) return it->second;
    if (hasCyrillic(ru) && g_missing.size() < 5000) g_missing.emplace(ru);
    return std::wstring(ru);
}

std::wstring tr(std::wstring_view ru) {
    if (!en() || ru.empty()) return std::wstring(ru);
    std::lock_guard<std::mutex> l(g_mutex);
    return lookupLocked(ru);
}

std::wstring english(std::wstring_view ru) {
    std::lock_guard<std::mutex> l(g_mutex);
    auto it = g_en.find(ru);
    return it != g_en.end() ? it->second : std::wstring();
}

std::wstring trc(std::wstring_view context, std::wstring_view ru) {
    if (!en() || ru.empty()) return std::wstring(ru);
    std::wstring key(context);
    key += L'|';
    key += ru;
    std::lock_guard<std::mutex> l(g_mutex);
    auto it = g_en.find(key);
    if (it != g_en.end()) return it->second;
    return lookupLocked(ru);
}

std::wstring trf(std::wstring_view ru, std::initializer_list<std::wstring_view> args) {
    std::wstring s = tr(ru);
    int i = 0;
    for (std::wstring_view a : args) {
        const std::wstring key = L"{" + std::to_wstring(i++) + L"}";
        for (size_t p = 0; (p = s.find(key, p)) != std::wstring::npos;) {
            s.replace(p, key.size(), a);
            p += a.size();
        }
    }
    return s;
}

std::wstring plural(long long n, std::wstring_view ru1, std::wstring_view ru2, std::wstring_view ru5, std::wstring_view en1,
                    std::wstring_view enMany) {
    std::wstring word;
    if (en()) word = std::wstring(n == 1 ? en1 : enMany);
    else {
        const long long a = std::llabs(n) % 100, b = a % 10;
        word = std::wstring(a >= 11 && a <= 14 ? ru5 : b == 1 ? ru1 : b >= 2 && b <= 4 ? ru2 : ru5);
    }
    return std::to_wstring(n) + L" " + word;
}

std::wstring number(double v, int decimals) {
    wchar_t buf[64];
    swprintf_s(buf, L"%.*f", decimals < 0 ? 2 : decimals, v);
    std::wstring s = buf;
    if (decimals < 0 && s.find(L'.') != std::wstring::npos) {
        while (!s.empty() && s.back() == L'0') s.pop_back();
        if (!s.empty() && s.back() == L'.') s.pop_back();
    }
    if (!en())
        for (wchar_t& c : s)
            if (c == L'.') c = L',';
    return s;
}

std::wstring percent(double v) {
    const std::wstring n = number(v, -1);
    return en() ? n + L"%" : n + L" %"; // по-русски — через пробел, как у Mac
}

std::wstring quoted(std::wstring_view s) {
    return en() ? L"“" + std::wstring(s) + L"”" : L"«" + std::wstring(s) + L"»";
}

const wchar_t* localeName() { return en() ? L"en-US" : L"ru-RU"; }

std::set<std::wstring> missing() {
    std::lock_guard<std::mutex> l(g_mutex);
    return g_missing;
}

void clearMissing() {
    std::lock_guard<std::mutex> l(g_mutex);
    g_missing.clear();
}

} // namespace tahoe::lang
