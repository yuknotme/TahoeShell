// Модель папки Finder (finder/FolderModel.h): обход, порядок строк, слежение — в фоне
#include "finder/FolderModel.h"
#include "platform/FileTags.h"
#include "platform/LocalPreview.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "finder/ThumbService.h"

#include <condition_variable>
#include <deque>
#include <dbt.h>
#include <map>
#include <propvarutil.h>
#include <set>
#include <shlwapi.h>
#include <thread>

namespace tahoe::finder {

namespace {

std::wstring lower(std::wstring s) {
    if (!s.empty()) CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}

// ───────────── типы файлов: название, скрывать ли расширение (как Проводник) ─────────────

struct ExtInfo {
    bool registered = false;  // тип зарегистрирован (у Проводника его расширение прячется, если так настроено)
    bool neverShow = false;   // NeverShowExt (.lnk, .url) — без расширения всегда
    bool alwaysShow = false;  // AlwaysShowExt
    std::wstring typeName;
};

struct ExtCache {
    std::mutex m;
    std::map<std::wstring, ExtInfo> map;
};
ExtCache& extCache() {
    static ExtCache* c = new ExtCache; // на весь процесс; брошенный поток обхода может дожить до выхода
    return *c;
}

ExtInfo extInfo(const std::wstring& ext) {
    {
        std::lock_guard lock(extCache().m);
        auto it = extCache().map.find(ext);
        if (it != extCache().map.end()) return it->second;
    }
    ExtInfo info;
    if (!ext.empty()) {
        HKEY k = nullptr;
        if (RegOpenKeyExW(HKEY_CLASSES_ROOT, ext.c_str(), 0, KEY_READ, &k) == ERROR_SUCCESS) {
            info.registered = true;
            wchar_t progId[256]{};
            DWORD cb = sizeof(progId);
            if (RegQueryValueExW(k, nullptr, nullptr, nullptr, (BYTE*)progId, &cb) == ERROR_SUCCESS && progId[0]) {
                HKEY pk = nullptr;
                if (RegOpenKeyExW(HKEY_CLASSES_ROOT, progId, 0, KEY_READ, &pk) == ERROR_SUCCESS) {
                    info.neverShow = RegQueryValueExW(pk, L"NeverShowExt", nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
                    info.alwaysShow = RegQueryValueExW(pk, L"AlwaysShowExt", nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS;
                    RegCloseKey(pk);
                }
            }
            RegCloseKey(k);
        }
    }
    // Название типа — без чтения файла («такой файл» по расширению), на языке Windows, как у Проводника
    SHFILEINFOW sfi{};
    const std::wstring probe = L"file" + ext;
    if (SHGetFileInfoW(probe.c_str(), FILE_ATTRIBUTE_NORMAL, &sfi, sizeof(sfi), SHGFI_USEFILEATTRIBUTES | SHGFI_TYPENAME))
        info.typeName = sfi.szTypeName;
    std::lock_guard lock(extCache().m);
    if(extCache().map.size()>=512) extCache().map.clear();
    extCache().map[ext] = info;
    return info;
}

// Значок папки Mac для папки Windows (как appleicons::folderKind, но пути известных папок — один раз на обход)
struct KnownKinds {
    std::vector<std::pair<std::wstring, const char*>> paths;
    KnownKinds() {
        static const std::pair<const KNOWNFOLDERID*, const char*> kKnown[] = {
            {&FOLDERID_Downloads, "downloads"}, {&FOLDERID_Documents, "documents"}, {&FOLDERID_Desktop, "desktop"}, {&FOLDERID_Profile, "home"}};
        for (const auto& [id, kind] : kKnown) {
            PWSTR p = nullptr;
            if (SUCCEEDED(SHGetKnownFolderPath(*id, 0, nullptr, &p))) paths.emplace_back(normalizeFolder(p), kind);
            CoTaskMemFree(p);
        }
    }
    const char* kindOf(const std::wstring& path) const {
        for (const auto& [p, k] : paths)
            if (_wcsicmp(p.c_str(), path.c_str()) == 0) return k;
        return "folder";
    }
};

std::wstring knownPath(const KNOWNFOLDERID& id) {
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &p))) out = normalizeFolder(p);
    CoTaskMemFree(p);
    return out;
}

constexpr DWORD kCloudOnly = FILE_ATTRIBUTE_OFFLINE | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS;

// Обычная папка на диске — быстрым путём (FindExInfoBasic без коротких имён, большими порциями)
constexpr std::wstring_view tagPrefix=L"tahoe:tag:";
bool tagQuery(const std::wstring& folder) {
    return folder.size()==tagPrefix.size()+1 && folder.starts_with(tagPrefix) && folder.back()>=L'0' && folder.back()<=L'8';
}
void collectPaths(Listing& list,const EnumOptions& o,const filetags::Records& tags,const ListingInbox::Ticket& ticket) {
    const bool tagged=tagQuery(list.folder);
    list.fileSystem=false;list.collection=true;
    const size_t index=tagged?list.folder.back()-L'0':0;
    list.title=lang::tr(tagged?filetags::palette[index].label:L"Недавние");
    std::vector<std::wstring> paths;
    if(tagged) {
        for(const auto& r:tags) if((r.mask & (1u<<index)) && ticket.current() && filetags::identity(r.path)==r.key) paths.push_back(r.path);
    } else paths=o.visited;
    for(const auto& path:paths) {
        if(!ticket.current()) return;
        if(!preview::fixedDisk(path)) continue;
        WIN32_FILE_ATTRIBUTE_DATA info{};
        if(!GetFileAttributesExW(path.c_str(),GetFileExInfoStandard,&info)) continue;
        Item item;
        item.path=path;
        item.name=leafOf(path);
        item.attrs=info.dwFileAttributes;
        if(!o.hidden && ((item.attrs&FILE_ATTRIBUTE_HIDDEN) || item.name.starts_with(L"."))) continue;
        item.folder=(item.attrs&FILE_ATTRIBUTE_DIRECTORY)!=0;
        item.modified=info.ftLastWriteTime;
        item.created=info.ftCreationTime;
        item.size=item.folder?0:((uint64_t(info.nFileSizeHigh)<<32)|info.nFileSizeLow);
        list.items.push_back(std::move(item));
    }
}
void assignTags(Listing& list,const filetags::Records& tags,const ListingInbox::Ticket& ticket) {
    if(tags.empty()) return;
    std::unordered_map<std::wstring,const filetags::Record*> index;
    for(const auto& r:tags) index[lower(r.path)]=&r;
    for(auto& item:list.items) {
        if(!ticket.current()) return;
        auto it=index.find(lower(item.path));
        if(it!=index.end() && filetags::identity(item.path)==it->second->key) item.tags=it->second->mask;
    }
}
constexpr size_t kMaxRows=100000;
constexpr size_t kPathBudget=16u*1024*1024;
HRESULT enumFileSystem(const std::wstring& folder, std::vector<Item>& out, const ListingInbox::Ticket& ticket, bool& truncated,bool hidden) {
    if(folder.empty()) return E_INVALIDARG;
    size_t chars=0;
    std::wstring pattern = folder;
    if (pattern.back() != L'\\') pattern += L'\\';
    const std::wstring base = pattern;
    pattern += L'*';
    WIN32_FIND_DATAW fd{};
    HANDLE h = FindFirstFileExW(pattern.c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) {
        const DWORD e = GetLastError();
        return e == ERROR_FILE_NOT_FOUND ? S_OK : HRESULT_FROM_WIN32(e);
    }
    do {
        if(!ticket.current()) {FindClose(h);return E_ABORT;}
        if(out.size()>=kMaxRows || chars>=kPathBudget) {truncated=true;FindClose(h);return S_OK;}
        if (fd.cFileName[0] == L'.' && (!fd.cFileName[1] || (fd.cFileName[1] == L'.' && !fd.cFileName[2]))) continue;
        // Скрытые не показываем (desktop.ini, thumbs.db — скрытые и системные), как Finder и Проводник по умолчанию; имена с
        // точки (.git, .vscode) — тоже, как Finder (у Проводника они видны: это не атрибут, а соглашение Unix)
        if (!hidden && ((fd.dwFileAttributes & FILE_ATTRIBUTE_HIDDEN) || fd.cFileName[0] == L'.')) continue;
        Item it;
        it.name = fd.cFileName;
        it.path = base + it.name;
        chars+=it.path.size()+it.name.size();
        it.attrs = fd.dwFileAttributes;
        it.folder = (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) != 0;
        it.size = it.folder ? 0 : ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        it.modified = fd.ftLastWriteTime;
        it.created = fd.ftCreationTime;
        out.push_back(std::move(it));
    } while (FindNextFileW(h, &fd));
    DWORD last=GetLastError();
    FindClose(h);
    return last==ERROR_NO_MORE_FILES?S_OK:HRESULT_FROM_WIN32(last);
}

// Папка оболочки (виртуальная: «::{CLSID}», «shell:…») — через IShellItem
HRESULT enumShell(const std::wstring& folder, std::vector<Item>& out, std::wstring& title, const ListingInbox::Ticket& ticket, bool& truncated) {
    size_t chars=0;
    ComPtr<IShellItem> root;
    HRESULT hr = folder==L"tahoe:network" ? SHGetKnownFolderItem(FOLDERID_NetworkFolder,KF_FLAG_DEFAULT,nullptr,IID_PPV_ARGS(&root)) :
        SHCreateItemFromParsingName(folder.c_str(), nullptr, IID_PPV_ARGS(&root));
    if (FAILED(hr)) return hr;
    PWSTR dn = nullptr;
    if (SUCCEEDED(root->GetDisplayName(SIGDN_NORMALDISPLAY, &dn))) title = dn;
    CoTaskMemFree(dn);
    ComPtr<IEnumShellItems> en;
    hr = root->BindToHandler(nullptr, BHID_EnumItems, IID_PPV_ARGS(&en));
    if (FAILED(hr)) return hr;
    ComPtr<IShellItem> child;
    while ((hr=en->Next(1, &child, nullptr)) == S_OK) {
        if(!ticket.current()) return E_ABORT;
        if(out.size()>=kMaxRows || chars>=kPathBudget) {truncated=true;return S_OK;}
        Item it;
        PWSTR s = nullptr;
        if (SUCCEEDED(child->GetDisplayName(SIGDN_NORMALDISPLAY, &s))) it.name = it.display = s;
        CoTaskMemFree(s);
        s = nullptr;
        if (SUCCEEDED(child->GetDisplayName(SIGDN_FILESYSPATH, &s)) || SUCCEEDED(child->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &s)))
            it.path = s;
        CoTaskMemFree(s);
        SFGAOF a = 0;
        child->GetAttributes(SFGAO_FOLDER | SFGAO_STREAM | SFGAO_HIDDEN, &a);
        // Архив (.zip) у оболочки — и папка, и поток: для Finder это файл (открывается программой)
        it.folder = (a & SFGAO_FOLDER) && !(a & SFGAO_STREAM);
        if (a & SFGAO_HIDDEN) {
            child.Reset();
            continue;
        }
        ComPtr<IShellItem2> c2;
        if (SUCCEEDED(child.As(&c2))) {
            c2->GetFileTime(PKEY_DateModified, &it.modified);
            c2->GetFileTime(PKEY_DateCreated, &it.created);
            ULONGLONG size = 0;
            if (!it.folder && SUCCEEDED(c2->GetUInt64(PKEY_Size, &size))) it.size = size;
            PWSTR kind = nullptr;
            if (!it.folder && SUCCEEDED(c2->GetString(PKEY_ItemTypeText, &kind))) it.kind = kind;
            CoTaskMemFree(kind);
        }
        if (it.folder) it.attrs |= FILE_ATTRIBUTE_DIRECTORY;
        chars+=it.path.size()+it.name.size();
        if (!it.name.empty() && !it.path.empty()) out.push_back(std::move(it));
        child.Reset();
    }
    return FAILED(hr)?hr:S_OK;
}

