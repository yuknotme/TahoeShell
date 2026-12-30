#include "platform/FileIndex.h"
#include "core/Log.h"

#include <oledb.h>
#include <oledberr.h>
#include <shlobj.h>

#include <algorithm>
#include <deque>
#include <filesystem>
#include <memory>
#include <unordered_set>

namespace tahoe::fileindex {

namespace {

// DBGUID_DEFAULT (oledb.h объявляет, но определяет только с DBINITCONSTANTS)
const GUID kDbGuidDefault = {0xc8b521fb, 0x5cf3, 0x11ce, {0xad, 0xe5, 0x00, 0xaa, 0x00, 0x44, 0x77, 0x3d}};

std::wstring lower(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}

// Пути из индекса по запросу SQL (Windows Search), не больше limit. false — индекс недоступен
bool query(const std::wstring& sql, std::vector<std::wstring>& paths, size_t limit, const std::function<bool()>& cancelled) {
    CLSID clsid;
    if (FAILED(CLSIDFromProgID(L"Search.CollatorDSO", &clsid))) return false;
    ComPtr<IDBInitialize> init;
    if (FAILED(CoCreateInstance(clsid, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&init))) || FAILED(init->Initialize())) return false;
    ComPtr<IDBCreateSession> createSession;
    ComPtr<IUnknown> session, command, rowsetUnk;
    ComPtr<IDBCreateCommand> createCommand;
    ComPtr<ICommandText> text;
    if (FAILED(init.As(&createSession)) || FAILED(createSession->CreateSession(nullptr, __uuidof(IDBCreateCommand), &session)) ||
        FAILED(session.As(&createCommand)) || FAILED(createCommand->CreateCommand(nullptr, __uuidof(ICommandText), &command)) ||
        FAILED(command.As(&text)) || FAILED(text->SetCommandText(kDbGuidDefault, sql.c_str())))
        return false;
    DBROWCOUNT affected = 0;
    const HRESULT ex = text->Execute(nullptr, __uuidof(IRowset), nullptr, &affected, &rowsetUnk);
    if (FAILED(ex) || !rowsetUnk) {
        TLOG("search: index query failed 0x%08X", (unsigned)ex);
        return false;
    }
    ComPtr<IRowset> rowset;
    ComPtr<IAccessor> accessor;
    if (FAILED(rowsetUnk.As(&rowset)) || FAILED(rowset.As(&accessor))) return false;
    struct Row {
        DBSTATUS status;
        DBLENGTH length;
        wchar_t value[1024];
    };
    DBBINDING b{};
    b.iOrdinal = 1;
    b.obValue = offsetof(Row, value);
    b.obLength = offsetof(Row, length);
    b.obStatus = offsetof(Row, status);
    b.dwPart = DBPART_VALUE | DBPART_LENGTH | DBPART_STATUS;
    b.dwMemOwner = DBMEMOWNER_CLIENTOWNED;
    b.eParamIO = DBPARAMIO_NOTPARAM;
    b.cbMaxLen = sizeof(Row::value);
    b.wType = DBTYPE_WSTR;
    HACCESSOR acc = 0;
    if (FAILED(accessor->CreateAccessor(DBACCESSOR_ROWDATA, 1, &b, sizeof(Row), &acc, nullptr))) return false;
    for (;;) {
        HROW rows[32];
        HROW* p = rows;
        DBCOUNTITEM got = 0;
        const HRESULT hr = rowset->GetNextRows(DB_NULL_HCHAPTER, 0, 32, &got, &p);
        for (DBCOUNTITEM i = 0; i < got; ++i) {
            Row r{};
            if (SUCCEEDED(rowset->GetData(rows[i], acc, &r)) && r.status == DBSTATUS_S_OK) paths.emplace_back(r.value);
        }
        if (got) rowset->ReleaseRows(got, rows, nullptr, nullptr, nullptr);
        if (hr != S_OK || !got || paths.size() >= limit || cancelled()) break;
    }
    accessor->ReleaseAccessor(acc, nullptr);
    return true;
}

// Слова запроса — буквы и цифры (кавычки и прочее в SQL не попадут)
std::vector<std::wstring> words(const std::wstring& s) {
    std::vector<std::wstring> out;
    std::wstring cur;
    for (wchar_t c : s) {
        if (iswalnum(c)) {
            cur += c;
        } else if (!cur.empty()) {
            out.push_back(cur);
            cur.clear();
        }
    }
    if (!cur.empty()) out.push_back(cur);
    return out;
}

std::wstring knownFolder(const KNOWNFOLDERID& id) {
    PWSTR p = nullptr;
    std::wstring s;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) s = lower(p);
    CoTaskMemFree(p);
    return s;
}

