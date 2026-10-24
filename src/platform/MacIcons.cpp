#include "platform/MacIcons.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "platform/AppleIcons.h"

#include <propkey.h>
#include <shlobj.h>

#include <filesystem>
#include <fstream>
#include <sstream>
#include <unordered_map>
#include <unordered_set>

#pragma comment(lib, "version.lib")

namespace tahoe::macicons {

namespace {

std::string readUtf8(const std::wstring& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) return {};
    std::stringstream ss;
    ss << f.rdbuf();
    std::string s = ss.str();
    if (s.size() >= 3 && (unsigned char)s[0] == 0xEF) s.erase(0, 3);
    return s;
}

// Запись через временный файл: указатель читает и другой процесс (оболочка, «Системные настройки»)
bool writeUtf8(const std::wstring& path, const std::string& text) {
    const std::wstring tmp = path + L"." + std::to_wstring(GetCurrentProcessId()) + L".tmp";
    {
        std::ofstream f(tmp, std::ios::binary | std::ios::trunc);
        if (!f) return false;
        f << text;
        if (!f) return false;
    }
    if (MoveFileExW(tmp.c_str(), path.c_str(), MOVEFILE_REPLACE_EXISTING)) return true;
    DeleteFileW(tmp.c_str());
    return false;
}

std::wstring fileName(const std::wstring& p) {
    const size_t s = p.find_last_of(L"\\/");
    return s == std::wstring::npos ? p : p.substr(s + 1);
}

bool endsWith(const std::wstring& s, const std::wstring& tail) {
    return s.size() >= tail.size() && s.compare(s.size() - tail.size(), tail.size(), tail) == 0;
}

// Слова строчными латиницей и цифрами (не короче min)
std::vector<std::wstring> words(const std::wstring& s, size_t min) {
    std::vector<std::wstring> out;
    std::wstring w;
    for (wchar_t c : toLower(s) + L" ") {
        if ((c >= L'a' && c <= L'z') || (c >= L'0' && c <= L'9')) {
            w += c;
        } else {
            if (w.size() >= min) out.push_back(w);
            w.clear();
        }
    }
    return out;
}

// Строка JSON (кавычки, обратная черта, управляющие символы)
std::string jsonString(const std::wstring& w) {
    const std::string s = narrow(w);
    std::string out = "\"";
    for (unsigned char c : s) {
        if (c == '"' || c == '\\') out += '\\', out += (char)c;
        else if (c < 0x20) {
            char buf[8];
            snprintf(buf, sizeof(buf), "\\u%04x", c);
            out += buf;
        } else out += (char)c;
    }
    return out + "\"";
}

// Части Windows (System32, папка Windows, системные пакеты) — их Mac-версий нет
bool systemApp(const std::wstring& aumid, const std::wstring& target) {
    const std::wstring a = toLower(aumid);
    for (const wchar_t* p : {L"{1ac14e77-02e7-4e5d-b744-2eb1ae5198b7}", L"{f38bf404-1d43-42f2-9305-67de0b28fc23}", L"{d65231b0-b2f1-4857-a4ce-a8e7c6ea7d27}",
                             L"microsoft.windows.", L"windows.", L"microsoftwindows.", L"microsoft.windowsterminal", L"microsoft.desktopappinstaller",
                             L"microsoft.sechealthui", L"microsoft.xboxgamingoverlay", L"microsoft.gethelp", L"microsoft.windowsappruntime"})
        if (a.rfind(p, 0) == 0) return true;
    wchar_t win[MAX_PATH];
    const UINT n = GetWindowsDirectoryW(win, MAX_PATH);
    return n && !target.empty() && _wcsnicmp(target.c_str(), win, n) == 0;
}

// Не программа: инструкция, справка, удаление, проверка обновлений, ссылка, командная строка, второй ярлык той же
// программы («Private Browsing», «Safe Mode»), часть Windows
bool junkName(const std::wstring& name) {
    const std::wstring n = toLower(name);
    if (n.rfind(L"windows ", 0) == 0 || n.rfind(L"hyper-v", 0) == 0) return true; // части Windows («Безопасность Windows»)
    for (const wchar_t* w : {L"manual", L"help", L"readme", L"read me", L"uninstall", L"удал", L"changelog", L"eula", L"license", L"лиценз",
                             L"documentation", L"tutorial", L"check for", L"update", L"обновлен", L"user guide", L"guide", L"report a problem",
                             L"release notes", L"website", L"samples", L"tools for", L"command prompt", L"powershell", L"settings",
                             L"installer", L"reset ", L"private browsing", L"safe mode", L"debug", L"more..."})
        if (n.find(w) != std::wstring::npos) return true;
    return false;
}

// Строка из свойств exe («Компания», «Продукт», «Описание»)
std::wstring versionString(const std::wstring& exe, const wchar_t* field) {
    if (exe.empty() || !endsWith(toLower(exe), L".exe")) return {};
    DWORD dummy = 0;
    const DWORD size = GetFileVersionInfoSizeW(exe.c_str(), &dummy);
    if (!size) return {};
    std::vector<uint8_t> data(size);
    if (!GetFileVersionInfoW(exe.c_str(), 0, size, data.data())) return {};
    struct Lang { WORD lang, cp; }* langs = nullptr;
    UINT len = 0;
    std::vector<std::wstring> paths;
    if (VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", (void**)&langs, &len))
        for (UINT i = 0; i < len / sizeof(Lang); ++i) {
            wchar_t p[96];
            swprintf_s(p, L"\\StringFileInfo\\%04x%04x\\%s", langs[i].lang, langs[i].cp, field);
            paths.push_back(p);
        }
    paths.push_back(std::wstring(L"\\StringFileInfo\\040904b0\\") + field);
    for (const std::wstring& p : paths) {
        wchar_t* v = nullptr;
        UINT vl = 0;
        if (VerQueryValueW(data.data(), p.c_str(), (void**)&v, &vl) && v && vl > 1) return v;
    }
    return {};
}

// Издатель пакета Store — начало имени пакета («SpotifyAB.SpotifyMusic_…» → SpotifyAB); номерные («5319275A.…») — нет
std::wstring packagePublisher(const std::wstring& aumid) {
    const size_t bang = aumid.find(L'!'), dot = aumid.find(L'.');
    if (bang == std::wstring::npos || dot == std::wstring::npos || dot > bang) return {};
    const std::wstring p = aumid.substr(0, dot);
    int letters = 0;
    for (wchar_t c : p) letters += iswalpha(c) ? 1 : 0;
    return letters >= 3 && letters * 2 > (int)p.size() ? p : std::wstring();
}

// Название — той же программы, что exe (имя продукта, описание, имя файла, ярлыки «Пуска» на этот exe)? Нет —
// пользователь назвал её сам
bool namesExe(const std::wstring& name, const std::wstring& exe, const std::vector<std::wstring>& startNames) {
    const std::wstring k = appKey(name);
    std::wstring stem = toLower(fileName(exe));
    if (endsWith(stem, L".exe")) stem.resize(stem.size() - 4);
    std::vector<std::wstring> own{versionString(exe, L"ProductName"), versionString(exe, L"FileDescription"), stem};
    own.insert(own.end(), startNames.begin(), startNames.end());
    for (const std::wstring& o : own) {
        const std::wstring ok = appKey(o);
        if (ok.size() >= 3 && k.size() >= 3 && (ok.find(k) != std::wstring::npos || k.find(ok) != std::wstring::npos)) return true;
    }
    return false;
}

// Указатель index-extra.json пишут и оболочка (App Store), и «Системные настройки» (архив с Mac, выключение значка) —
// по очереди
struct IndexLock {
    HANDLE h = CreateMutexW(nullptr, FALSE, L"Local\\TahoeShell.AppleIconsIndex");
    IndexLock() {
        if (h) WaitForSingleObject(h, 10000);
    }
    ~IndexLock() {
        if (h) {
            ReleaseMutex(h);
            CloseHandle(h);
        }
    }
};

struct StartApp {
    std::wstring name, aumid, target; // target — куда ведёт ярлык (exe, pdf, msc, ссылка); у пакетов Store — пусто
};

// Все программы меню «Пуск» (shell:AppsFolder) с путём ярлыка
std::vector<StartApp> startApps() {
    std::vector<StartApp> out;
    ComPtr<IShellItem> folder;
    if (FAILED(SHGetKnownFolderItem(FOLDERID_AppsFolder, KF_FLAG_DEFAULT, nullptr, IID_PPV_ARGS(&folder)))) return out;
    ComPtr<IEnumShellItems> items;
    if (FAILED(folder->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&items)))) return out;
    ComPtr<IShellItem> child;
    while (items->Next(1, &child, nullptr) == S_OK) {
        StartApp a;
        PWSTR s = nullptr;
        if (SUCCEEDED(child->GetDisplayName(SIGDN_NORMALDISPLAY, &s))) a.name = s, CoTaskMemFree(s);
        if (SUCCEEDED(child->GetDisplayName(SIGDN_PARENTRELATIVEPARSING, &s))) a.aumid = s, CoTaskMemFree(s);
        ComPtr<IShellItem2> item2;
        if (SUCCEEDED(child.As(&item2)) && SUCCEEDED(item2->GetString(PKEY_Link_TargetParsingPath, &s))) a.target = s, CoTaskMemFree(s);
        if (!a.name.empty()) out.push_back(std::move(a));
        child.Reset();
    }
    std::sort(out.begin(), out.end(), [](const StartApp& x, const StartApp& y) { return x.name < y.name; });
    return out;
}

} // namespace