void finishItems(std::vector<Item>& items, bool showExt, const KnownKinds& known, const ListingInbox::Ticket& ticket) {
    const std::wstring folderKindText = lang::tr(L"Папка");
    for (Item& it : items) {
        if(!ticket.current()) return;
        if (it.folder) {
            it.kind = folderKindText;
            it.folderKind = known.kindOf(it.path);
            // Папка со своим именем на языке Windows (desktop.ini: «Документы» вместо Documents) — помечена «только чтение»
            // или «системная»; имя — как его показывает Проводник
            if (it.display.empty() && (it.attrs & (FILE_ATTRIBUTE_READONLY | FILE_ATTRIBUTE_SYSTEM)) && isFileSystemPath(it.path)) {
                SHFILEINFOW sfi{};
                if (SHGetFileInfoW(it.path.c_str(), 0, &sfi, sizeof(sfi), SHGFI_DISPLAYNAME) && sfi.szDisplayName[0])
                    it.display = sfi.szDisplayName;
            }
            if (it.display.empty()) it.display = it.name;
            continue;
        }
        const size_t dot = it.name.find_last_of(L'.');
        if (dot != std::wstring::npos && dot > 0) it.ext = lower(it.name.substr(dot));
        const ExtInfo info = extInfo(it.ext);
        if (it.kind.empty()) it.kind = info.typeName;
        if (it.display.empty()) {
            // Расширение — как у Проводника: по его настройке «Расширения имён файлов»; у ярлыков — никогда
            const bool hide = !it.ext.empty() && (info.neverShow || (!showExt && info.registered && !info.alwaysShow));
            it.display = hide ? it.name.substr(0, dot) : it.name;
        }
        it.link = it.ext == L".lnk";
        // Свой значок у каждого файла — только у тех, где он и правда свой, и не у файла «только в облаке» (чтение значка
        // скачало бы его)
        it.ownIcon = (it.ext == L".exe" || it.ext == L".lnk" || it.ext == L".ico" || it.ext == L".url") && !(it.attrs & kCloudOnly) &&
                     isFileSystemPath(it.path);
    }
}

