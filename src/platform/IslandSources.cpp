#include "platform/IslandSources.h"
#include "core/Log.h"

#include <shlobj.h>
#include <tlhelp32.h>

namespace tahoe {

namespace {

uint64_t fileSize(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d) || (d.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY)) return 0;
    return ((uint64_t)d.nFileSizeHigh << 32) | d.nFileSizeLow;
}

// Когда файл последний раз записан, мс назад (нет файла — очень давно)
ULONGLONG writtenAgoMs(const std::wstring& path) {
    WIN32_FILE_ATTRIBUTE_DATA d{};
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &d)) return ~0ull;
    FILETIME now;
    GetSystemTimeAsFileTime(&now);
    const ULONGLONG a = ((ULONGLONG)now.dwHighDateTime << 32) | now.dwLowDateTime, b = ((ULONGLONG)d.ftLastWriteTime.dwHighDateTime << 32) | d.ftLastWriteTime.dwLowDateTime;
    return a > b ? (a - b) / 10000 : 0;
}

} // namespace

// Временные файлы загрузки: браузеры (Chrome, Edge, Яндекс — .crdownload; Firefox, Zen — .part; Opera — .opdownload),
// менеджеры загрузок (.download, .partial). [M] .tmp — нет: его в «Загрузках» оставляют и другие программы, и в острове
// висели загрузки, которых никто не ставил
bool DownloadWatcher::tempName(const std::wstring& name, size_t* cut) {
    static const wchar_t* exts[] = {L".crdownload", L".part", L".partial", L".download", L".opdownload"};
    const std::wstring lower = toLower(name);
    for (const wchar_t* e : exts) {
        const size_t n = wcslen(e);
        if (lower.size() > n && lower.compare(lower.size() - n, n, e) == 0) {
            if (cut) *cut = lower.size() - n;
            return true;
        }
    }
    return false;
}

std::wstring DownloadWatcher::folder() {
    PWSTR p = nullptr;
    std::wstring out;
    if (SUCCEEDED(SHGetKnownFolderPath(FOLDERID_Downloads, 0, nullptr, &p))) out = p;
    CoTaskMemFree(p);
    return out;
}

void DownloadWatcher::start(HWND notify) {
    notify_ = notify;
    dir_ = folder();
    if (dir_.empty()) return;
    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    thread_ = std::thread([this] { worker(); });
}

void DownloadWatcher::stop() {
    if (stop_) SetEvent(stop_);
    if (thread_.joinable()) thread_.join();
    if (stop_) CloseHandle(stop_);
    stop_ = nullptr;
}

std::vector<DownloadItem> DownloadWatcher::take() {
    std::lock_guard lock(mutex_);
    posted_ = false;
    return std::move(out_);
}

void DownloadWatcher::publish(const DownloadItem& item) {
    std::lock_guard lock(mutex_);
    // Одна загрузка — одна строка: свежее состояние заменяет прежнее
    auto it = std::find_if(out_.begin(), out_.end(), [&](const DownloadItem& d) { return d.key == item.key; });
    if (it != out_.end()) *it = item;
    else out_.push_back(item);
    if (!posted_ && notify_) {
        posted_ = true;
        PostMessageW(notify_, WM_APP_DOWNLOAD, 0, 0);
    }
}

void DownloadWatcher::onChange(DWORD action, const std::wstring& name) {
    // Только запомнить переименования (старое → новое имя): кто чем стал, решит rescan по списку временных файлов
    if (name.find(L'\\') != std::wstring::npos) return; // только сама папка
    const std::wstring full = toLower(dir_ + L"\\" + name);
    if (action == FILE_ACTION_RENAMED_OLD_NAME) {
        renamedFrom_ = full;
    } else if (action == FILE_ACTION_RENAMED_NEW_NAME) {
        if (!renamedFrom_.empty()) renames_[renamedFrom_] = full;
        renamedFrom_.clear();
    }
}