std::wstring appKey(const std::wstring& name) {
    std::wstring s = toLower(name);
    for (const wchar_t* ext : {L".app", L".exe", L".lnk"})
        if (endsWith(s, ext)) s.resize(s.size() - wcslen(ext));
    std::wstring t;
    int depth = 0;
    for (wchar_t c : s) {
        if (c == L'(') ++depth;
        else if (c == L')') depth = std::max(0, depth - 1);
        else if (!depth) t += c;
    }
    std::vector<std::wstring> parts;
    std::wstring w;
    for (wchar_t c : t + L" ") {
        if (iswspace(c) || c == L'-' || c == L'_') {
            if (!w.empty()) parts.push_back(w), w.clear();
        } else {
            w += c;
        }
    }
    auto bits = [](const std::wstring& x) {
        for (const wchar_t* b : {L"x64", L"x86", L"64-bit", L"32-bit", L"64bit", L"32bit", L"amd64", L"arm64"})
            if (x == b) return true;
        return false;
    };
    std::vector<std::wstring> kept;
    for (const std::wstring& x : parts)
        if (!bits(x)) kept.push_back(x);
    // Версия на конце («21», «3.15», «v2») и «Desktop» / «Browser» / «App»
    while (kept.size() > 1) {
        const std::wstring& last = kept.back();
        const bool version = (last[0] == L'v' && last.size() > 1 && iswdigit(last[1])) || iswdigit(last[0]);
        if (version || last == L"desktop" || last == L"browser" || last == L"app") kept.pop_back();
        else break;
    }
    std::wstring out;
    for (const std::wstring& x : kept)
        for (wchar_t c : x)
            if (iswalnum(c)) out += c;
    return out;
}