int compareItems(const Item& a, const Item& b, SortKey key) {
    auto byName = [&] { return StrCmpLogicalW(a.display.c_str(), b.display.c_str()); };
    switch (key) {
    case SortKey::Name: return byName();
    case SortKey::Date: {
        const LONG c = CompareFileTime(&a.modified, &b.modified);
        return c ? c : byName();
    }
    case SortKey::Size: {
        // У папок размера нет — они «меньше» любого файла (по убыванию — в конце, как у Finder)
        const int64_t sa = a.folder ? -1 : (int64_t)a.size, sb = b.folder ? -1 : (int64_t)b.size;
        return sa < sb ? -1 : sa > sb ? 1 : byName();
    }
    case SortKey::Kind: {
        const int c = StrCmpLogicalW(a.kind.c_str(), b.kind.c_str());
        return c ? c : byName();
    }
    }
    return 0;
}

} // namespace

// ───────────── пути ─────────────

bool isFileSystemPath(const std::wstring& p) {
    if (p.size() >= 2 && p[1] == L':' && iswalpha(p[0])) return true;
    return p.size() > 2 && p[0] == L'\\' && p[1] == L'\\' && p[2] != L'?';
}

std::wstring normalizeFolder(std::wstring p) {
    if (p.size() == 2 && p[1] == L':') p += L'\\';
    while (p.size() > 3 && (p.back() == L'\\' || p.back() == L'/')) p.pop_back();
    return p;
}

