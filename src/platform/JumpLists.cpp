#include "platform/JumpLists.h"
#include "core/Log.h"
#include "platform/Launcher.h"
#include "platform/StaThread.h"

#include <map>
#include <mutex>
#include <propkey.h>
#include <propvarutil.h>
#include <shlobj.h>
#include <shlwapi.h>

namespace tahoe::jumplist {

namespace {

constexpr DWORD kFooter = 0xBABFFBAB; // конец раздела в файле CustomDestinations
constexpr size_t kMaxCategories = 16, kMaxItems = 24;
// Записи — объекты, которые сохраняет сам Windows; другие классы из файла не создаём
const CLSID kShellLink = {0x00021401, 0x0000, 0x0000, {0xC0, 0x00, 0x00, 0x00, 0x00, 0x00, 0x00, 0x46}};

uint64_t crc64(const std::wstring& upper) {
    uint64_t crc = ~0ull;
    const auto* p = reinterpret_cast<const uint8_t*>(upper.data());
    for (size_t i = 0; i < upper.size() * sizeof(wchar_t); ++i) {
        crc ^= p[i];
        for (int k = 0; k < 8; ++k) crc = (crc & 1) ? (crc >> 1) ^ 0x92C64265D32139A4ull : crc >> 1;
    }
    return crc;
}

std::wstring upper(std::wstring s) {
    CharUpperBuffW(s.data(), (DWORD)s.size());
    return s;
}

std::wstring recentDir() {
    static const std::wstring dir = [] {
        PWSTR p = nullptr;
        std::wstring d;
        if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Recent, 0, nullptr, &p)) && p) d = p;
        CoTaskMemFree(p);
        return d;
    }();
    return dir;
}

// Идентификаторы, которые Windows даёт программе без своего: путь exe, где известная папка заменена её GUID
std::vector<std::wstring> implicitIds(const std::wstring& exe) {
    std::vector<std::wstring> out;
    if (exe.empty()) return out;
    static const KNOWNFOLDERID folders[] = {FOLDERID_System,           FOLDERID_SystemX86,          FOLDERID_Windows,
                                            FOLDERID_ProgramFilesX64,  FOLDERID_ProgramFilesX86,    FOLDERID_ProgramFilesCommonX64,
                                            FOLDERID_ProgramFilesCommonX86, FOLDERID_UserProgramFiles, FOLDERID_LocalAppData,
                                            FOLDERID_RoamingAppData,   FOLDERID_ProgramData,        FOLDERID_Profile};
    const std::wstring up = upper(exe);
    for (const KNOWNFOLDERID& id : folders) {
        PWSTR p = nullptr;
        if (FAILED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &p)) || !p) {
            CoTaskMemFree(p);
            continue;
        }
        std::wstring base = upper(p);
        CoTaskMemFree(p);
        if (base.empty() || up.size() <= base.size() + 1 || up.compare(0, base.size(), base) != 0 || up[base.size()] != L'\\') continue;
        wchar_t guid[64];
        StringFromGUID2(id, guid, (int)std::size(guid));
        out.push_back(std::wstring(guid) + exe.substr(base.size()));
    }
    out.push_back(exe);
    return out;
}