bool samePublisher(const std::wstring& publisher, const std::wstring& vendorText) {
    // Как publisherOk() в скрипте для Mac: общие слова издателей и адресов не в счёт, у владельца — его марки
    static const std::unordered_set<std::wstring> stop = {
        L"inc", L"ltd", L"llc", L"corp", L"corporation", L"company", L"gmbh", L"pte", L"pty", L"ag", L"ab", L"sa", L"srl", L"bv", L"oy", L"kg",
        L"co", L"the", L"and", L"of", L"for", L"limited", L"group", L"holdings", L"software", L"technologies", L"technology", L"tech",
        L"games", L"game", L"studio", L"studios", L"foundation", L"team", L"labs", L"lab", L"interactive", L"entertainment", L"media",
        L"digital", L"development", L"developers", L"systems", L"solutions", L"international", L"apps", L"app", L"oss", L"open",
        L"source", L"project", L"community", L"contributors", L"network", L"networks", L"services", L"online", L"audio"};
    static const std::unordered_set<std::wstring> common = {
        L"https", L"http", L"www", L"com", L"org", L"net", L"app", L"apps", L"download", L"downloads", L"release", L"releases", L"github",
        L"githubusercontent", L"objects", L"cdn", L"static", L"files", L"latest", L"stable", L"macos", L"darwin", L"universal", L"arm64",
        L"x86_64", L"desktop", L"client", L"installer", L"setup", L"update", L"updates", L"dist", L"assets", L"storage", L"amazonaws",
        L"cloudfront", L"akamai", L"application", L"support", L"the", L"edge"};
    static const std::unordered_map<std::wstring, std::vector<std::wstring>> parent = {
        {L"microsoft", {L"mojang", L"skype", L"github", L"linkedin"}}, {L"bytedance", {L"lemon", L"capcut", L"lark", L"tiktok"}},
        {L"universal", {L"uaudio"}}, {L"meta", {L"facebook", L"oculus", L"whatsapp", L"instagram"}}, {L"google", {L"youtube", L"android"}}};
    std::vector<std::wstring> pub;
    for (const std::wstring& t : words(publisher, 3))
        if (!stop.count(t)) pub.push_back(t);
    if (pub.empty()) return true;
    for (size_t i = 0, n = pub.size(); i < n; ++i)
        if (auto it = parent.find(pub[i]); it != parent.end()) pub.insert(pub.end(), it->second.begin(), it->second.end());
    const std::wstring text = toLower(vendorText);
    std::vector<std::wstring> segs;
    for (const std::wstring& s : words(text, 5))
        if (!common.count(s)) segs.push_back(s);
    for (const std::wstring& t : pub) {
        if (text.find(t) != std::wstring::npos) return true;
        for (const std::wstring& s : segs)
            if (t.find(s) != std::wstring::npos) return true;
    }
    return false;
}

