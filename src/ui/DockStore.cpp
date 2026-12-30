#include "ui/DockStore.h"
#include "platform/SteamClient.h"
#include "core/Config.h"
#include "core/Json.h"
#include "core/Log.h"
#include "core/Paths.h"

#include <map>

namespace tahoe {

namespace {

std::wstring decodeText(const std::string& bytes) {
    if (bytes.size() >= 2 && (unsigned char)bytes[0] == 0xFF && (unsigned char)bytes[1] == 0xFE) {
        std::wstring w((bytes.size() - 2) / 2, L'\0');
        memcpy(w.data(), bytes.data() + 2, w.size() * 2);
        return w;
    }
    size_t skip = bytes.size() >= 3 && (unsigned char)bytes[0] == 0xEF ? 3 : 0;
    return widen(std::string_view(bytes).substr(skip));
}

std::wstring trim(std::wstring s) {
    while (!s.empty() && iswspace(s.back())) s.pop_back();
    size_t i = 0;
    while (i < s.size() && iswspace(s[i])) ++i;
    return s.substr(i);
}

using IniSection = std::map<std::wstring, std::wstring>;

std::vector<std::pair<std::wstring, IniSection>> parseIni(const std::wstring& text) {
    std::vector<std::pair<std::wstring, IniSection>> out;
    size_t pos = 0;
    while (pos < text.size()) {
        size_t eol = text.find(L'\n', pos);
        std::wstring line = trim(text.substr(pos, eol == std::wstring::npos ? std::wstring::npos : eol - pos));
        pos = eol == std::wstring::npos ? text.size() : eol + 1;
        if (line.empty() || line[0] == L';') continue;
        if (line.front() == L'[' && line.back() == L']') {
            out.emplace_back(line.substr(1, line.size() - 2), IniSection{});
        } else if (!out.empty()) {
            size_t eq = line.find(L'=');
            if (eq != std::wstring::npos) out.back().second[toLower(trim(line.substr(0, eq)))] = trim(line.substr(eq + 1));
        }
    }
    return out;
}

std::wstring get(const IniSection& s, const wchar_t* key) {
    auto it = s.find(key);
    return it == s.end() ? std::wstring{} : it->second;
}

std::wstring uninstallLocation(const wchar_t* displayName) {
    const HKEY roots[] = {HKEY_LOCAL_MACHINE, HKEY_CURRENT_USER};
    const REGSAM views[] = {KEY_WOW64_64KEY, KEY_WOW64_32KEY};
    for (HKEY root : roots) {
        for (REGSAM view : views) {
            HKEY key;
            if (RegOpenKeyExW(root, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall", 0, KEY_READ | view, &key) != ERROR_SUCCESS)
                continue;
            wchar_t sub[256];
            for (DWORD i = 0;; ++i) {
                DWORD len = (DWORD)std::size(sub);
                if (RegEnumKeyExW(key, i, sub, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
                wchar_t name[256] = {}, loc[MAX_PATH] = {};
                DWORD nameSize = sizeof(name), locSize = sizeof(loc);
                if (RegGetValueW(key, sub, L"DisplayName", RRF_RT_REG_SZ, nullptr, name, &nameSize) == ERROR_SUCCESS &&
                    _wcsicmp(name, displayName) == 0 &&
                    RegGetValueW(key, sub, L"InstallLocation", RRF_RT_REG_SZ, nullptr, loc, &locSize) == ERROR_SUCCESS) {
                    RegCloseKey(key);
                    return loc;
                }
            }
            RegCloseKey(key);
        }
    }
    return {};
}

} // namespace

std::wstring DockStore::path() { return appDataDir() + L"\\dock.json"; }

std::wstring DockStore::findMyDockFinder() {
    std::wstring loc = uninstallLocation(L"MyDockFinder");
    while (!loc.empty() && (loc.back() == L'\\' || loc.back() == L'/')) loc.pop_back();
    return loc;
}

std::vector<PinnedEntry> DockStore::importMyDockFinder() {
    std::vector<PinnedEntry> out;
    std::wstring dir = findMyDockFinder();
    if (dir.empty()) return out;
    bool ok = false;
    std::string bytes = readFileUtf8(dir + L"\\ico.ini", &ok);
    if (!ok) return out;
    for (auto& [section, s] : parseIni(decodeText(bytes))) {
        if (section.rfind(L"ico", 0) != 0) continue;
        std::wstring app = toLower(get(s, L"appname"));
        if (get(s, L"delimiter") == L"1") {
            // В macOS один разделитель — между приложениями и Корзиной; добавим его сами
            continue;
        }
        if (app.rfind(L"trash", 0) == 0) continue;
        if (app == L"systemtime" || app.empty()) continue; // «Календарь с датой» — позже
        PinnedEntry e;
        e.name = get(s, L"tag");
        std::wstring file = get(s, L"filepath");
        e.launch = get(s, L"uwp") == L"1" ? L"aumid:" + file : file;
        e.args = get(s, L"runline");
        e.exe = toLower(get(s, L"realpath"));
        if (e.exe.find(L"://") != std::wstring::npos) e.exe.clear(); // steam://… — не путь
        e.aumid = toLower(get(s, L"virtualpath"));
        e.icon = get(s, L"icopath");
        if (!e.icon.empty() && !fileExists(e.icon)) e.icon.clear();
        out.push_back(std::move(e));
    }
    TLOG("dockstore: imported %zu items from MyDockFinder", out.size());
    return out;
}

std::vector<PinnedEntry> DockStore::defaults() {
    PinnedEntry explorer;
    wchar_t win[MAX_PATH];
    GetWindowsDirectoryW(win, MAX_PATH);
    explorer.name = L"Finder";
    explorer.launch = std::wstring(win) + L"\\explorer.exe";
    explorer.exe = toLower(explorer.launch);
    explorer.aumid = L"microsoft.windows.explorer";
    return {explorer};
}

std::vector<PinnedEntry> DockStore::load() {
    std::vector<PinnedEntry> out;
    bool ok = false;
    std::string text = readFileUtf8(path(), &ok);
    if (ok) {
        Json root = Json::parse(text);
        for (auto& j : root["items"].items()) {
            PinnedEntry e;
            std::string kind = j["kind"].str("app");
            e.divider = kind == "divider";
            e.kind = kind == "separator" || e.divider ? PinnedEntry::Kind::Separator
                   : kind == "trash" ? PinnedEntry::Kind::Trash
                   : kind == "stack" ? PinnedEntry::Kind::Stack
                   : PinnedEntry::Kind::App;
            e.name = widen(j["name"].str(""));
            e.launch = widen(j["launch"].str(""));
            e.args = widen(j["args"].str(""));
            e.exe = toLower(widen(j["exe"].str("")));
            e.aumid = toLower(widen(j["aumid"].str("")));
            e.icon = widen(j["icon"].str(""));
            e.sort = j["sort"].str("");
            out.push_back(std::move(e));
        }
        if (!out.empty()) {
            ensureDownloadsStack(out);
            return out;
        }
    }
    out = importMyDockFinder();
    if (out.empty()) out = defaults();
    out.push_back(PinnedEntry{PinnedEntry::Kind::Separator});
    out.push_back(PinnedEntry{PinnedEntry::Kind::Trash, L"Корзина"});
    ensureDownloadsStack(out);
    save(out);
    return out;
}

void DockStore::ensureDownloadsStack(std::vector<PinnedEntry>& entries) {
    // Один раз (как в новом macOS): «Загрузки» справа от разделителя, перед Корзиной.
    // Если пользователь потом уберёт стопку — больше не добавляем.
    std::wstring flag = appDataDir() + L"\\downloads-stack-added";
    if (fileExists(flag)) return;
    for (auto& e : entries)
        if (e.kind == PinnedEntry::Kind::Stack) return;
    PWSTR path = nullptr;
    if (FAILED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &path))) return;
    PinnedEntry s;
    s.kind = PinnedEntry::Kind::Stack;
    s.name = L"Загрузки";
    s.launch = path;
    CoTaskMemFree(path);
    auto trash = std::find_if(entries.begin(), entries.end(), [](auto& e) { return e.kind == PinnedEntry::Kind::Trash; });
    entries.insert(trash, s);
    save(entries);
    writeFileUtf8(flag, "1");
}

std::vector<PinnedEntry> DockStore::loadRecents() {
    std::vector<PinnedEntry> out;
    bool ok = false;
    const std::string text = readFileUtf8(appDataDir() + L"\\dock-recents.json", &ok);
    if (!ok) return out;
    const Json doc = Json::parse(text); // цикл по полю временного объекта читал бы уже освобождённую память
    for (auto& j : doc["items"].items()) {
        PinnedEntry e;
        e.name = widen(j["name"].str(""));
        e.launch = widen(j["launch"].str(""));
        e.args = widen(j["args"].str(""));
        e.exe = toLower(widen(j["exe"].str("")));
        e.aumid = toLower(widen(j["aumid"].str("")));
        e.icon = widen(j["icon"].str(""));
        if (!e.launch.empty()) out.push_back(std::move(e));
    }
    return out;
}

void DockStore::saveRecents(const std::vector<PinnedEntry>& entries) {
    Json items = Json::array();
    for (auto& e : entries) {
        Json j = Json::object();
        j.set("name", narrow(e.name));
        j.set("launch", narrow(e.launch));
        if (!e.args.empty()) j.set("args", narrow(e.args));
        if (!e.exe.empty()) j.set("exe", narrow(e.exe));
        if (!e.aumid.empty()) j.set("aumid", narrow(e.aumid));
        if (!e.icon.empty()) j.set("icon", narrow(e.icon));
        items.push(std::move(j));
    }
    Json root = Json::object();
    root.set("items", std::move(items));
    writeFileUtf8(appDataDir() + L"\\dock-recents.json", root.dump(2));
}

bool DockStore::normalizeSteamEntry(PinnedEntry& e) {
    if (e.kind != PinnedEntry::Kind::App) return false;
    auto client = steam::clientForHelper(e.exe);
    if (client.empty()) client = steam::clientForHelper(e.launch);
    if (client.empty() && !steam::isClient(e.exe) && !steam::isClient(e.launch)) return false;
    // Ярлык игры запускает steam.exe с аргументами. Его нельзя использовать для группировки окон клиента.
    bool game = steam::isGameCommand(e.launch) || steam::isGameCommand(e.args);
    if (!game && !e.exe.empty() && toLower(e.launch).ends_with(L".lnk")) {
        ComPtr<IShellLinkW> link;
        ComPtr<IPersistFile> file;
        wchar_t args[2048] = {};
        if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) &&
            SUCCEEDED(link.As(&file)) && SUCCEEDED(file->Load(e.launch.c_str(), STGM_READ)) &&
            SUCCEEDED(link->GetArguments(args, (int)std::size(args)))) game = steam::isGameCommand(args);
    }
    if (game) {
        if (e.exe.empty() && e.aumid.empty()) return false;
        e.exe.clear();
        e.aumid.clear();
        return true;
    }
    if (client.empty()) {
        if (!e.exe.empty() || !steam::isClient(e.launch)) return false;
        e.exe = toLower(e.launch);
        return true;
    }
    if (e.name.empty() || toLower(e.name).find(L"webhelper") != std::wstring::npos) e.name = L"Steam";
    if (!steam::clientForHelper(e.icon).empty()) e.icon.clear();
    e.exe = client;
    e.launch = client;
    e.args.clear(); // параметры CEF не должны попасть к клиенту
    e.aumid.clear();
    return true;
}

bool DockStore::normalizeSteam(std::vector<PinnedEntry>& entries) {
    // Если уже закреплён настоящий клиент, убрать только старый дубликат WebHelper.
    // Сохраняем место, имя, иконку и аргументы пользовательской записи.
    std::vector<std::wstring> clients;
    std::vector<size_t> helpers;
    bool changed = false;
    for (size_t i = 0; i < entries.size(); ++i) {
        auto& e = entries[i];
        if (e.kind != PinnedEntry::Kind::App) continue;
        const bool helper = !steam::clientForHelper(e.exe).empty() || !steam::clientForHelper(e.launch).empty();
        changed |= normalizeSteamEntry(e);
        if (!steam::isClient(e.exe)) continue;
        if (helper) helpers.push_back(i);
        else if (e.args.empty()) clients.push_back(e.exe);
    }
    for (size_t i : helpers) {
        auto& e = entries[i];
        if (std::find(clients.begin(), clients.end(), e.exe) == clients.end()) clients.push_back(e.exe);
        else e.exe.clear();
    }
    for (auto it = helpers.rbegin(); it != helpers.rend(); ++it)
        if (entries[*it].exe.empty()) entries.erase(entries.begin() + *it);
    return changed;
}

void DockStore::save(const std::vector<PinnedEntry>& entries) {
    Json root = Json::object();
    Json items = Json::array();
    for (auto& e : entries) {
        Json j = Json::object();
        j.set("kind", e.kind == PinnedEntry::Kind::Separator ? (e.divider ? "divider" : "separator")
                      : e.kind == PinnedEntry::Kind::Trash   ? "trash"
                      : e.kind == PinnedEntry::Kind::Stack   ? "stack"
                                                             : "app");
        if (e.kind != PinnedEntry::Kind::Separator) j.set("name", narrow(e.name));
        if (e.kind == PinnedEntry::Kind::Stack) {
            j.set("launch", narrow(e.launch));
            if (!e.sort.empty()) j.set("sort", e.sort);
        }
        if (e.kind == PinnedEntry::Kind::App) {
            j.set("launch", narrow(e.launch));
            if (!e.args.empty()) j.set("args", narrow(e.args));
            if (!e.exe.empty()) j.set("exe", narrow(e.exe));
            if (!e.aumid.empty()) j.set("aumid", narrow(e.aumid));
            if (!e.icon.empty()) j.set("icon", narrow(e.icon));
        }
        items.push(std::move(j));
    }
    root.set("items", std::move(items));
    writeFileUtf8(path(), root.dump(2));
}

} // namespace tahoe