bool fileInfo(const std::wstring& path, FILETIME& t, uint64_t& size) {
    WIN32_FILE_ATTRIBUTE_DATA a{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &a) || (a.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return false;
    t = a.ftLastWriteTime;
    size = ((uint64_t)a.nFileSizeHigh << 32) | a.nFileSizeLow;
    return true;
}

std::wstring resolveTitle(std::wstring t) {
    // «@файл.dll,-123» и «ms-resource:» — строка из ресурсов программы
    if (!t.empty() && (t[0] == L'@' || t.rfind(L"ms-resource:", 0) == 0)) {
        wchar_t buf[512] = {};
        if (SUCCEEDED(SHLoadIndirectString(t.c_str(), buf, (UINT)std::size(buf), nullptr))) t = buf;
    }
    return t;
}

// Ярлык (IShellLink) → пункт: заголовок, программа, аргументы
bool itemFromLink(IUnknown* obj, JumpItem& item) {
    ComPtr<IShellLinkW> link;
    if (FAILED(obj->QueryInterface(IID_PPV_ARGS(&link)))) return false;
    ComPtr<IPropertyStore> props;
    if (SUCCEEDED(link.As(&props))) {
        PROPVARIANT v;
        PropVariantInit(&v);
        if (SUCCEEDED(props->GetValue(PKEY_AppUserModel_IsDestListSeparator, &v)) && v.vt == VT_BOOL && v.boolVal) item.separator = true;
        PropVariantClear(&v);
        if (SUCCEEDED(props->GetValue(PKEY_Title, &v)) && v.vt == VT_LPWSTR && v.pwszVal) item.title = resolveTitle(v.pwszVal);
        PropVariantClear(&v);
    }
    if (item.separator) return true;
    wchar_t raw[MAX_PATH * 2] = {}, args[2048] = {};
    link->GetPath(raw, (int)std::size(raw), nullptr, SLGP_RAWPATH);
    link->GetArguments(args, (int)std::size(args));
    wchar_t path[MAX_PATH * 2] = {};
    if (raw[0]) ExpandEnvironmentStringsW(raw, path, (DWORD)std::size(path));
    item.path = path;
    item.args = args;
    ComPtr<IShellLinkDataList> flags;
    DWORD f = 0;
    if (SUCCEEDED(link.As(&flags)) && SUCCEEDED(flags->GetFlags(&f))) item.elevated = (f & SLDF_RUNAS_USER) != 0;
    // Без названия или без программы (ярлыки программ из Магазина — по объекту оболочки) — показать нечего
    return !item.title.empty() && !item.path.empty();
}

struct Parsed {
    FILETIME time{};
    uint64_t size = 0;
    std::vector<JumpItem> tasks;
    std::vector<JumpCategory> categories;
};

// Файл CustomDestinations: заголовок (версия, число разделов, 0); раздел — тип 0 (свой: имя, число записей, записи),
// 1 (известный: «Часто используемые»/«Недавние» — номер), 2 (задачи: число записей, записи); запись — CLSID объекта и его
// сохранённые данные; после раздела — 0xBABFFBAB
void parseFile(const std::vector<BYTE>& data, Parsed& out) {
    const size_t size = data.size();
    if (size < 12) return;
    ComPtr<IStream> stream;
    stream.Attach(SHCreateMemStream(data.data(), (UINT)size));
    if (!stream) return;
    auto u32 = [&](size_t p, DWORD& v) {
        if (p + 4 > size) return false;
        memcpy(&v, &data[p], 4);
        return true;
    };
    DWORD categories = 0;
    if (!u32(4, categories)) return;
    size_t pos = 12;
    auto entries = [&](DWORD n, std::vector<JumpItem>& to) {
        for (DWORD i = 0; i < n; ++i) {
            if (pos + 16 > size) return false;
            CLSID cls;
            memcpy(&cls, &data[pos], 16);
            pos += 16;
            if (cls != kShellLink) return false; // длину чужого объекта не узнать — дальше не читаем
            ComPtr<IPersistStream> ps;
            if (FAILED(CoCreateInstance(kShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&ps)))) return false;
            LARGE_INTEGER at{};
            at.QuadPart = (LONGLONG)pos;
            if (FAILED(stream->Seek(at, STREAM_SEEK_SET, nullptr)) || FAILED(ps->Load(stream.Get()))) return false;
            ULARGE_INTEGER now{};
            LARGE_INTEGER zero{};
            stream->Seek(zero, STREAM_SEEK_CUR, &now);
            if (now.QuadPart <= pos || now.QuadPart > size) return false;
            pos = (size_t)now.QuadPart;
            JumpItem item;
            if (to.size() < kMaxItems && itemFromLink(ps.Get(), item)) {
                // Разделители — как у Mac: ни первым, ни два подряд
                if (!item.separator || (!to.empty() && !to.back().separator)) to.push_back(std::move(item));
            }
        }
        while (!to.empty() && to.back().separator) to.pop_back();
        return true;
    };
    for (DWORD c = 0; c < categories && c < kMaxCategories; ++c) {
        DWORD type = 0;
        if (!u32(pos, type)) return;
        pos += 4;
        if (type == 0) {
            if (pos + 2 > size) return;
            WORD len = 0;
            memcpy(&len, &data[pos], 2);
            pos += 2;
            if (pos + (size_t)len * 2 > size) return;
            JumpCategory cat;
            cat.title.assign(reinterpret_cast<const wchar_t*>(&data[pos]), len);
            cat.title = resolveTitle(cat.title);
            pos += (size_t)len * 2;
            DWORD n = 0;
            if (!u32(pos, n)) return;
            pos += 4;
            if (!entries(n, cat.items)) return;
            if (!cat.title.empty() && !cat.items.empty()) out.categories.push_back(std::move(cat));
        } else if (type == 1) {
            pos += 4; // «Часто используемые» / «Недавние» Windows — читаются из AutomaticDestinations
        } else if (type == 2) {
            DWORD n = 0;
            if (!u32(pos, n)) return;
            pos += 4;
            if (!entries(n, out.tasks)) return;
        } else {
            return;
        }
        DWORD footer = 0;
        if (!u32(pos, footer) || footer != kFooter) return;
        pos += 4;
    }
}

