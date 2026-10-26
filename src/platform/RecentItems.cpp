#include "platform/RecentItems.h"
#include "platform/AppIdentity.h"

#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>

#include <algorithm>
#include <set>

namespace tahoe {

namespace {

uint64_t toU64(const FILETIME& ft) { return ((uint64_t)ft.dwHighDateTime << 32) | ft.dwLowDateTime; }

std::wstring rot13(std::wstring s) {
    for (wchar_t& c : s) {
        if (c >= L'a' && c <= L'z') c = L'a' + (c - L'a' + 13) % 26;
        else if (c >= L'A' && c <= L'Z') c = L'A' + (c - L'A' + 13) % 26;
    }
    return s;
}

bool endsWith(const std::wstring& s, const wchar_t* tail) {
    const size_t n = wcslen(tail);
    return s.size() >= n && _wcsicmp(s.c_str() + s.size() - n, tail) == 0;
}

bool isFile(const std::wstring& path) {
    const DWORD a = GetFileAttributesW(path.c_str());
    return a != INVALID_FILE_ATTRIBUTES && !(a & FILE_ATTRIBUTE_DIRECTORY);
}

// «{KNOWNFOLDERID}\остаток» (так UserAssist пишет пути в известных папках) → обычный путь
std::wstring expandKnownFolder(const std::wstring& s) {
    if (s.size() < 39 || s[0] != L'{' || s[37] != L'}') return s;
    GUID id{};
    if (FAILED(CLSIDFromString(s.substr(0, 38).c_str(), &id))) return s;
    PWSTR base = nullptr;
    if (FAILED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &base)) || !base) return s;
    std::wstring out = std::wstring(base) + s.substr(38);
    CoTaskMemFree(base);
    return out;
}

std::wstring fileName(const std::wstring& path, bool dropExtension) {
    const size_t slash = path.find_last_of(L"\\/");
    std::wstring f = slash == std::wstring::npos ? path : path.substr(slash + 1);
    if (dropExtension) {
        const size_t dot = f.find_last_of(L'.');
        if (dot != std::wstring::npos && dot > 0) f.resize(dot);
    }
    return f;
}

// Программы из журнала запусков: exe, ярлыки и AppUserModelID с временем последнего запуска — от новых к старым.
// Имена разбираются только для тех, что попадут в список (имя упакованной программы — медленный вызов оболочки)
std::vector<RecentItem> recentApps(size_t count, uint64_t clearedAt) {
    std::vector<std::pair<uint64_t, std::wstring>> raw;
    static const wchar_t* kGuids[] = {L"{CEBFF5CD-ACE2-4F4F-9178-9926F41749EA}", L"{F4E57C4B-2036-45F0-A9AB-443BCFE33D9F}"};
    for (const wchar_t* g : kGuids) {
        const std::wstring key = std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\UserAssist\\") + g + L"\\Count";
        HKEY k = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, key.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) continue;
        for (DWORD i = 0;; ++i) {
            wchar_t name[1024];
            DWORD nameLen = (DWORD)std::size(name);
            BYTE data[128];
            DWORD dataLen = sizeof(data), type = 0;
            const LONG r = RegEnumValueW(k, i, name, &nameLen, nullptr, &type, data, &dataLen);
            if (r == ERROR_NO_MORE_ITEMS) break;
            if (r != ERROR_SUCCESS || type != REG_BINARY || dataLen < 68) continue;
            FILETIME ft{};
            memcpy(&ft, data + 60, sizeof(ft)); // Windows 7+: время последнего запуска — с 60-го байта
            const uint64_t t = toU64(ft);
            if (t <= clearedAt) continue;
            std::wstring decoded = rot13(std::wstring(name, nameLen));
            if (decoded.rfind(L"UEME_", 0) == 0) continue;
            raw.push_back({t, std::move(decoded)});
        }
        RegCloseKey(k);
    }
    std::sort(raw.begin(), raw.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    wchar_t self[MAX_PATH * 2] = {};
    GetModuleFileNameW(nullptr, self, (DWORD)std::size(self));
    std::vector<RecentItem> out;
    std::set<std::wstring> names, keys;
    for (const auto& [t, decoded] : raw) {
        if (out.size() >= count) break;
        if (!keys.insert(toLower(decoded)).second) continue; // одна запись в обоих разделах журнала
        RecentItem it;
        it.time = t;
        const std::wstring path = expandKnownFolder(decoded);
        if (endsWith(path, L".exe")) {
            if (!isFile(path) || _wcsicmp(path.c_str(), self) == 0) continue;
            const std::wstring file = toLower(fileName(path, false));
            if (file == L"explorer.exe" || file == L"rundll32.exe" || file == L"dllhost.exe" || file == L"consent.exe") continue;
            it.launch = path;
            it.name = displayNameForExe(path);
        } else if (endsWith(path, L".lnk")) {
            if (!isFile(path)) continue;
            it.launch = path;
            it.name = fileName(path, true);
        } else if (path.find(L'\\') == std::wstring::npos && path.find(L':') == std::wstring::npos && !path.empty()) {
            // AppUserModelID (упакованные программы, Chrome, Edge…): есть ли такая программа — по её имени в оболочке
            if (_wcsicmp(path.c_str(), L"Microsoft.Windows.Explorer") == 0) continue;
            it.name = displayNameForAumid(path);
            if (it.name.empty()) continue;
            it.launch = L"aumid:" + path;
        } else {
            continue;
        }
        // Одна программа бывает в журнале трижды (exe, ярлык, AUMID) — по имени остаётся последний запуск
        if (it.name.empty() || !names.insert(toLower(it.name)).second) continue;
        out.push_back(std::move(it));
    }
    return out;
}