std::wstring parentOf(const std::wstring& p0) {
    const std::wstring p = normalizeFolder(p0);
    if (!isFileSystemPath(p)) return {};
    if (p.size() <= 3 && p[1] == L':') return {}; // корень диска
    const size_t slash = p.find_last_of(L'\\');
    if (slash == std::wstring::npos) return {};
    // «\\server\share» — выше нечего
    if (p[0] == L'\\' && std::count(p.begin(), p.end(), L'\\') <= 3) return {};
    std::wstring up = p.substr(0, slash);
    return normalizeFolder(up);
}

std::wstring leafOf(const std::wstring& p0) {
    const std::wstring p = normalizeFolder(p0);
    if (p.size() == 3 && p[1] == L':') return p.substr(0, 2);
    const size_t slash = p.find_last_of(L'\\');
    return slash == std::wstring::npos ? p : p.substr(slash + 1);
}

bool samePath(const std::wstring& a, const std::wstring& b) { return _wcsicmp(normalizeFolder(a).c_str(), normalizeFolder(b).c_str()) == 0; }

bool defaultAscending(SortKey key) { return key == SortKey::Name || key == SortKey::Kind; }

// ───────────── обход ─────────────

void enumerateAsync(SerialJobs& jobs, ListingInbox::Ticket ticket, uint64_t generation, const std::wstring& folder0, const EnumOptions& o) {
    const std::wstring folder = normalizeFolder(folder0);
    const uint64_t epoch = typeIconEpoch(); // в потоке окон: обход, начатый до ThumbService::releaseAll, ключей не займёт
    if(!jobs.submit([ticket, generation, folder, o, epoch] {
        if(!ticket.current()) return;
        LARGE_INTEGER f, t0, t1;
        QueryPerformanceFrequency(&f);
        QueryPerformanceCounter(&t0);
        auto list = std::make_shared<Listing>();
        list->generation = generation;
        list->folder = folder;
        list->fileSystem = isFileSystemPath(folder);
        filetags::Records tags;
        if(!o.storage.empty()) filetags::read(o.storage,tags);
        if(tagQuery(folder) || folder==L"tahoe:recent") collectPaths(*list,o,tags,ticket);
        else if (list->fileSystem) {
            list->error = enumFileSystem(folder, list->items, ticket, list->truncated,o.hidden);
            // Рабочий стол у Windows — своя папка и общая (Public Desktop): Проводник показывает обе вместе
            if(!ticket.current()) return;
            if (!list->truncated && samePath(folder, knownPath(FOLDERID_Desktop))) {
                const std::wstring pub = knownPath(FOLDERID_PublicDesktop);
                std::vector<Item> more;
                if (!pub.empty() && SUCCEEDED(enumFileSystem(pub, more, ticket, list->truncated,o.hidden))) {
                    std::set<std::wstring> have;
                    for (const Item& it : list->items) have.insert(lower(it.name));
                    for (Item& it : more)
                        if (have.insert(lower(it.name)).second) list->items.push_back(std::move(it));
                }
            }
            SHFILEINFOW sfi{};
            if (SHGetFileInfoW(folder.c_str(), 0, &sfi, sizeof(sfi), SHGFI_DISPLAYNAME) && sfi.szDisplayName[0]) list->title = sfi.szDisplayName;
        } else {
            list->error = enumShell(folder, list->items, list->title, ticket, list->truncated);
        }
        if (list->title.empty()) list->title = leafOf(folder);
        SHELLSTATEW ss{};
        SHGetSetSettings(&ss, SSF_SHOWEXTENSIONS, FALSE);
        finishItems(list->items, ss.fShowExtensions != 0, KnownKinds(),ticket);
        if(!ticket.current()) return;
        if(list->collection) {
            std::unordered_map<std::wstring,int> duplicates;
            for(auto& item:list->items) ++duplicates[lower(item.display)];
            for(auto& item:list->items) if(duplicates[lower(item.display)]>1)
                item.display+=L"  —  "+leafOf(parentOf(item.path));
        }
        assignTags(*list,tags,ticket);
        if (!o.lightweight && ticket.current()) prepareTypeIcons(list->items, o.iconPx, o.folderColor, list->icons, epoch);
        QueryPerformanceCounter(&t1);
        list->ms = double(t1.QuadPart - t0.QuadPart) * 1000.0 / double(f.QuadPart);
        ticket.send(std::move(list));
    })) {
        auto result=std::make_shared<Listing>();
        result->generation=generation;result->folder=folder;result->error=E_OUTOFMEMORY;
        ticket.send(std::move(result));
    }
}