std::mutex g_cacheLock;
std::map<std::wstring, Parsed> g_cache; // файл → разобранное (пока не сменилось время или размер)

const Parsed* parsed(const std::wstring& file) {
    FILETIME t{};
    uint64_t size = 0;
    if (!fileInfo(file, t, size) || size > 4 * 1024 * 1024) return nullptr;
    std::lock_guard lock(g_cacheLock);
    auto it = g_cache.find(file);
    if (it != g_cache.end() && CompareFileTime(&it->second.time, &t) == 0 && it->second.size == size) return &it->second;
    Parsed p;
    p.time = t;
    p.size = size;
    HANDLE h = CreateFileW(file.c_str(), GENERIC_READ, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING, 0, nullptr);
    if (h != INVALID_HANDLE_VALUE) {
        std::vector<BYTE> data((size_t)size);
        DWORD got = 0;
        if (ReadFile(h, data.data(), (DWORD)data.size(), &got, nullptr) && got == data.size()) parseFile(data, p);
        CloseHandle(h);
    }
    return &(g_cache[file] = std::move(p));
}

// Свой поток для недавних документов и окно-почтальон в потоке вызова: ответ приходит туда, где спрашивали
StaThread g_worker("jumplist");
constexpr UINT kDeliver = WM_APP + 1;
HWND g_post = nullptr;

LRESULT CALLBACK postProc(HWND h, UINT m, WPARAM w, LPARAM l) {
    if (m == kDeliver) {
        std::unique_ptr<std::function<void()>> fn(reinterpret_cast<std::function<void()>*>(l));
        if (fn && *fn) (*fn)();
        return 0;
    }
    return DefWindowProcW(h, m, w, l);
}

HWND postWindow() {
    if (g_post) return g_post;
    WNDCLASSEXW wc{sizeof(wc)};
    wc.lpfnWndProc = postProc;
    wc.hInstance = GetModuleHandleW(nullptr);
    wc.lpszClassName = L"TahoeShell.JumpLists";
    RegisterClassExW(&wc);
    g_post = CreateWindowExW(0, wc.lpszClassName, L"", 0, 0, 0, 0, 0, HWND_MESSAGE, nullptr, wc.hInstance, nullptr);
    return g_post;
}

std::vector<JumpItem> readRecent(const std::wstring& appId, unsigned count) {
    std::vector<JumpItem> out;
    ComPtr<IApplicationDocumentLists> lists;
    if (FAILED(CoCreateInstance(CLSID_ApplicationDocumentLists, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&lists)))) return out;
    ComPtr<IObjectArray> arr;
    if (FAILED(lists->SetAppID(appId.c_str())) || FAILED(lists->GetList(ADLT_RECENT, count, IID_PPV_ARGS(&arr))) || !arr) return out;
    UINT n = 0;
    arr->GetCount(&n);
    for (UINT i = 0; i < n && out.size() < count; ++i) {
        JumpItem item;
        ComPtr<IShellItem> si;
        ComPtr<IUnknown> any;
        if (SUCCEEDED(arr->GetAt(i, IID_PPV_ARGS(&si)))) {
            PWSTR name = nullptr, path = nullptr;
            if (SUCCEEDED(si->GetDisplayName(SIGDN_NORMALDISPLAY, &name)) && name) item.title = name;
            if (SUCCEEDED(si->GetDisplayName(SIGDN_FILESYSPATH, &path)) && path) item.path = path;
            CoTaskMemFree(name);
            CoTaskMemFree(path);
        } else if (SUCCEEDED(arr->GetAt(i, IID_PPV_ARGS(&any)))) {
            itemFromLink(any.Get(), item);
        }
        // Только то, что лежит на диске (недавние ссылки на удалённые файлы Windows помнит долго)
        if (!item.title.empty() && !item.path.empty() && !item.separator && GetFileAttributesW(item.path.c_str()) != INVALID_FILE_ATTRIBUTES)
            out.push_back(std::move(item));
    }
    return out;
}

} // namespace