// Документы: ярлыки папки «Недавние» — от новых к старым, пока не наберётся count
std::vector<RecentItem> recentDocs(size_t count, uint64_t clearedAt) {
    std::vector<RecentItem> out;
    PWSTR dirP = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Recent, 0, nullptr, &dirP)) || !dirP) return out;
    const std::wstring dir = dirP;
    CoTaskMemFree(dirP);
    std::vector<std::pair<uint64_t, std::wstring>> links;
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileW((dir + L"\\*.lnk").c_str(), &fd);
    if (h == INVALID_HANDLE_VALUE) return out;
    do {
        if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) links.push_back({toU64(fd.ftLastWriteTime), dir + L"\\" + fd.cFileName});
    } while (FindNextFileW(h, &fd));
    FindClose(h);
    std::sort(links.begin(), links.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> file;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || FAILED(link.As(&file))) return out;
    std::set<std::wstring> seen;
    for (const auto& [t, lnk] : links) {
        if (out.size() >= count || t <= clearedAt) break;
        if (FAILED(file->Load(lnk.c_str(), STGM_READ))) continue;
        wchar_t target[MAX_PATH * 2] = {};
        if (FAILED(link->GetPath(target, (int)std::size(target), nullptr, 0)) || !target[0]) continue;
        const std::wstring path = target;
        if (!isFile(path) || !seen.insert(toLower(path)).second) continue;
        // Имя — как его показывает Проводник (расширение скрыто, если так настроено), как Finder у Mac
        SHFILEINFOW sfi{};
        const bool shown = SHGetFileInfoW(path.c_str(), 0, &sfi, sizeof(sfi), SHGFI_DISPLAYNAME) && sfi.szDisplayName[0];
        out.push_back(RecentItem{shown ? std::wstring(sfi.szDisplayName) : fileName(path, false), path, t});
    }
    return out;
}

} // namespace

uint64_t fileTimeNow() {
    FILETIME ft{};
    GetSystemTimeAsFileTime(&ft);
    return toU64(ft);
}

RecentLists readRecentItems(size_t count, uint64_t clearedAt) { return readRecentItems(count, count, clearedAt); }

RecentLists readRecentItems(size_t apps, size_t docs, uint64_t clearedAt) {
    RecentLists r;
    if (apps) r.apps = recentApps(apps, clearedAt);
    if (docs) r.docs = recentDocs(docs, clearedAt);
    return r;
}

std::wstring defaultAppName(const std::wstring& path) {
    const size_t dot = path.find_last_of(L'.');
    const size_t slash = path.find_last_of(L"\\/");
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) return {};
    wchar_t name[256] = {};
    DWORD len = (DWORD)std::size(name);
    if (FAILED(AssocQueryStringW(ASSOCF_INIT_IGNOREUNKNOWN | ASSOCF_NOTRUNCATE, ASSOCSTR_FRIENDLYAPPNAME, path.substr(dot).c_str(), nullptr,
                                 name, &len)))
        return {};
    return name;
}

std::wstring defaultAppIcon(const std::wstring& path) {
    const size_t dot = path.find_last_of(L'.');
    const size_t slash = path.find_last_of(L"\\/");
    if (dot == std::wstring::npos || (slash != std::wstring::npos && dot < slash)) return {};
    const std::wstring ext = path.substr(dot);
    wchar_t buf[MAX_PATH * 2] = {};
    DWORD len = (DWORD)std::size(buf);
    // Программа Store (Фотографии, Кино и ТВ) — по её AUMID; обычная — по exe
    if (SUCCEEDED(AssocQueryStringW(ASSOCF_INIT_IGNOREUNKNOWN | ASSOCF_NOTRUNCATE, ASSOCSTR_APPID, ext.c_str(), nullptr, buf, &len)) && buf[0] &&
        wcschr(buf, L'!'))
        return std::wstring(L"aumid:") + buf;
    len = (DWORD)std::size(buf);
    buf[0] = 0;
    if (SUCCEEDED(AssocQueryStringW(ASSOCF_INIT_IGNOREUNKNOWN | ASSOCF_NOTRUNCATE, ASSOCSTR_EXECUTABLE, ext.c_str(), nullptr, buf, &len)) && buf[0])
        return buf;
    return {};
}

} // namespace tahoe
