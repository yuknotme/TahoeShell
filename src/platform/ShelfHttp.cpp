#include <winsock2.h>
#include <ws2tcpip.h>
#include "platform/ShelfImage.h"

#include <winhttp.h>
#include <wincrypt.h>

#pragma comment(lib, "winhttp.lib")
#pragma comment(lib, "ws2_32.lib")
#pragma comment(lib, "crypt32.lib")

namespace tahoe::shelfimage {
namespace {
struct Http {
    HINTERNET h = nullptr;
    ~Http() { if (h) WinHttpCloseHandle(h); }
};

bool split(const std::wstring& url, std::wstring& host, std::wstring& path) {
    if (url.size() > 8192 || _wcsnicmp(url.c_str(), L"https://", 8) != 0) return false;
    for (wchar_t c : url)
        if (c <= 32 || c == L'\\' || c == 0x7f) return false;
    const size_t end = url.find_first_of(L"/?#", 8);
    host = toLower(url.substr(8, end - 8));
    if (host.ends_with(L":443")) host.resize(host.size() - 4);
    if (host.empty() || host.size() > 253 || host.front() == L'.' || host.back() == L'.' || host.find(L"..") != host.npos ||
        host.find(L'.') == host.npos || host.ends_with(L".local") || host.ends_with(L".localhost") || host.ends_with(L".internal") ||
        host.ends_with(L".lan") || host.ends_with(L".home.arpa")) return false;
    for (wchar_t c : host)
        if (!((c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9') || c == L'.' || c == L'-')) return false;
    if (host.back() < L'a' || host.back() > L'z') return false;
    path = end == url.npos ? L"/" : url.substr(end, url.find(L'#', end) - end);
    if (path.empty() || path.front() != L'/') path.insert(0, L"/");
    return true;
}

// Используем проверенный публичный адрес для соединения, а исходное имя — для сертификата и Host.
// Даже при смене DNS между проверкой и GET запрос не уйдёт в локальную сеть.
std::wstring resolveHost(const std::wstring& host) {
    ADDRINFOW hints{};
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_protocol = IPPROTO_TCP;
    ADDRINFOW* addresses = nullptr;
    if (GetAddrInfoW(host.c_str(), nullptr, &hints, &addresses) != 0) return {};
    std::wstring address;
    for (auto p = addresses; p; p = p->ai_next) {
        wchar_t buf[INET6_ADDRSTRLEN]{};
        if (p->ai_family == AF_INET) {
            const auto& ip = ((const sockaddr_in*)p->ai_addr)->sin_addr;
            const auto& a = ip.S_un.S_un_b;
            if (a.s_b1 == 0 || a.s_b1 == 10 || a.s_b1 == 127 || a.s_b1 >= 224 ||
                (a.s_b1 == 169 && a.s_b2 == 254) || (a.s_b1 == 172 && a.s_b2 >= 16 && a.s_b2 <= 31) ||
                (a.s_b1 == 192 && (a.s_b2 == 168 || a.s_b2 == 0)) || (a.s_b1 == 100 && a.s_b2 >= 64 && a.s_b2 <= 127) ||
                (a.s_b1 == 198 && (a.s_b2 == 18 || a.s_b2 == 19))) continue;
            if (InetNtopW(AF_INET, &ip, buf, (DWORD)std::size(buf))) { address = buf; break; }
        } else if (p->ai_family == AF_INET6 && address.empty()) {
            const auto& ip = ((const sockaddr_in6*)p->ai_addr)->sin6_addr;
            if ((ip.u.Byte[0] & 0xe0) != 0x20 || (ip.u.Byte[0] == 0x20 && ip.u.Byte[1] == 2)) continue;
            if (InetNtopW(AF_INET6, &ip, buf, (DWORD)std::size(buf))) address = buf;
        }
    }
    FreeAddrInfoW(addresses);
    return address;
}

Error fetch(const std::wstring& first, std::vector<uint8_t>& bytes, const std::atomic<bool>& cancel) {
    Http session{WinHttpOpen(L"TahoeShell", WINHTTP_ACCESS_TYPE_NO_PROXY, WINHTTP_NO_PROXY_NAME, WINHTTP_NO_PROXY_BYPASS, 0)};
    if (!session.h || !WinHttpSetTimeouts(session.h, 4000, 5000, 5000, 8000)) return Error::Network;
    const ULONGLONG until = GetTickCount64() + 25000;
    std::wstring url = first;
    for (int hop = 0; hop <= 3 && !cancel && GetTickCount64() < until; ++hop) {
        std::wstring host, path;
        if (!split(url, host, path)) return Error::Unsupported;
        std::wstring address = resolveHost(host);
        if (cancel || address.empty() || GetTickCount64() >= until) return Error::Network;
        Http conn{WinHttpConnect(session.h, host.c_str(), INTERNET_DEFAULT_HTTPS_PORT, 0)};
        if (!conn.h) return Error::Network;
        const wchar_t* types[] = {L"image/png", L"image/jpeg", L"image/webp", L"image/gif", L"image/*", nullptr};
        Http req{WinHttpOpenRequest(conn.h, L"GET", path.c_str(), nullptr, WINHTTP_NO_REFERER, types, WINHTTP_FLAG_SECURE)};
        DWORD disable = WINHTTP_DISABLE_AUTHENTICATION | WINHTTP_DISABLE_COOKIES | WINHTTP_DISABLE_REDIRECTS;
        if (!req.h || !WinHttpSetOption(req.h, WINHTTP_OPTION_DISABLE_FEATURE, &disable, sizeof(disable)) ||
            !WinHttpSetOption(req.h, WINHTTP_OPTION_RESOLUTION_HOSTNAME, address.data(), (DWORD)(address.size() * sizeof(wchar_t))) ||
            !WinHttpSendRequest(req.h, nullptr, 0, nullptr, 0, 0, 0) || !WinHttpReceiveResponse(req.h, nullptr)) return Error::Network;
        DWORD status = 0, n = sizeof(status);
        if (!WinHttpQueryHeaders(req.h, WINHTTP_QUERY_STATUS_CODE | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &status, &n, nullptr)) return Error::Network;
        if (status == 301 || status == 302 || status == 303 || status == 307 || status == 308) {
            wchar_t redirect[8193]{};
            n = sizeof(redirect);
            if (!WinHttpQueryHeaders(req.h, WINHTTP_QUERY_LOCATION, nullptr, redirect, &n, nullptr)) return Error::Network;
            url = redirect;
            if (url.starts_with(L"//")) url.insert(0, L"https:");
            else if (url.starts_with(L"/")) url.insert(0, L"https://" + host);
            continue;
        }
        if (status != 200) return Error::Network;
        DWORD length = 0;
        n = sizeof(length);
        if (WinHttpQueryHeaders(req.h, WINHTTP_QUERY_CONTENT_LENGTH | WINHTTP_QUERY_FLAG_NUMBER, nullptr, &length, &n, nullptr) &&
            length > kMaxBytes) return Error::TooLarge;
        uint8_t buf[32768];
        while (!cancel && GetTickCount64() < until) {
            DWORD count = 0;
            if (!WinHttpReadData(req.h, buf, sizeof(buf), &count)) return Error::Network;
            if (!count) return !bytes.empty() && (!length || length == bytes.size()) ? Error::None : Error::Network;
            if (bytes.size() + count > kMaxBytes) return Error::TooLarge;
            bytes.insert(bytes.end(), buf, buf + count);
        }
        break;
    }
    return Error::Network;
}
} // namespace

bool publicUrl(const std::wstring& url) {
    std::wstring host, path;
    return split(url, host, path);
}

Error fetchImage(const std::wstring& url, std::vector<uint8_t>& bytes, const std::atomic<bool>& cancel) {
    bytes.clear();
    if (_wcsnicmp(url.c_str(), L"data:image/", 11) == 0) {
        const auto comma = url.find(L',');
        if (comma == url.npos || comma > 128 || !toLower(url.substr(0, comma)).ends_with(L";base64")) return Error::Unsupported;
        const auto payload = url.c_str() + comma + 1;
        DWORD len = 0;
        if (!CryptStringToBinaryW(payload, 0, CRYPT_STRING_BASE64, nullptr, &len, nullptr, nullptr) || !len) return Error::Unsupported;
        if (len > kMaxBytes) return Error::TooLarge;
        bytes.resize(len);
        if (!CryptStringToBinaryW(payload, 0, CRYPT_STRING_BASE64, bytes.data(), &len, nullptr, nullptr)) return Error::Unsupported;
        bytes.resize(len);
        return Error::None;
    }
    WSADATA ws{};
    if (WSAStartup(MAKEWORD(2, 2), &ws)) return Error::Network;
    const auto error = fetch(url, bytes, cancel);
    WSACleanup();
    return error;
}
} // namespace tahoe::shelfimage