bool mergeIndex(const std::wstring& dest, const std::vector<Json>& entries) {
    IndexLock lock;
    const std::wstring path = dest + L"\\index-extra.json";
    Json merged = Json::array();
    std::unordered_set<std::string> fresh;
    for (const Json& e : entries) fresh.insert(e["windows"].str(""));
    const Json old = Json::parse(readUtf8(path));
    for (const Json& e : old.items())
        if (!fresh.count(e["windows"].str(""))) merged.push(e);
    for (const Json& e : entries) merged.push(e);
    SHCreateDirectoryExW(nullptr, dest.c_str(), nullptr);
    return writeUtf8(path, merged.dump(1));
}

std::vector<ExtraApp> extraList() {
    std::vector<ExtraApp> out;
    auto bare = [](std::string s) {
        if (s.size() > 4 && s.compare(s.size() - 4, 4, ".app") == 0) s.resize(s.size() - 4);
        return widen(s);
    };
    const Json index = Json::parse(readUtf8(appleicons::root() + L"\\index-extra.json"));
    for (const Json& e : index.items()) {
        ExtraApp a;
        a.windows = widen(e["windows"].str(""));
        a.folder = widen(e["folder"].str(""));
        a.mac = bare(e["display"].str(e["name"].str(e["folder"].str(""))));
        a.appStore = e["source"].str("") == "appstore";
        a.off = e["off"].boolean(false);
        if (!a.windows.empty() && !a.folder.empty()) out.push_back(std::move(a));
    }
    std::sort(out.begin(), out.end(), [](const ExtraApp& x, const ExtraApp& y) { return _wcsicmp(x.windows.c_str(), y.windows.c_str()) < 0; });
    return out;
}