void buildViewAsync(SerialJobs& jobs, ViewInbox::Ticket ticket, uint64_t serial, std::shared_ptr<const Listing> list, SortKey key, bool ascending, std::wstring query) {
    jobs.submit([=] {
        if(!ticket.current()) return;
        auto v = std::make_shared<View>();
        v->list = list;
        v->key = key;
        v->ascending = ascending;
        v->query = query;
        v->serial = serial;
        if (list) {
            // Поиск — подстрока имени без учёта регистра
            const std::wstring q = lower(query);
            v->order.reserve(list->items.size());
            for (uint32_t i = 0; i < (uint32_t)list->items.size(); ++i) {
                if((i&255)==0 && !ticket.current()) return;
                if(q.empty() || lower(list->items[i].display).find(q)!=std::wstring::npos || lower(list->items[i].name).find(q)!=std::wstring::npos)
                    v->order.push_back(i);
            }
            const auto& items = list->items;
            if(list->folder!=L"tahoe:recent" || key!=SortKey::Name || !ascending)
                std::stable_sort(v->order.begin(), v->order.end(), [&](uint32_t a, uint32_t b) {
                const int c = compareItems(items[a], items[b], key); // равные по ключу — по имени
                return ascending ? c < 0 : c > 0;
            });
            if(!ticket.current()) return;
            v->keys.reserve(v->order.size());
            v->rowOfKey.reserve(v->order.size());
            for (uint32_t r = 0; r < (uint32_t)v->order.size(); ++r) {
                const auto& item=items[v->order[r]];
                auto unique=lower(list->collection || !list->fileSystem?item.path:item.name);
                if(v->rowOfKey.contains(unique)) unique+=L"\n"+item.path;
                v->keys.push_back(std::move(unique));
                v->rowOfKey.emplace(v->keys.back(), r);
            }
        }
        ticket.send(std::move(v));
    });
}

