#include "core/LocaleNames.h"
#include "core/Lang.h"

namespace tahoe::localeNames {

namespace {

// int32_t uloc_getDisplay…(const char* locale, const char* displayLocale, UChar* result, int32_t capacity, UErrorCode* status)
using DisplayFn = int32_t(__cdecl*)(const char*, const char*, wchar_t*, int32_t, int*);

DisplayFn fn(const char* name) {
    static HMODULE icu = LoadLibraryExW(L"icu.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
    return icu ? reinterpret_cast<DisplayFn>(GetProcAddress(icu, name)) : nullptr;
}

std::string icuTag(const std::wstring& tag) {
    std::string s;
    for (wchar_t c : tag) s.push_back(c == L'-' ? '_' : (char)c);
    return s;
}

std::wstring call(const char* name, const std::string& loc, const char* in) {
    if (!in) in = lang::en() ? "en" : "ru";
    DisplayFn f = fn(name);
    if (!f || loc.empty()) return {};
    wchar_t buf[256] = {};
    int status = 0;
    const int32_t n = f(loc.c_str(), in, buf, (int32_t)std::size(buf) - 1, &status);
    if (status > 0 || n <= 0) return {};
    std::wstring s(buf, std::min<int32_t>(n, (int32_t)std::size(buf) - 1));
    if (!s.empty()) CharUpperBuffW(&s[0], 1);
    return s;
}

} // namespace

std::wstring language(const std::wstring& tag, const char* in) { return call("uloc_getDisplayLanguage", icuTag(tag), in); }

std::wstring country(const std::wstring& region, const char* in) { return call("uloc_getDisplayCountry", "_" + icuTag(region), in); }

std::wstring display(const std::wstring& tag, const char* in) { return call("uloc_getDisplayName", icuTag(tag), in); }

std::wstring native(const std::wstring& tag) {
    const std::string t = icuTag(tag);
    return call("uloc_getDisplayLanguage", t, t.substr(0, t.find('_')).c_str());
}

} // namespace tahoe::localeNames