bool startsWith(const std::wstring& s, const std::wstring& prefix) { return !prefix.empty() && s.rfind(prefix, 0) == 0; }

// Насколько файл интересен человеку, кроме совпадения имени: свои папки — выше, служебное — ниже, недавнее — выше
double placeBonus(const std::wstring& pathLower, const WIN32_FILE_ATTRIBUTE_DATA& fa) {
    static const std::wstring profile = knownFolder(FOLDERID_Profile), appData = knownFolder(FOLDERID_RoamingAppData),
                              localAppData = knownFolder(FOLDERID_LocalAppData), windows = knownFolder(FOLDERID_Windows),
                              programData = knownFolder(FOLDERID_ProgramData);
    static const std::vector<std::wstring> mine = {knownFolder(FOLDERID_Desktop), knownFolder(FOLDERID_Documents), knownFolder(FOLDERID_Downloads),
                                                   knownFolder(FOLDERID_Pictures), knownFolder(FOLDERID_Music), knownFolder(FOLDERID_Videos)};
    double b = 0;
    bool system = true;
    if (startsWith(pathLower, windows) || startsWith(pathLower, programData)) b -= 32;
    else if (startsWith(pathLower, appData) || startsWith(pathLower, localAppData)) b -= 30;
    else if (pathLower.find(L"\\program files") != std::wstring::npos) b -= 22;
    else if (system = false; std::any_of(mine.begin(), mine.end(), [&](const std::wstring& m) { return startsWith(pathLower, m); })) b += 6;
    else if (startsWith(pathLower, profile)) b += 3;
    for (const wchar_t* junk : {L"\\node_modules\\", L"\\.git\\", L"\\site-packages\\", L"\\__pycache__\\", L"\\.vs\\", L"\\obj\\", L"\\.cache\\",
                                L"\\cache\\", L"\\temp\\", L"\\tmp\\"})
        if (pathLower.find(junk) != std::wstring::npos) {
            b -= 25;
            break;
        }
    // Сборки и копии программ: те же файлы, что в исходной папке, ещё раз (build, dist, Release…) — ниже
    for (const wchar_t* copy : {L"\\build\\", L"\\build-", L"\\dist\\", L"\\out\\", L"\\release\\", L"\\debug\\", L"\\bin\\", L"\\x64\\"})
        if (pathLower.find(copy) != std::wstring::npos) {
            b -= 15;
            break;
        }
    if (!(fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) {
        const std::wstring ext = std::filesystem::path(pathLower).extension().wstring();
        for (const wchar_t* e : {L".dll", L".sys", L".pdb", L".obj", L".lib", L".exp", L".ilk", L".mui", L".cat", L".manifest", L".tmp", L".etl",
                                 L".dat", L".db", L".ldb", L".pyc", L".class", L".o", L".a", L".so", L".idx", L".pak", L".bin", L".log"})
            if (ext == e) {
                if (system) return -1000; // служебный файл в системной папке (regedit.exe.mui) — не для человека
                b -= 30;
                break;
            }
    }
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    const ULONGLONG n = ((ULONGLONG)now.dwHighDateTime << 32) | now.dwLowDateTime,
                    w = ((ULONGLONG)fa.ftLastWriteTime.dwHighDateTime << 32) | fa.ftLastWriteTime.dwLowDateTime;
    const double days = n > w ? (double)(n - w) / 864000000000.0 : 0;
    if (days < 3) b += 6;
    else if (days < 30) b += 3;
    return b;
}

// Свой обход имён в папках пользователя — там, куда индекс Windows не заглядывает (у каждого он свой: [M] у пользователя
// не проиндексирована Documents\TahoeShell — «architecture.md» не находился). Обходит в ширину (сначала верхние уровни),
// понемногу на каждом запросе (kCrawlSliceMs), и помнит найденное (до kCrawlMax имён, заново — раз в kCrawlTtlMs).
// Только из потока поиска
constexpr ULONGLONG kCrawlSliceMs = 120, kCrawlTtlMs = 10 * 60 * 1000;
constexpr size_t kCrawlMax = 150000;
// Ограничиваем также объём текста в именах и путях. Контейнеры и буферы Windows занимают память отдельно.
constexpr size_t kCrawlChars = (64u << 20) / sizeof(wchar_t);
struct CloseEnumeration {
    void operator()(HANDLE h) const noexcept { FindClose(h); }
};
struct Crawl {
    std::vector<std::pair<std::wstring, std::wstring>> entries; // имя строчными, полный путь
    std::deque<std::wstring> queue;                             // папки, которые ещё обойти
    std::unique_ptr<void, CloseEnumeration> cursor;
    std::wstring dir;
    size_t chars = 0;
    ULONGLONG started = 0;
    bool done = false;
};
thread_local Crawl g_crawl;

bool junkDir(const wchar_t* name) {
    for (const wchar_t* j : {L"node_modules", L".git", L".svn", L".hg", L"__pycache__", L".vs", L".idea", L".venv", L"venv", L"site-packages",
                             L".gradle", L".cache", L"obj", L"$recycle.bin", L".claude", L"build", L"dist"})
        if (!_wcsicmp(name, j)) return true;
    // Папки сборки с приставкой («build-release», «build-wt»): десятки тысяч файлов, которые никто не ищет, — они одни
    // выбирали весь предел имён
    return !_wcsnicmp(name, L"build-", 6);
}

void advanceCrawl(const std::function<bool()>& cancelled) {
    const ULONGLONG t0 = GetTickCount64();
    if (cancelled()) return;
    if (!g_crawl.started || t0 - g_crawl.started >= kCrawlTtlMs) {
        g_crawl = Crawl{};
        g_crawl.started = t0;
        for (const KNOWNFOLDERID& id : {FOLDERID_Desktop, FOLDERID_Downloads, FOLDERID_Documents, FOLDERID_Pictures, FOLDERID_Videos, FOLDERID_Music}) {
            PWSTR p = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p)) && p) g_crawl.queue.emplace_back(p);
            CoTaskMemFree(p);
        }
    }
    // Папка сама может быть больше лимита всего индекса. Проверка перед КАЖДОЙ записью, в том числе скрытой.
    // Один курсор сохраняется между запросами, так продолжение не повторяет уже добавленные имена.
    while ((g_crawl.cursor || !g_crawl.queue.empty()) && g_crawl.entries.size() < kCrawlMax &&
           GetTickCount64() - t0 < kCrawlSliceMs && !cancelled()) {
        WIN32_FIND_DATAW fd;
        if (!g_crawl.cursor) {
            g_crawl.dir = std::move(g_crawl.queue.front());
            g_crawl.queue.pop_front();
            HANDLE h = FindFirstFileExW((g_crawl.dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
            if (h == INVALID_HANDLE_VALUE) continue;
            g_crawl.cursor.reset(h);
        } else if (!FindNextFileW(g_crawl.cursor.get(), &fd)) {
            g_crawl.cursor.reset();
            continue;
        }
        if (fd.cFileName[0] == L'.' && (!fd.cFileName[1] || (fd.cFileName[1] == L'.' && !fd.cFileName[2]))) continue;
        if (fd.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) continue;
        const bool child = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) && !(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) &&
                           !junkDir(fd.cFileName);
        const size_t n = wcslen(fd.cFileName);
        const size_t cost = n + (g_crawl.dir.size() + 1 + n) * (child ? 2 : 1);
        if (cost > kCrawlChars - g_crawl.chars) {
            g_crawl.done = true;
            break;
        }
        g_crawl.chars += cost;
        g_crawl.entries.emplace_back(lower(fd.cFileName), g_crawl.dir + L"\\" + fd.cFileName);
        if (child) g_crawl.queue.push_back(g_crawl.entries.back().second);
    }
    // Обход закончен и когда набран предел имён (очередь папок при этом не пуста). Без этого «закончен» не наступало
    // никогда: обход не начинался заново, и новые файлы не находились до перезапуска оболочки
    if (g_crawl.done || (!g_crawl.cursor && g_crawl.queue.empty()) || g_crawl.entries.size() >= kCrawlMax) {
        g_crawl.cursor.reset();
        g_crawl.queue.clear();
        g_crawl.done = true;
    }
}

} // namespace