void DownloadWatcher::rescan(bool initial) {
    const ULONGLONG now = GetTickCount64();
    // Временные файлы сейчас
    std::map<std::wstring, std::wstring> current; // путь строчными → настоящее имя файла
    WIN32_FIND_DATAW fd{};
    HANDLE find = FindFirstFileExW((dir_ + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (find != INVALID_HANDLE_VALUE) {
        do {
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
            if (tempName(fd.cFileName)) current[toLower(dir_ + L"\\" + fd.cFileName)] = fd.cFileName;
        } while (FindNextFileW(find, &fd));
        FindClose(find);
    }
    auto nameOf = [](const std::wstring& file) {
        size_t cut = 0;
        std::wstring n = tempName(file, &cut) ? file.substr(0, cut) : file;
        if (toLower(n).rfind(L"unconfirmed ", 0) == 0) n.clear(); // Chrome: имя ещё неизвестно
        return n;
    };
    // Пропавшие: переименованы в другой временный (та же загрузка — переезжает), в настоящий или в пустоту
    std::map<std::wstring, Track> next;
    for (auto& [path, track] : known_) {
        if (current.count(path)) continue;
        auto ren = renames_.find(path);
        if (ren != renames_.end() && current.count(ren->second)) {
            next[ren->second] = std::move(track); // «Unconfirmed 123.crdownload» → «Имя.exe.crdownload»
            continue;
        }
        DownloadItem d = track.item;
        std::wstring final_;
        if (ren != renames_.end() && !tempName(ren->second)) final_ = ren->second; // переименован в настоящий
        else if (!d.name.empty()) final_ = toLower(dir_ + L"\\" + d.name);
        // Готово, если настоящий файл не пустой и записан при этой загрузке (Firefox заранее кладёт пустой; отменённая
        // Firefox-загрузка свой пустой убирает)
        const ULONGLONG since = now - track.firstSeen + 5000;
        if (!final_.empty() && fileSize(final_) > 0 && writtenAgoMs(final_) <= since) {
            d.done = true;
            d.path = final_;
            d.bytes = fileSize(final_);
            // Имя — как на диске (с заглавными)
            WIN32_FIND_DATAW f{};
            HANDLE h = FindFirstFileW(final_.c_str(), &f);
            if (h != INVALID_HANDLE_VALUE) {
                d.name = f.cFileName;
                d.path = dir_ + L"\\" + f.cFileName;
                FindClose(h);
            }
        } else {
            d.gone = true;
        }
        if (d.changedAt) publish(d); // хвост, что так и не рос при нас, — молча
    }
    // Есть сейчас: новые и выросшие
    for (const auto& [path, file] : current) {
        Track t;
        bool fresh = false; // увидели впервые (сравнивать время нельзя: у GetTickCount64 шаг ~16 мс, два прочтения — один тик)
        if (auto it = known_.find(path); it != known_.end()) t = std::move(it->second);
        else if (auto moved = next.find(path); moved != next.end()) t = std::move(moved->second);
        else {
            t.item.key = path;
            t.firstSeen = now;
            fresh = true;
        }
        DownloadItem& d = t.item;
        const std::wstring name = nameOf(file);
        const bool renamed = !name.empty() && name != d.name && !initial; // имя узнали (Chrome: «Unconfirmed 123» → настоящее) — сразу
        if (!name.empty()) d.name = name;
        const uint64_t bytes = fileSize(dir_ + L"\\" + file);
        const bool grew = !initial && (bytes != d.bytes || fresh);
        d.bytes = bytes;
        if (grew) d.changedAt = now;
        if ((grew || renamed) && d.changedAt) {
            ULONGLONG& last = sent_[d.key];
            if (now - last >= 250 || fresh || renamed) {
                last = now;
                publish(d);
            }
        }
        next[path] = std::move(t);
    }
    for (auto it = sent_.begin(); it != sent_.end();) {
        const bool alive = std::any_of(next.begin(), next.end(), [&](const auto& kv) { return kv.second.item.key == it->first; });
        it = alive ? std::next(it) : sent_.erase(it);
    }
    known_ = std::move(next);
    renames_.clear();
}

void DownloadWatcher::testStart(const std::wstring& dir) {
    dir_ = dir;
    known_.clear();
    renames_.clear();
    sent_.clear();
    rescan(true);
}

void DownloadWatcher::testChange(DWORD action, const std::wstring& name) { onChange(action, name); }

void DownloadWatcher::worker() {
    SetThreadDescription(GetCurrentThread(), L"TahoeShell Downloads");
    HANDLE dir = CreateFileW(dir_.c_str(), FILE_LIST_DIRECTORY, FILE_SHARE_READ | FILE_SHARE_WRITE | FILE_SHARE_DELETE, nullptr, OPEN_EXISTING,
                             FILE_FLAG_BACKUP_SEMANTICS | FILE_FLAG_OVERLAPPED, nullptr);
    if (dir == INVALID_HANDLE_VALUE) {
        TLOG("downloads: cannot watch folder (%lu)", GetLastError());
        return;
    }
    HANDLE ev = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    alignas(DWORD) BYTE buf[32 * 1024];
    rescan(true); // что лежало до нас — хвосты прошлых загрузок
    // Список читается не на каждое событие (при быстрой загрузке их сотни в секунду), а через kScanMs после первого из пачки
    constexpr ULONGLONG kScanMs = 150;
    ULONGLONG due = 0;
    OVERLAPPED ov{};
    bool pending = false;
    for (;;) {
        if (!pending) {
            ov = OVERLAPPED{};
            ov.hEvent = ev;
            ResetEvent(ev);
            if (!ReadDirectoryChangesW(dir, buf, sizeof(buf), FALSE, FILE_NOTIFY_CHANGE_FILE_NAME | FILE_NOTIFY_CHANGE_SIZE | FILE_NOTIFY_CHANGE_LAST_WRITE,
                                       nullptr, &ov, nullptr))
                break;
            pending = true;
        }
        const ULONGLONG now = GetTickCount64();
        const DWORD timeout = due ? (DWORD)(due > now ? due - now : 0) : INFINITE;
        HANDLE waits[2] = {ev, stop_};
        const DWORD w = WaitForMultipleObjects(2, waits, FALSE, timeout);
        if (w == WAIT_TIMEOUT) {
            due = 0;
            rescan();
            continue;
        }
        if (w != WAIT_OBJECT_0) break;
        pending = false;
        DWORD bytes = 0;
        if (GetOverlappedResult(dir, &ov, &bytes, FALSE) && bytes) {
            for (auto* p = reinterpret_cast<FILE_NOTIFY_INFORMATION*>(buf);;) {
                onChange(p->Action, std::wstring(p->FileName, p->FileNameLength / sizeof(wchar_t)));
                if (!p->NextEntryOffset) break;
                p = reinterpret_cast<FILE_NOTIFY_INFORMATION*>(reinterpret_cast<BYTE*>(p) + p->NextEntryOffset);
            }
        } // bytes == 0 — переполнение: события пропущены, список всё равно прочитаем
        if (!due) due = GetTickCount64() + kScanMs;
    }
    if (pending) {
        // Чтение ещё идёт в buf — дождаться отмены, прежде чем buf пропадёт
        CancelIoEx(dir, &ov);
        DWORD bytes = 0;
        GetOverlappedResult(dir, &ov, &bytes, TRUE);
    }
    CloseHandle(ev);
    CloseHandle(dir);
}

// ─── микрофон и камера ───

void PrivacyWatcher::start(HWND notify) {
    notify_ = notify;
    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    thread_ = std::thread([this] { worker(); });
}

void PrivacyWatcher::stop() {
    if (stop_) SetEvent(stop_);
    if (thread_.joinable()) thread_.join();
    if (stop_) CloseHandle(stop_);
    stop_ = nullptr;
}

PrivacyWatcher::State PrivacyWatcher::state() {
    std::lock_guard lock(mutex_);
    return state_;
}

PrivacyWatcher::State PrivacyWatcher::scan(std::vector<DWORD>& pids) {
    State s;
    pids.clear();
    // [M] 02.11.2026: программа, закрытая без отметки конца (обновилась, упала), остаётся «работающей» навсегда — старая
    // версия Discord и Roblox на ПК пользователя. Поэтому программа без пакета в счёт, только если её exe сейчас запущен.
    // Её процессы — в pids: worker ждёт их выхода (упала во время звонка — реестр не меняется, а точка должна погаснуть)
    std::vector<std::pair<std::wstring, DWORD>> running;
    if (HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); snap != INVALID_HANDLE_VALUE) {
        PROCESSENTRY32W pe{sizeof(pe)};
        for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
            if (pe.cntThreads == 0) continue; // вышел, но кто-то держит его описатель («зомби») — не запущен
            if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID)) {
                wchar_t buf[MAX_PATH * 2];
                DWORD n = (DWORD)std::size(buf);
                if (QueryFullProcessImageNameW(h, 0, buf, &n)) running.emplace_back(toLower(buf), pe.th32ProcessID);
                CloseHandle(h);
            }
        }
        CloseHandle(snap);
    }
    auto isRunning = [&](std::wstring exe) {
        for (wchar_t& ch : exe)
            if (ch == L'#') ch = L'\\';
        exe = toLower(exe);
        bool found = false;
        for (const auto& [path, pid] : running)
            if (path == exe) {
                found = true;
                if (std::find(pids.begin(), pids.end(), pid) == pids.end()) pids.push_back(pid);
            }
        return found;
    };
    auto scanKey = [&](const wchar_t* capability, bool& flag) {
        const std::wstring base = std::wstring(L"Software\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore\\") + capability;
        auto check = [&](HKEY key, const std::wstring& name, bool packaged) {
            ULONGLONG start = 0, stop = 0;
            DWORD size = sizeof(start);
            if (RegGetValueW(key, name.c_str(), L"LastUsedTimeStart", RRF_RT_QWORD, nullptr, &start, &size) != ERROR_SUCCESS) return;
            size = sizeof(stop);
            if (RegGetValueW(key, name.c_str(), L"LastUsedTimeStop", RRF_RT_QWORD, nullptr, &stop, &size) != ERROR_SUCCESS) return;
            if (start != 0 && stop == 0 && (packaged || isRunning(name))) {
                flag = true;
                std::wstring app = name;
                const size_t hash = app.find_last_of(L'#');
                if (hash != std::wstring::npos) app = app.substr(hash + 1);
                const size_t slash = app.find_last_of(L"\\");
                if (slash != std::wstring::npos) app = app.substr(slash + 1);
                if (std::find(s.apps.begin(), s.apps.end(), app) == s.apps.end()) s.apps.push_back(app);
            }
        };
        auto walk = [&](const std::wstring& path, bool packaged) {
            HKEY key = nullptr;
            if (RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_READ, &key) != ERROR_SUCCESS) return;
            wchar_t name[512];
            for (DWORD i = 0;; ++i) {
                DWORD n = (DWORD)std::size(name);
                if (RegEnumKeyExW(key, i, name, &n, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
                if (_wcsicmp(name, L"NonPackaged") == 0) continue;
                check(key, name, packaged);
            }
            RegCloseKey(key);
        };
        walk(base, true);
        walk(base + L"\\NonPackaged", false);
    };
    scanKey(L"microphone", s.mic);
    scanKey(L"webcam", s.camera);
    return s;
}