bool setExtraOff(const std::wstring& windows, bool off) {
    IndexLock lock;
    const std::wstring path = appleicons::root() + L"\\index-extra.json";
    Json out = Json::array();
    bool found = false;
    const Json index = Json::parse(readUtf8(path));
    for (const Json& e : index.items()) {
        Json c = e;
        if (widen(e["windows"].str("")) == windows) {
            c.set("off", Json(off));
            found = true;
        }
        out.push(std::move(c));
    }
    return found && writeUtf8(path, out.dump(1));
}

const std::vector<int>& iconSizes() {
    static const std::vector<int> sizes{16, 18, 20, 22, 24, 26, 28, 30, 32, 34, 36, 38, 40, 42, 44, 48, 64, 96, 128, 256, 512};
    return sizes;
}

std::vector<WantedApp> wantedApps() {
    const std::vector<StartApp> start = startApps();
    // Куда ведут ярлыки «Пуска»: exe по ключу программы (для значка Dock с общим запускающим exe — update.exe у Discord)
    // и названия ярлыков каждого exe (переименовал ли пользователь программу в Dock)
    std::unordered_map<std::wstring, std::wstring> startExe;
    std::unordered_map<std::wstring, std::vector<std::wstring>> exeNames;
    for (const StartApp& a : start)
        if (endsWith(toLower(a.target), L".exe")) {
            startExe.emplace(appKey(a.name), a.target);
            exeNames[toLower(a.target)].push_back(a.name);
        }

    std::vector<WantedApp> out;
    std::unordered_set<std::wstring> seen;
    auto add = [&](const std::wstring& name, std::wstring exe, const std::wstring& aumid, bool dock) {
        const std::wstring k = appKey(name);
        if (k.size() < 2 || seen.count(k) || junkName(name) || systemApp(aumid, exe)) return;
        // Ярлык не на программу: документ, страница, консоль Windows (.msc), игра Steam (steam://)
        if (!exe.empty() && !endsWith(toLower(exe), L".exe")) return;
        seen.insert(k);
        if (!appleicons::macTwin(name, exe, aumid).empty()) return; // значок Apple уже есть
        // Общие имена запускающих exe (update.exe у Discord) о программе ничего не говорят — берём exe из «Пуска»
        std::wstring stem = toLower(fileName(exe));
        if (endsWith(stem, L".exe")) stem.resize(stem.size() - 4);
        for (const wchar_t* g : {L"update", L"launcher", L"app", L"setup", L"run", L"start", L"main", L"client", L"bootstrap", L"stub", L"helper"})
            if (stem == g) exe.clear();
        if (exe.empty())
            if (auto it = startExe.find(k); it != startExe.end()) exe = it->second;
        WantedApp w{name, fileName(exe), versionString(exe, L"CompanyName"), false};
        if (w.publisher.empty()) w.publisher = packagePublisher(aumid);
        // Программу в Dock назвали по-своему (FL Studio — «Logic Pro», со значком Logic Pro): нужен значок этого названия,
        // а не издателя exe
        if (dock && !exe.empty()) {
            auto it = exeNames.find(toLower(exe));
            if (!namesExe(name, exe, it == exeNames.end() ? std::vector<std::wstring>{} : it->second)) {
                w.renamed = true;
                w.exe.clear();
                w.publisher.clear();
            }
        }
        out.push_back(std::move(w));
    };
    // Сначала — то, что в Dock (dock.json пользователя)
    const Json dock = Json::parse(readUtf8(appDataDir() + L"\\dock.json"));
    for (const Json& it : dock["items"].items())
        if (it["kind"].str("app") == "app") add(widen(it["name"].str("")), widen(it["exe"].str("")), widen(it["aumid"].str("")), true);
    // Затем — все программы меню «Пуск»
    for (const StartApp& a : start) {
        if (a.target.find(L"://") != std::wstring::npos) continue; // ссылка (страница, игра Steam)
        add(a.name, a.target, a.aumid, false);
    }
    return out;
}

