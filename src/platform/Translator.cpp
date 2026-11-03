#include "platform/Translator.h"
#include "core/Json.h"
#include "core/Lang.h"
#include "core/Log.h"

#include <map>
#include <thread>
#include <winhttp.h>

#pragma comment(lib, "winhttp.lib")

namespace tahoe {

namespace {

std::string urlEncode(const std::string& s) {
    static const char hex[] = "0123456789ABCDEF";
    std::string out;
    for (unsigned char c : s) {
        if (isalnum(c) || c == '-' || c == '_' || c == '.' || c == '~') out += (char)c;
        else {
            out += '%';
            out += hex[c >> 4];
            out += hex[c & 15];
        }
    }
    return out;
}

// POST формы на https://host/path; ответ — тело (не 200 — код в status)
bool post(const wchar_t* host, const std::wstring& path, const std::string& body, std::string& reply, DWORD& status) {
    status = 0;
    HINTERNET session = WinHttpOpen(L"TahoeShell", WINHTTP_ACCESS_TYPE_AUTOMATIC_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0);
    if (!session) return false;
    WinHttpSetTimeouts(session, 5000, 5000, 10000, 15000);
    HINTERNET conn = WinHttpConnect(session, host, INTERNET_DEFAULT_HTTPS_PORT, 0);
    HINTERNET req = conn ? WinHttpOpenRequest(conn, L"POST", path.c_str(), nullptr, WINHTTP_NO_REFERER, WINHTTP_DEFAULT_ACCEPT_TYPES, WINHTTP_FLAG_SECURE)
                         : nullptr;
    static const wchar_t headers[] = L"Content-Type: application/x-www-form-urlencoded;charset=UTF-8\r\n";
    bool ok = req && WinHttpSendRequest(req, headers, (DWORD)-1L, (LPVOID)body.data(), (DWORD)body.size(), (DWORD)body.size(), 0) &&
              WinHttpReceiveResponse(req, nullptr);
    DWORD len = sizeof(status);
    if (ok) WinHttpQueryHeaders(req, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, WINHTTP_HEADER_NAME_BY_INDEX, &status, &len, WINHTTP_NO_HEADER_INDEX);
    while (ok) {
        DWORD avail = 0, got = 0;
        if (!WinHttpQueryDataAvailable(req, &avail) || avail == 0) break;
        const size_t at = reply.size();
        reply.resize(at + avail);
        if (!WinHttpReadData(req, reply.data() + at, avail, &got)) ok = false;
        reply.resize(at + got);
        if (reply.size() > (8u << 20)) ok = false;
    }
    if (req) WinHttpCloseHandle(req);
    if (conn) WinHttpCloseHandle(conn);
    WinHttpCloseHandle(session);
    return ok;
}

std::wstring statusError(DWORD status) {
    if (status == 429) return lang::tr(L"Переводчик временно ограничил запросы — попробуйте позже");
    return lang::trf(L"Переводчик ответил кодом {0}", {std::to_wstring(status)});
}

// Перевод строк списком (адрес словаря браузера Google): q — по строке, ответ — [[перевод, язык], …] в том же порядке.
// Не вышло — тот же перевод одним текстом через translate.googleapis.com (строки — через перевод строки)
bool translate(const std::vector<std::wstring>& lines, const std::string& to, std::vector<std::wstring>& out, std::string& from, std::wstring& error) {
    out.clear();
    std::string body;
    for (const std::wstring& l : lines) body += (body.empty() ? "q=" : "&q=") + urlEncode(narrow(l));
    std::string reply;
    DWORD status = 0;
    if (post(L"clients5.google.com", L"/translate_a/t?client=dict-chrome-ex&sl=auto&tl=" + widen(to), body, reply, status) && status == 200) {
        const Json j = Json::parse(reply);
        if (j.isArray() && j.size() == lines.size()) {
            std::map<std::string, int> votes;
            for (const Json& item : j.items()) {
                // Элемент — [перевод, язык] (язык определён сам) или просто строка
                if (item.isArray()) {
                    out.push_back(widen(item[0].str("")));
                    ++votes[item[1].str("")];
                } else {
                    out.push_back(widen(item.str("")));
                }
            }
            int best = 0;
            for (const auto& [l, n] : votes)
                if (!l.empty() && n > best) best = n, from = l;
            return true;
        }
    }
    // Запасной адрес: весь текст одним запросом
    std::wstring all;
    for (const std::wstring& l : lines) all += (all.empty() ? L"" : L"\n") + l;
    reply.clear();
    if (!post(L"translate.googleapis.com", L"/translate_a/single?client=gtx&sl=auto&dt=t&ie=UTF-8&oe=UTF-8&tl=" + widen(to), "q=" + urlEncode(narrow(all)),
              reply, status)) {
        error = lang::tr(L"Нет связи с переводчиком");
        return false;
    }
    if (status != 200) {
        error = statusError(status);
        return false;
    }
    const Json j = Json::parse(reply);
    if (!j.isArray() || !j[0].isArray()) {
        error = lang::tr(L"Переводчик вернул непонятный ответ");
        return false;
    }
    std::string text8;
    for (const Json& part : j[0].items())
        if (part.isArray()) text8 += part[0].str("");
    from = j[2].str("");
    const std::wstring text = widen(text8);
    size_t at = 0;
    while (true) {
        const size_t nl = text.find(L'\n', at);
        out.push_back(text.substr(at, nl == std::wstring::npos ? std::wstring::npos : nl - at));
        if (nl == std::wstring::npos) break;
        at = nl + 1;
    }
    out.resize(lines.size()); // переводчик склеил или разбил строки — лишние пустые, недостающие пустые
    return true;
}

} // namespace

std::wstring languageName(const std::wstring& code) {
    static const std::pair<const wchar_t*, const wchar_t*> names[] = {
        {L"ru", L"Русский"},   {L"en", L"Английский"}, {L"de", L"Немецкий"},  {L"fr", L"Французский"}, {L"es", L"Испанский"},
        {L"it", L"Итальянский"}, {L"pt", L"Португальский"}, {L"uk", L"Украинский"}, {L"pl", L"Польский"}, {L"tr", L"Турецкий"},
        {L"zh-CN", L"Китайский"}, {L"zh", L"Китайский"}, {L"ja", L"Японский"}, {L"ko", L"Корейский"}, {L"be", L"Белорусский"},
        {L"kk", L"Казахский"}};
    for (const auto& [c, n] : names)
        if (_wcsicmp(c, code.c_str()) == 0) return lang::tr(n);
    return code;
}

Translation translateLinesNow(const std::vector<std::wstring>& lines) {
    Translation res;
    Translation* t = &res;
    bool any = false;
    for (const std::wstring& l : lines) any = any || l.find_first_not_of(L" \t\r\n") != std::wstring::npos;
    std::string to = lang::en() ? "en" : "ru", from;
    std::vector<std::wstring> out;
    if (!any) {
        t->error = lang::tr(L"Переводить нечего");
    } else if (translate(lines, to, out, from, t->error)) {
        // Текст уже на языке интерфейса — переводим на английский (а английский интерфейс — на русский)
        if (from == to) {
            to = to == "ru" ? "en" : "ru";
            std::string again;
            if (!translate(lines, to, out, again, t->error)) out.clear();
        }
        if (!out.empty()) {
            t->lines = std::move(out);
            t->from = widen(from);
            t->to = widen(to);
            t->ok = true;
        }
    }
    TLOG("translate: %zu lines %s (%ls → %ls)", lines.size(), t->ok ? "ok" : "failed", t->from.c_str(), t->to.c_str());
    return res;
}

void translateLines(std::vector<std::wstring> lines, HWND notify, WPARAM tag) {
    std::thread([lines = std::move(lines), notify, tag] {
        SetThreadDescription(GetCurrentThread(), L"TahoeShell Translate");
        auto* t = new Translation(translateLinesNow(lines));
        if (!PostMessageW(notify, WM_APP_TRANSLATED, tag, (LPARAM)t)) delete t;
    }).detach();
}

} // namespace tahoe