void PrivacyWatcher::worker() {
    SetThreadDescription(GetCurrentThread(), L"TahoeShell Privacy");
    HKEY root = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore", 0,
                      KEY_NOTIFY | KEY_READ, &root) != ERROR_SUCCESS)
        return;
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    // Процессы «работающих» программ без пакета: ждём и их выхода. Прежде проверка «exe ещё запущен» шла только при перемене
    // в реестре — программа упала во время звонка (отметки конца нет), и точка микрофона горела, пока реестр не изменится
    // [аудит 09.11]. Не больше MAXIMUM_WAIT_OBJECTS − 2 (событие реестра и stop_): остальные дождёмся при следующем обходе
    std::vector<HANDLE> procs;
    auto closeProcs = [&] {
        for (HANDLE h : procs) CloseHandle(h);
        procs.clear();
    };
    bool arm = true; // ждать перемен реестра заново (прошлое ожидание сработало); после выхода процесса — оно ещё ждёт
    int retries = 0;
    for (;;) {
        if (arm && RegNotifyChangeKeyValue(root, TRUE, REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_CHANGE_NAME, ev, TRUE) != ERROR_SUCCESS) break;
        arm = false;
        std::vector<DWORD> pids;
        State s = scan(pids);
        bool changed;
        {
            std::lock_guard lock(mutex_);
            changed = s.mic != state_.mic || s.camera != state_.camera || s.apps != state_.apps;
            state_ = s;
        }
        if (changed) PostMessageW(notify_, WM_APP_PRIVACY, 0, 0);
        closeProcs();
        bool gone = false; // процесс вышел между снимком списка и OpenProcess — обойти ещё раз
        for (DWORD pid : pids) {
            if (procs.size() >= (size_t)(MAXIMUM_WAIT_OBJECTS - 2)) break;
            HANDLE h = OpenProcess(SYNCHRONIZE, FALSE, pid);
            if (!h) {
                gone |= GetLastError() == ERROR_INVALID_PARAMETER;
                continue;
            }
            if (WaitForSingleObject(h, 0) == WAIT_OBJECT_0) { // уже вышел — не ждать (иначе обход по кругу)
                CloseHandle(h);
                gone = true;
                continue;
            }
            procs.push_back(h);
        }
        // Не больше трёх обходов подряд: вышедший процесс, который почему-то остаётся в списке, не крутит поток по кругу
        if (gone && ++retries <= 3) {
            if (WaitForSingleObject(stop_, 120) == WAIT_OBJECT_0) break;
            continue;
        }
        retries = 0;
        std::vector<HANDLE> waits{ev, stop_};
        waits.insert(waits.end(), procs.begin(), procs.end());
        const DWORD w = WaitForMultipleObjects((DWORD)waits.size(), waits.data(), FALSE, INFINITE);
        if (w == WAIT_OBJECT_0) arm = true;
        else if (w < WAIT_OBJECT_0 + 2 || w >= WAIT_OBJECT_0 + (DWORD)waits.size()) break; // stop_ или ошибка
        // Программа пишет начало и конец несколькими значениями подряд (и вышедшая — тоже может дописать) — дождаться, пока
        // успокоится
        if (WaitForSingleObject(stop_, 120) == WAIT_OBJECT_0) break;
    }
    closeProcs();
    CloseHandle(ev);
    RegCloseKey(root);
}

} // namespace tahoe