DWORD idleWaitMs() {
    if (!g_crawl.started) return INFINITE;
    const ULONGLONG elapsed = GetTickCount64() - g_crawl.started;
    const DWORD left = elapsed < kCrawlTtlMs ? (DWORD)(kCrawlTtlMs - elapsed) : 0;
    return g_crawl.cursor ? std::min<DWORD>(60000, left) : left;
}

void discardCrawl() { g_crawl = Crawl{}; }

bool search(const std::wstring& queryIn, std::vector<SearchItem>& out, const std::function<bool()>& cancelled) {
    if (cancelled()) return false;
    const std::vector<std::wstring> ws = words(queryIn);
    if (ws.empty()) return true;
    // Каждое слово запроса — начало слова имени («arch» → architecture.md, «claude md» → CLAUDE.md)
    std::wstring terms;
    for (const std::wstring& w : ws) terms += (terms.empty() ? L"" : L" AND ") + (L"\"" + w + L"*\"");
    std::vector<std::wstring> byName, byText;
    // Индекса нет (служба поиска Windows выключена — частая «оптимизация») — свой обход ниже всё равно ищет. Раньше
    // здесь сразу возвращали false, и оставался только медленный поиск Проводника без индекса
    const bool indexed = query(L"SELECT TOP 80 System.ItemPathDisplay FROM SystemIndex WHERE SCOPE='file:' AND CONTAINS(System.FileName, '" +
                                   terms + L"') ORDER BY System.Search.Rank DESC",
                               byName, 80, cancelled);
    // По содержимому — только от трёх букв: короткое находило бы всё подряд
    if (indexed && queryIn.size() >= 3 && !cancelled())
        query(L"SELECT TOP 20 System.ItemPathDisplay FROM SystemIndex WHERE SCOPE='file:' AND CONTAINS(*, '" + terms +
                  L"') ORDER BY System.Search.Rank DESC",
              byText, 20, cancelled);
    static const std::wstring profile = knownFolder(FOLDERID_Profile);
    std::unordered_set<std::wstring> seen;
    auto add = [&](const std::wstring& path, bool name) {
        const std::wstring low = lower(path);
        if (!seen.insert(low).second || low.find(L"\\$recycle.bin\\") != std::wstring::npos) return;
        WIN32_FILE_ATTRIBUTE_DATA fa{};
        if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa)) return; // в индексе, но уже нет на диске
        if (fa.dwFileAttributes & (FILE_ATTRIBUTE_HIDDEN | FILE_ATTRIBUTE_SYSTEM)) return;
        SearchItem it;
        const bool folder = (fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        it.kind = folder ? SearchItem::Kind::Folder : SearchItem::Kind::File;
        it.title = std::filesystem::path(path).filename().wstring();
        it.system = true;
        it.target = path;
        it.icon = path;
        std::wstring dir = std::filesystem::path(path).parent_path().wstring();
        if (startsWith(lower(dir), profile)) dir = L"~" + dir.substr(profile.size());
        it.subtitle = dir;
        it.detail = folder ? L"Папка" : L"Документ";
        double s = SearchService::match(it.title, queryIn, false);
        if (s <= 0) s = name ? 45 : 20; // слова имени не подряд / нашлось по содержимому
        // Файл с тем же совпадением — ниже программы и раздела настроек (у Mac они «Лучшее совпадение»)
        const double place = placeBonus(low, fa);
        if (place <= -50) return; // служебный файл в системной папке (regedit.exe.mui): не для человека
        it.score = s * 0.9 + place + (folder && name ? 2 : 0);
        if (it.score > 15) out.push_back(std::move(it));
    };
    for (const std::wstring& p : byName) { if (cancelled()) return indexed; add(p, true); }
    for (const std::wstring& p : byText) { if (cancelled()) return indexed; add(p, false); }
    // Свой обход папок пользователя: имена, где каждое слово запроса — часть имени
    advanceCrawl(cancelled);
    std::vector<std::wstring> folded;
    for (const std::wstring& w : ws) folded.push_back(lower(w));
    int crawled = 0;
    for (const auto& [nameLower, path] : g_crawl.entries) {
        if (crawled >= 40 || cancelled()) break;
        if (!std::all_of(folded.begin(), folded.end(), [&](const std::wstring& w) { return nameLower.find(w) != std::wstring::npos; })) continue;
        if (SearchService::match(std::filesystem::path(path).filename().wstring(), queryIn, false) <= 0) continue;
        ++crawled;
        add(path, true);
    }
    std::stable_sort(out.begin(), out.end(), [](const SearchItem& a, const SearchItem& b) { return a.score > b.score; });
    if (out.size() > 30) out.resize(30);
    return indexed;
}

} // namespace tahoe::fileindex