std::wstring writeMacScript(const std::wstring& configDir, const std::vector<WantedApp>& apps, const std::wstring& outPath) {
    std::string text = readUtf8(configDir + L"\\mac\\export-app-icons.js");
    const std::string marker = "/*TAHOESHELL_LIST*/";
    const size_t at = text.find(marker);
    if (at == std::string::npos) return {};
    std::string list;
    for (const WantedApp& a : apps) {
        if (!list.empty()) list += ",\n    ";
        list += "{\"name\": " + jsonString(a.name) + ", \"exe\": " + jsonString(a.exe) + ", \"publisher\": " + jsonString(a.publisher) + "}";
    }
    text.replace(at, marker.size(), list.empty() ? std::string() : "\n    " + list + "\n");
    std::wstring path = outPath;
    if (path.empty()) {
        PWSTR dl = nullptr;
        if (FAILED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &dl))) return {};
        path = std::wstring(dl) + L"\\export-app-icons.js";
        CoTaskMemFree(dl);
    }
    return writeUtf8(path, text) ? path : std::wstring();
}

int importArchive(const std::wstring& zip, std::wstring* error, const std::wstring& dest) {
    namespace fs = std::filesystem;
    auto fail = [&](const wchar_t* why) {
        if (error) *error = why;
        return -1;
    };
    // Распаковка — системным tar.exe (Windows 10+ понимает zip) в новую пустую папку
    wchar_t tmp[MAX_PATH];
    GetTempPathW(MAX_PATH, tmp);
    const fs::path work = fs::path(tmp) / (L"TahoeShell-macicons-" + std::to_wstring(GetTickCount64()));
    std::error_code ec;
    fs::create_directories(work, ec);
    wchar_t sys[MAX_PATH];
    GetSystemDirectoryW(sys, MAX_PATH);
    std::wstring cmd = L"\"" + std::wstring(sys) + L"\\tar.exe\" -xf \"" + zip + L"\" -C \"" + work.wstring() + L"\"";
    STARTUPINFOW si{sizeof(si)};
    PROCESS_INFORMATION pi{};
    if (!CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, CREATE_NO_WINDOW, nullptr, nullptr, &si, &pi)) {
        fs::remove_all(work, ec);
        return fail(L"не удалось распаковать архив");
    }
    WaitForSingleObject(pi.hProcess, 10 * 60 * 1000);
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    fs::path src = work / L"TahoeIcons4";
    if (!fs::exists(src / L"apps.json")) src = work;
    const Json list = Json::parse(readUtf8((src / L"apps.json").wstring()));
    if (!list.isArray()) {
        fs::remove_all(work, ec);
        return fail(L"это не архив значков программ с Mac (TahoeIcons4.zip)");
    }
    const fs::path dst = dest.empty() ? appleicons::root() : dest;
    // Значки: <стиль>\apps\<программа>.app\icon@N.png — только PNG и только безопасные имена папок
    std::vector<Json> entries;
    for (const Json& e : list.items()) {
        const std::wstring folder = widen(e["folder"].str(""));
        const std::wstring windows = widen(e["windows"].str(""));
        if (folder.empty() || windows.empty() || folder.find_first_of(L"\\/:") != std::wstring::npos || folder.find(L"..") != std::wstring::npos) continue;
        bool any = false;
        for (const wchar_t* style : {L"Default", L"Dark", L"Clear", L"ClearDark"}) {
            const fs::path from = src / style / L"apps" / folder;
            if (!fs::is_directory(from, ec)) continue;
            const fs::path to = dst / style / L"apps" / folder;
            fs::create_directories(to, ec);
            for (const auto& f : fs::directory_iterator(from, ec)) {
                const std::wstring n = f.path().filename().wstring();
                if (f.is_regular_file() && n.size() > 4 && toLower(n.substr(n.size() - 4)) == L".png" && n.rfind(L"icon@", 0) == 0) {
                    fs::copy_file(f.path(), to / n, fs::copy_options::overwrite_existing, ec);
                    any = true;
                }
            }
        }
        if (any) entries.push_back(e);
    }
    mergeIndex(dst.wstring(), entries);
    fs::remove_all(work, ec);
    TLOG("macicons: imported %zu apps from %s", entries.size(), narrow(zip).c_str());
    return (int)entries.size();
}

} // namespace tahoe::macicons