std::wstring shortcutAppId(const std::wstring& path) {
    if (path.size() < 5 || _wcsicmp(path.c_str() + path.size() - 4, L".lnk") != 0) return {};
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> file;
    ComPtr<IPropertyStore> props;
    if (FAILED(CoCreateInstance(kShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || FAILED(link.As(&file)) ||
        FAILED(file->Load(path.c_str(), STGM_READ)) || FAILED(link.As(&props)))
        return {};
    PROPVARIANT v;
    PropVariantInit(&v);
    std::wstring id;
    if (SUCCEEDED(props->GetValue(PKEY_AppUserModel_ID, &v)) && v.vt == VT_LPWSTR && v.pwszVal) id = v.pwszVal;
    PropVariantClear(&v);
    return id;
}

std::wstring fileNameFor(const std::wstring& appId) {
    wchar_t name[24];
    swprintf_s(name, L"%016llx", (unsigned long long)crc64(upper(appId)));
    return name;
}

JumpList read(const std::vector<std::wstring>& candidates, const std::wstring& exe) {
    JumpList out;
    const std::wstring dir = recentDir();
    if (dir.empty()) return out;
    std::vector<std::wstring> ids;
    for (const std::wstring& c : candidates)
        if (!c.empty() && std::find(ids.begin(), ids.end(), c) == ids.end()) ids.push_back(c);
    for (const std::wstring& c : implicitIds(exe))
        if (std::find(ids.begin(), ids.end(), c) == ids.end()) ids.push_back(c);
    bool haveTasks = false;
    for (const std::wstring& id : ids) {
        const std::wstring name = fileNameFor(id);
        if (!haveTasks) {
            if (const Parsed* p = parsed(dir + L"\\CustomDestinations\\" + name + L".customDestinations-ms")) {
                std::lock_guard lock(g_cacheLock);
                out.tasks = p->tasks;
                out.categories = p->categories;
                haveTasks = true;
            }
        }
        if (out.recentAppId.empty() && GetFileAttributesW((dir + L"\\AutomaticDestinations\\" + name + L".automaticDestinations-ms").c_str()) !=
                                           INVALID_FILE_ATTRIBUTES)
            out.recentAppId = id;
        if (haveTasks && !out.recentAppId.empty()) break;
    }
    return out;
}

void recentItems(const std::wstring& appId, unsigned count, std::function<void(std::vector<JumpItem>)> done) {
    HWND post = postWindow();
    g_worker.start();
    g_worker.post([appId, count, done = std::move(done), post] {
        auto items = std::make_shared<std::vector<JumpItem>>(readRecent(appId, count));
        auto* fn = new std::function<void()>([done, items] { done(std::move(*items)); });
        if (!post || !PostMessageW(post, kDeliver, 0, reinterpret_cast<LPARAM>(fn))) delete fn;
    });
}

void launch(const JumpItem& item, const std::wstring& opener) {
    if (item.path.empty()) return;
    if (item.elevated) {
        // Как задача панели задач: запрос прав администратора (окно UAC) — в фоновом потоке, оболочка его не ждёт
        g_worker.start();
        g_worker.post([item] {
            SHELLEXECUTEINFOW sei{sizeof(sei)};
            sei.fMask = SEE_MASK_NOASYNC | SEE_MASK_FLAG_NO_UI;
            sei.lpVerb = L"runas";
            sei.lpFile = item.path.c_str();
            sei.lpParameters = item.args.empty() ? nullptr : item.args.c_str();
            sei.nShow = SW_SHOWNORMAL;
            if (!ShellExecuteExW(&sei)) TLOG("jumplist: elevated task failed (%lu)", GetLastError());
        });
        return;
    }
    if (!opener.empty() && item.args.empty()) {
        launchApp(opener, L"\"" + item.path + L"\"");
        return;
    }
    launchApp(item.path, item.args);
}

void shutdown() {
    g_worker.stop();
    if (g_post) DestroyWindow(g_post);
    g_post = nullptr;
}

} // namespace tahoe::jumplist