// ───────────── слежение ─────────────

struct FolderWatcher::State {
    HANDLE stop = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    HANDLE closed = CreateEventW(nullptr, TRUE, FALSE, nullptr); // дескриптор папки закрыт (поток наблюдения кончился)
    std::atomic<HANDLE> dir{nullptr};
    std::atomic<bool> posted=false;
    ~State() {
        if (stop) CloseHandle(stop);
        if (closed) CloseHandle(closed);
    }
};

void FolderWatcher::start(HWND target, const std::wstring& folder, WPARAM token) {
    stop();
    if (!isFileSystemPath(folder)) return;
    token_ = token;
    state_ = std::make_shared<State>();
    if(!state_->stop || !state_->closed) {state_.reset();return;}
    if(!watch_.submit([st = state_, target, folder, token] {
        if(WaitForSingleObject(st->stop,0)!=WAIT_TIMEOUT) {SetEvent(st->closed);return;}
        HANDLE dir = CreateFileW(folder.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr,
                                 OPEN_EXISTING, FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
        if (dir == INVALID_HANDLE_VALUE) {
            TLOG("finder: watch failed %lu",GetLastError());
            SetEvent(st->closed);
            return;
        }
        st->dir = dir;
        // Флешку извлекают — Windows спросит у окна (DBT_DEVICEQUERYREMOVE), и окно отпустит папку (FolderWatcher::stop)
        DEV_BROADCAST_HANDLE dbh{};
        dbh.dbch_size = sizeof(dbh);
        dbh.dbch_devicetype = DBT_DEVTYP_HANDLE;
        dbh.dbch_handle = dir;
        HDEVNOTIFY dn = RegisterDeviceNotificationW(target, &dbh, DEVICE_NOTIFY_WINDOW_HANDLE);
        OVERLAPPED ov{};
        ov.hEvent = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        alignas(DWORD) static thread_local BYTE buf[32 * 1024];
        while(ov.hEvent && WaitForSingleObject(st->stop,0)==WAIT_TIMEOUT) {
            ResetEvent(ov.hEvent);
            if (!ReadDirectoryChangesW(dir, buf, sizeof(buf), FALSE,
                                       FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_DIR_NAME | FILE_NOTIFY_CHANGE_SIZE |
                                           FILE_NOTIFY_CHANGE_LAST_WRITE | FILE_NOTIFY_CHANGE_ATTRIBUTES,
                                       nullptr, &ov, nullptr))
                break;
            HANDLE wait[2] = {ov.hEvent, st->stop};
            const DWORD w = WaitForMultipleObjects(2, wait, FALSE, INFINITE);
            if (w != WAIT_OBJECT_0) {
                CancelIoEx(dir, &ov);
                DWORD n = 0;
                GetOverlappedResult(dir, &ov, &n, TRUE);
                break;
            }
            DWORD n = 0;
            if (!GetOverlappedResult(dir, &ov, &n, FALSE)) break; // папку удалили или том ушёл
            // Что именно изменилось, не разбираем: окно перечитает папку целиком (n == 0 — переполнение — тоже)
            if(!st->posted.exchange(true) && !PostMessageW(target,WM_FINDER_CHANGED,token,0)) st->posted=false;
        }
        // Сначала — папку (окно ждёт этого, пока Windows спрашивает про извлечение тома), потом — подписку
        st->dir = nullptr;
        CloseHandle(dir);
        if(ov.hEvent) CloseHandle(ov.hEvent);
        SetEvent(st->closed);
        if (dn) UnregisterDeviceNotification(dn);
    })) state_.reset();
}

void FolderWatcher::stop(DWORD waitMs) {
    if (!state_) return;
    SetEvent(state_->stop);
    watch_.cancelPending();
    // Извлечение тома: Windows проверит открытые дескрипторы сразу после ответа окна — дождаться, пока поток их закроет
    if (waitMs) WaitForSingleObject(state_->closed, waitMs);
    state_.reset();
}

bool FolderWatcher::watching() const {
    return state_ && WaitForSingleObject(state_->closed,0)==WAIT_TIMEOUT;
}
bool FolderWatcher::acknowledge(WPARAM token) {
    return state_ && token==token_ && state_->posted.exchange(false);
}
bool FolderWatcher::owns(HANDLE h) const { return state_ && h && state_->dir.load() == h; }

// ───────────── тексты столбцов ─────────────

namespace {

bool localTime(const FILETIME& ft, SYSTEMTIME& st) {
    if (ft.dwHighDateTime == 0 && ft.dwLowDateTime == 0) return false;
    FILETIME local{};
    return FileTimeToLocalFileTime(&ft, &local) && FileTimeToSystemTime(&local, &st);
}

std::wstring timeOf(const SYSTEMTIME& st) {
    wchar_t buf[64]{};
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, buf, 64);
    return buf;
}

uint64_t dayNumber(const SYSTEMTIME& s) {
    SYSTEMTIME d = s;
    d.wHour = d.wMinute = d.wSecond = d.wMilliseconds = 0;
    FILETIME f{};
    SystemTimeToFileTime(&d, &f);
    return (((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime) / 864000000000ull;
}

} // namespace

std::wstring dateText(const FILETIME& ft) {
    SYSTEMTIME st{}, now{};
    if (!localTime(ft, st)) return L"--";
    GetLocalTime(&now);
    const uint64_t a = dayNumber(st), b = dayNumber(now);
    if (a == b) return lang::trf(L"Сегодня, {0}", {timeOf(st)});
    if (a + 1 == b) return lang::trf(L"Вчера, {0}", {timeOf(st)});
    // [A] Finder: «3 дек. 2026 г., 14:03» / «3 Dec 2026 at 14:03»
    static const wchar_t* kRu[12] = {L"янв.", L"февр.", L"мар.", L"апр.", L"мая", L"июн.", L"июл.", L"авг.", L"сент.", L"окт.", L"нояб.", L"дек."};
    static const wchar_t* kEn[12] = {L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun", L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec"};
    const int m = std::clamp((int)st.wMonth, 1, 12) - 1;
    if (lang::en()) return std::to_wstring(st.wDay) + L" " + kEn[m] + L" " + std::to_wstring(st.wYear) + L" at " + timeOf(st);
    return std::to_wstring(st.wDay) + L" " + kRu[m] + L" " + std::to_wstring(st.wYear) + L" г., " + timeOf(st);
}

std::wstring sizeText(const Item& it) {
    if (it.folder) return L"--";
    // Как Finder — десятичными единицами: «12 КБ», «1,2 МБ», «3,45 ГБ»
    const uint64_t b = it.size;
    if (b == 0) return lang::tr(L"Ноль байт");
    if (b < 1000) return lang::trf(L"{0} байт", {std::to_wstring(b)});
    const std::wstring units[] = {lang::tr(L"КБ"), lang::tr(L"МБ"), lang::tr(L"ГБ"), lang::tr(L"ТБ")};
    double v = b / 1000.0;
    int u = 0;
    while (v >= 999.5 && u < 3) {
        v /= 1000;
        ++u;
    }
    return lang::number(v, u == 0 ? 0 : u == 1 ? 1 : 2) + L" " + units[u];
}

} // namespace tahoe::finder
