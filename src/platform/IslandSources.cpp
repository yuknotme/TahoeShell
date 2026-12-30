#include "platform/IslandSources.h"
#include "platform/CameraActivity.h"
#include "platform/PrivacyProcess.h"
#include "core/Log.h"

#include <appmodel.h>
#include <audiopolicy.h>
#include <mmdeviceapi.h>
#include <shlobj.h>
#include <tlhelp32.h>

#include <atomic>
#include <set>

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

void DownloadWatcher::start(HWND notify) { watchFolder(notify,folder()); }

void DownloadWatcher::watchFolder(HWND notify,const std::wstring& dir) {
    stop();
    notify_=notify;
    dir_=dir;
    if (dir_.empty()) return;
    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stop_) return;
    try { thread_=std::thread([this]{try {worker();} catch (...) {TLOG("downloads: worker failed");} ready_=false;}); }
    catch (...) {stop();}
}

void DownloadWatcher::stop() {
    if (stop_) SetEvent(stop_);
    if (thread_.joinable()) thread_.join();
    if (stop_) CloseHandle(stop_);
    stop_=nullptr;
    notify_=nullptr;
    known_.clear();
    touched_.clear();
    renames_.clear();
    renamedFrom_.clear();
    overflow_=false;
    std::lock_guard lock(mutex_);
    out_.clear();
    posted_=false;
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
    else {
        if (out_.size()>=256) out_.erase(out_.begin());
        out_.push_back(item);
    }
    if (!posted_ && notify_) posted_=PostMessageW(notify_,WM_APP_DOWNLOAD,0,0)!=FALSE;
}

void DownloadWatcher::onChange(DWORD action, const std::wstring& name) {
    // Только запомнить переименования (старое → новое имя): кто чем стал, решит rescan по списку временных файлов
    if (name.empty() || name==L"." || name==L".." || name.find_first_of(L"/\\:*?")!=name.npos) return;
    if (touched_.size()>=512 || renames_.size()>=512) { overflow_=true;return; }
    const std::wstring full=toLower(dir_+L"\\"+name);
    if (tempName(name)) touched_[full]=name;
    if (action==FILE_ACTION_RENAMED_OLD_NAME) {
        renamedFrom_=tempName(name)?full:L"";
    } else {
        if (action==FILE_ACTION_RENAMED_NEW_NAME && !renamedFrom_.empty()) renames_[renamedFrom_]=full;
        renamedFrom_.clear();
    }
}

void DownloadWatcher::rescan(bool initial,bool changedOnly) {
    const ULONGLONG now=GetTickCount64();
    const bool delta=changedOnly && !overflow_;
    std::map<std::wstring,std::wstring> current;
    if (delta) {
        for (const auto& [path,file]:touched_) {
            WIN32_FILE_ATTRIBUTE_DATA attr{};
            if (GetFileAttributesExW((dir_+L"\\"+file).c_str(),GetFileExInfoStandard,&attr)) {
                if (!(attr.dwFileAttributes & (FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT))) current[path]=file;
            } else if (GetLastError()!=ERROR_FILE_NOT_FOUND && GetLastError()!=ERROR_PATH_NOT_FOUND) {
                if (known_.contains(path)) current[path]=file;
            }
        }
    } else {
        WIN32_FIND_DATAW fd{};
        HANDLE find=FindFirstFileExW((dir_+L"\\*").c_str(),FindExInfoBasic,&fd,FindExSearchNameMatch,nullptr,FIND_FIRST_EX_LARGE_FETCH);
        if (find!=INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes&(FILE_ATTRIBUTE_DIRECTORY|FILE_ATTRIBUTE_REPARSE_POINT)) continue;
                if (tempName(fd.cFileName)) current[toLower(dir_+L"\\"+fd.cFileName)]=fd.cFileName;
            } while (current.size()<512 && FindNextFileW(find,&fd));
            FindClose(find);
        } else if (GetLastError()!=ERROR_FILE_NOT_FOUND) {
            overflow_=true;return; // временная недоступность каталога не означает отмену
        }
    }
    // Browser may create, grow, name and finish a small file before one batch is consumed.
    std::set<std::wstring> targets;
    for(const auto& [from,to]:renames_) targets.insert(to);
    for(const auto& [from,to]:renames_) {
        if (known_.contains(from) || targets.contains(from) || known_.size()>=512) continue;
        auto& track=known_[from];
        track.item.key=from;
        track.firstSeen=track.item.changedAt=now;
    }
    for(auto& [from,to]:renames_) {
        for(unsigned n=0;n<8 && to!=from;++n) {
            auto next=renames_.find(to);
            if(next==renames_.end() || next->second==to) break;
            to=next->second;
        }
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
        if (delta && !touched_.contains(path)) { next[path]=std::move(track);continue; }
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
        if (!final_.empty() && fileSize(final_) > 0 && (ren!=renames_.end() || writtenAgoMs(final_) <= since)
            && !(GetFileAttributesW(final_.c_str())&FILE_ATTRIBUTE_REPARSE_POINT)) {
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
            if (next.size()>=512) continue;
            t.item.key = path;
            t.firstSeen = now;
            fresh = true;
        }
        DownloadItem& d = t.item;
        const std::wstring name = nameOf(file);
        const bool renamed = !name.empty() && name != d.name && !initial; // имя узнали (Chrome: «Unconfirmed 123» → настоящее) — сразу
        if (!name.empty()) d.name = name;
        const uint64_t bytes = fileSize(dir_ + L"\\" + file);
        const bool grew=!initial && (bytes!=d.bytes || fresh);
        d.bytes=bytes;
        if (grew) d.changedAt=now;
        t.rate.sample(d,now);
        if ((grew || renamed) && d.changedAt) publish(d);
        if (next.size()<512 || next.contains(path)) next[path]=std::move(t);
    }
    touched_.clear();overflow_=false;
    known_ = std::move(next);
    renames_.clear();
}

void DownloadWatcher::testStart(const std::wstring& dir) {
    dir_ = dir;
    known_.clear();
    renames_.clear();
    touched_.clear();overflow_=false;renamedFrom_.clear();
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
    if (!ev) {CloseHandle(dir);return;}
    alignas(DWORD) BYTE buf[32 * 1024];
    bool baseline=true; // что лежало до нас — хвосты прошлых загрузок
    // Список читается не на каждое событие (при быстрой загрузке их сотни в секунду), а через kScanMs после первого из пачки
    constexpr ULONGLONG kScanMs = 250;
    ULONGLONG due = 0;
    OVERLAPPED ov{};
    bool pending = false;
    struct Guard {
        HANDLE dir,ev; OVERLAPPED& ov; bool& pending;
        ~Guard() {
            if (pending) {
                CancelIoEx(dir,&ov);
                DWORD bytes=0;
                GetOverlappedResult(dir,&ov,&bytes,TRUE);
            }
            CloseHandle(ev);
            CloseHandle(dir);
        }
    } guard{dir,ev,ov,pending};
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
        if (baseline) {rescan(true);baseline=false;ready_=true;}
        if (WaitForSingleObject(stop_,0)==WAIT_OBJECT_0) break;
        const ULONGLONG now = GetTickCount64();
        if (due && now>=due) {due=0;rescan(false,true);continue;}
        const DWORD timeout = due ? (DWORD)(due > now ? due - now : 0) : INFINITE;
        HANDLE waits[2] = {ev, stop_};
        const DWORD w = WaitForMultipleObjects(2, waits, FALSE, timeout);
        if (w == WAIT_TIMEOUT) {
            due = 0;
            rescan(false,true);
            continue;
        }
        if (w != WAIT_OBJECT_0) break;
        pending = false;
        DWORD bytes = 0;
        if (GetOverlappedResult(dir,&ov,&bytes,FALSE) && bytes && bytes<=sizeof(buf)) {
            constexpr size_t base=offsetof(FILE_NOTIFY_INFORMATION,FileName);
            for (size_t offset=0;;) {
                if (offset+base>bytes) {overflow_=true;break;}
                auto* p=reinterpret_cast<FILE_NOTIFY_INFORMATION*>(buf+offset);
                if ((p->FileNameLength%sizeof(wchar_t)) || p->FileNameLength>bytes-offset-base) {overflow_=true;break;}
                onChange(p->Action,std::wstring(p->FileName,p->FileNameLength/sizeof(wchar_t)));
                if (!p->NextEntryOffset) break;
                if (p->NextEntryOffset<base+p->FileNameLength || p->NextEntryOffset%sizeof(DWORD)) {overflow_=true;break;}
                offset+=p->NextEntryOffset;
            }
        } else {overflow_=true;renamedFrom_.clear();}
        if (!due && (!touched_.empty() || overflow_)) due=GetTickCount64()+kScanMs;
    }
}

// ─── микрофон и камера ───

namespace {

// Перемены устройств записи и их сессий → событие потоку PrivacyWatcher (тот перечитывает всё сам: регистрировать и снимать
// подписки внутри этих вызовов Core Audio нельзя)
class MicEvents : public IMMNotificationClient, public IAudioSessionNotification, public IAudioSessionEvents {
public:
    explicit MicEvents(HANDLE ev) : ev_(ev) {}
    HRESULT STDMETHODCALLTYPE QueryInterface(REFIID riid, void** out) override {
        if (riid == IID_IUnknown || riid == __uuidof(IMMNotificationClient)) *out = static_cast<IMMNotificationClient*>(this);
        else if (riid == __uuidof(IAudioSessionNotification)) *out = static_cast<IAudioSessionNotification*>(this);
        else if (riid == __uuidof(IAudioSessionEvents)) *out = static_cast<IAudioSessionEvents*>(this);
        else {
            *out = nullptr;
            return E_NOINTERFACE;
        }
        AddRef();
        return S_OK;
    }
    ULONG STDMETHODCALLTYPE AddRef() override { return ++refs_; }
    ULONG STDMETHODCALLTYPE Release() override {
        ULONG r = --refs_;
        if (!r) delete this;
        return r;
    }
    // Устройства
    HRESULT STDMETHODCALLTYPE OnDefaultDeviceChanged(EDataFlow, ERole, LPCWSTR) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDeviceStateChanged(LPCWSTR, DWORD) override { return deviceChanged(); }
    HRESULT STDMETHODCALLTYPE OnDeviceAdded(LPCWSTR) override { return deviceChanged(); }
    HRESULT STDMETHODCALLTYPE OnDeviceRemoved(LPCWSTR) override { return deviceChanged(); }
    HRESULT STDMETHODCALLTYPE OnPropertyValueChanged(LPCWSTR, const PROPERTYKEY) override { return S_OK; }
    // Сессии
    HRESULT STDMETHODCALLTYPE OnSessionCreated(IAudioSessionControl*) override { return changed(); }
    HRESULT STDMETHODCALLTYPE OnStateChanged(AudioSessionState) override { return changed(); }
    HRESULT STDMETHODCALLTYPE OnSessionDisconnected(AudioSessionDisconnectReason) override { return changed(); }
    HRESULT STDMETHODCALLTYPE OnSimpleVolumeChanged(float, BOOL, LPCGUID) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnDisplayNameChanged(LPCWSTR, LPCGUID) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnIconPathChanged(LPCWSTR, LPCGUID) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnChannelVolumeChanged(DWORD, float[], DWORD, LPCGUID) override { return S_OK; }
    HRESULT STDMETHODCALLTYPE OnGroupingParamChanged(LPCGUID, LPCGUID) override { return S_OK; }

    std::atomic<bool> devices{true}; // список устройств записи перечитать

private:
    HRESULT changed() {
        SetEvent(ev_);
        return S_OK;
    }
    HRESULT deviceChanged() {
        devices = true;
        return changed();
    }
    HANDLE ev_;
    std::atomic<ULONG> refs_{1};
};

} // namespace

// Кто сейчас пишет с микрофона: активные сессии записи (AudioSessionStateActive) на всех включённых устройствах записи.
// Живёт в потоке PrivacyWatcher (MTA); подписки — только оттуда
class PrivacyWatcher::MicSessions {
public:
    bool start(HANDLE ev) {
        if (FAILED(CoCreateInstance(__uuidof(MMDeviceEnumerator), nullptr, CLSCTX_ALL, IID_PPV_ARGS(&enumerator_)))) return false;
        events_ = new MicEvents(ev);
        enumerator_->RegisterEndpointNotificationCallback(events_);
        return true;
    }
    ~MicSessions() {
        clear();
        if (enumerator_ && events_) enumerator_->UnregisterEndpointNotificationCallback(events_);
        if (events_) events_->Release();
    }
    std::vector<DWORD> active() {
        std::vector<DWORD> out;
        if (!enumerator_) return out;
        if (events_->devices.exchange(false)) rebuild();
        std::set<std::wstring> seen;
        for (auto& m : managers_) {
            ComPtr<IAudioSessionEnumerator> list;
            int n = 0;
            if (FAILED(m->GetSessionEnumerator(&list)) || FAILED(list->GetCount(&n))) continue;
            for (int i = 0; i < n; ++i) {
                ComPtr<IAudioSessionControl> c;
                ComPtr<IAudioSessionControl2> c2;
                if (FAILED(list->GetSession(i, &c)) || FAILED(c.As(&c2))) continue;
                std::wstring key;
                if (LPWSTR id = nullptr; SUCCEEDED(c2->GetSessionInstanceIdentifier(&id)) && id) {
                    key = id;
                    CoTaskMemFree(id);
                }
                // Подписка на перемены состояния — один раз на сессию (начала / перестала писать, закрылась)
                if (!key.empty()) {
                    seen.insert(key);
                    if (!watched_.count(key) && SUCCEEDED(c->RegisterAudioSessionNotification(events_))) watched_[key] = c;
                }
                AudioSessionState st = AudioSessionStateInactive;
                if (FAILED(c->GetState(&st)) || st != AudioSessionStateActive) continue;
                if (c2->IsSystemSoundsSession() == S_OK) continue;
                DWORD pid = 0;
                if (FAILED(c2->GetProcessId(&pid)) || !pid || pid == GetCurrentProcessId()) continue;
                if (std::find(out.begin(), out.end(), pid) == out.end()) out.push_back(pid);
            }
        }
        for (auto it = watched_.begin(); it != watched_.end();) {
            if (seen.count(it->first)) {
                ++it;
                continue;
            }
            it->second->UnregisterAudioSessionNotification(events_);
            it = watched_.erase(it);
        }
        return out;
    }

private:
    void rebuild() {
        clear();
        ComPtr<IMMDeviceCollection> devs;
        UINT n = 0;
        if (FAILED(enumerator_->EnumAudioEndpoints(eCapture, DEVICE_STATE_ACTIVE, &devs)) || FAILED(devs->GetCount(&n))) return;
        for (UINT i = 0; i < n; ++i) {
            ComPtr<IMMDevice> dev;
            ComPtr<IAudioSessionManager2> mgr;
            if (FAILED(devs->Item(i, &dev)) ||
                FAILED(dev->Activate(__uuidof(IAudioSessionManager2), CLSCTX_ALL, nullptr, reinterpret_cast<void**>(mgr.GetAddressOf()))))
                continue;
            // Уведомления о новых сессиях приходят, только если список уже запрашивали (так устроен Core Audio)
            ComPtr<IAudioSessionEnumerator> list;
            mgr->GetSessionEnumerator(&list);
            mgr->RegisterSessionNotification(events_);
            managers_.push_back(mgr);
        }
        TLOG("privacy: capture devices %u", n);
    }
    void clear() {
        for (auto& [key, c] : watched_) c->UnregisterAudioSessionNotification(events_);
        watched_.clear();
        for (auto& m : managers_) m->UnregisterSessionNotification(events_);
        managers_.clear();
    }
    ComPtr<IMMDeviceEnumerator> enumerator_;
    MicEvents* events_ = nullptr;
    std::vector<ComPtr<IAudioSessionManager2>> managers_;
    std::map<std::wstring, ComPtr<IAudioSessionControl>> watched_;
};

void PrivacyWatcher::start(HWND notify) {
    if (thread_.joinable()) return;
    notify_ = notify;
    stop_ = CreateEventW(nullptr, TRUE, FALSE, nullptr);
    if (!stop_) return;
    thread_ = std::thread([this] { worker(); });
}

void PrivacyWatcher::stop() {
    if (stop_) SetEvent(stop_);
    if (thread_.joinable()) thread_.join();
    if (stop_) CloseHandle(stop_);
    stop_ = nullptr;
    std::lock_guard lock(mutex_);
    state_ = {};
}

PrivacyWatcher::State PrivacyWatcher::state() {
    std::lock_guard lock(mutex_);
    return state_;
}

PrivacyWatcher::State PrivacyWatcher::scan(std::vector<DWORD>& pids, MicSessions* mic, const CameraUse& camera) {
    State s;
    pids.clear();
    // Один PID может работать с несколькими камерами. Для системных клиентов PID иногда скрыт.
    s.streaming = camera.anonymous;
    for (DWORD pid : camera.pids) {
        HANDLE proc = OpenProcess(SYNCHRONIZE, FALSE, pid);
        if (!proc && GetLastError() == ERROR_INVALID_PARAMETER) continue;
        if (proc) {
            const bool gone = WaitForSingleObject(proc, 0) == WAIT_OBJECT_0;
            CloseHandle(proc);
            if (gone) continue;
            pids.push_back(pid);
        }
        s.streaming = true;
    }
    s.camera = s.streaming;
    // Снимок процессов дорогой. Журнал меняется и при обращении к другим разрешениям:
    // сверяем его с процессами лениво, только у незавершённых записей.
    std::vector<PrivacyProcess> running;
    bool enumerated = false;
    auto isRunning = [&](std::wstring name, bool packaged, ULONGLONG start) {
        if (!enumerated) {
            enumerated = true;
            DWORD session = 0;
            const bool haveSession = ProcessIdToSessionId(GetCurrentProcessId(), &session) != FALSE;
            if (HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0); snap != INVALID_HANDLE_VALUE) {
                PROCESSENTRY32W pe{sizeof(pe)};
                for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe)) {
                    DWORD sid = 0;
                    if (!pe.cntThreads || !pe.th32ProcessID ||
                        (haveSession && ProcessIdToSessionId(pe.th32ProcessID, &sid) && sid != session)) continue;
                    HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pe.th32ProcessID);
                    if (!h) continue;
                    FILETIME born{}, end{}, kernel{}, user{};
                    if (GetProcessTimes(h, &born, &end, &kernel, &user)) {
                        PrivacyProcess p;
                        p.pid = pe.th32ProcessID;
                        p.created = ((ULONGLONG)born.dwHighDateTime << 32) | born.dwLowDateTime;
                        wchar_t buf[1024];
                        DWORD n = (DWORD)std::size(buf);
                        if (QueryFullProcessImageNameW(h, 0, buf, &n)) p.exe.assign(buf, n);
                        UINT32 length = (UINT32)std::size(buf);
                        if (GetPackageFamilyName(h, &length, buf) == ERROR_SUCCESS) p.package = buf;
                        if (!p.exe.empty() || !p.package.empty()) running.push_back(std::move(p));
                    }
                    CloseHandle(h);
                }
                CloseHandle(snap);
            }
        }
        if (!packaged) std::replace(name.begin(), name.end(), L'#', L'\\');
        bool found = false;
        for (const auto& proc : running)
            if (proc.matches(name, packaged, start)) {
                found = true;
                if (std::find(pids.begin(), pids.end(), proc.pid) == pids.end()) pids.push_back(proc.pid);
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
            const auto result = RegGetValueW(key, name.c_str(), L"LastUsedTimeStop", RRF_RT_QWORD, nullptr, &stop, &size);
            if (result != ERROR_SUCCESS && result != ERROR_FILE_NOT_FOUND) return;
            if (PrivacyProcess::outstanding(start, stop) && isRunning(name, packaged, start)) {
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
                const auto rc = RegEnumKeyExW(key, i, name, &n, nullptr, nullptr, nullptr, nullptr);
                if (rc == ERROR_MORE_DATA) continue;
                if (rc != ERROR_SUCCESS) break;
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
    // Сессии записи Core Audio — микрофон и там, где Windows журнал не ведёт
    if (mic)
        for (DWORD pid : mic->active()) {
            s.mic = true;
            ++s.recording;
            if (std::find(pids.begin(), pids.end(), pid) == pids.end()) pids.push_back(pid);
            HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
            if (!h) continue;
            wchar_t buf[1024];
            DWORD n = (DWORD)std::size(buf);
            const bool ok = QueryFullProcessImageNameW(h, 0, buf, &n) != FALSE;
            CloseHandle(h);
            if (!ok) continue;
            std::wstring app(buf, n);
            app = app.substr(app.find_last_of(L'\\') + 1);
            const bool known = std::any_of(s.apps.begin(), s.apps.end(), [&](const std::wstring& a) { return _wcsicmp(a.c_str(), app.c_str()) == 0; });
            if (!known) s.apps.push_back(app);
        }
    return s;
}

void PrivacyWatcher::worker() {
    SetThreadDescription(GetCurrentThread(), L"TahoeShell Privacy");
    HKEY root = nullptr;
    HANDLE ev = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    HANDLE audioEv = CreateEventW(nullptr, FALSE, FALSE, nullptr);
    const bool com = SUCCEEDED(CoInitializeEx(nullptr, COINIT_MULTITHREADED));
    {
    MicSessions mic;
    const bool micOk = com && audioEv && mic.start(audioEv);
    if (!micOk) TLOG("privacy: Core Audio unavailable");
    CameraActivity camera;
    const HRESULT cameraResult = com ? camera.start() : CO_E_NOTINITIALIZED;
    TLOG("privacy: camera monitor %s (0x%08lx)", SUCCEEDED(cameraResult) ? "ready" : "registry fallback", (unsigned long)cameraResult);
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
        // Отсутствие журнала или потеря ключа не должны останавливать Core Audio и Media Foundation.
        if (!root && ev)
            RegOpenKeyExW(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore",
                          0, KEY_NOTIFY, &root);
        if (arm && root) {
            if (RegNotifyChangeKeyValue(root, TRUE, REG_NOTIFY_CHANGE_LAST_SET | REG_NOTIFY_CHANGE_NAME, ev, TRUE) == ERROR_SUCCESS)
                arm = false;
            else {
                RegCloseKey(root);
                root = nullptr;
            }
        }
        std::vector<DWORD> pids;
        State s = scan(pids, micOk ? &mic : nullptr, camera.current());
        bool changed;
        {
            std::lock_guard lock(mutex_);
            changed = s.mic != state_.mic || s.camera != state_.camera || s.apps != state_.apps;
            state_ = s;
        }
        if (changed) {
            TLOG("privacy: mic %d camera %d (video stream %d, audio sessions %d)", (int)s.mic, (int)s.camera, (int)s.streaming, s.recording);
            PostMessageW(notify_, WM_APP_PRIVACY, 0, 0);
        }
        closeProcs();
        bool gone = false; // процесс вышел между снимком списка и OpenProcess — обойти ещё раз
        for (DWORD pid : pids) {
            if (procs.size() >= (size_t)(MAXIMUM_WAIT_OBJECTS - 4)) break;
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
        std::vector<HANDLE> waits{stop_};
        if (root) waits.push_back(ev);
        if (micOk) waits.push_back(audioEv);
        if (camera.event()) waits.push_back(camera.event());
        waits.insert(waits.end(), procs.begin(), procs.end());
        const DWORD w = WaitForMultipleObjects((DWORD)waits.size(), waits.data(), FALSE, root ? INFINITE : 30000);
        if (w == WAIT_TIMEOUT) continue;
        if (w == WAIT_OBJECT_0 || w >= WAIT_OBJECT_0 + (DWORD)waits.size()) break;
        if (waits[w - WAIT_OBJECT_0] == ev) arm = true;
        // Программа пишет начало и конец несколькими значениями подряд (и вышедшая — тоже может дописать) — дождаться, пока
        // успокоится
        if (WaitForSingleObject(stop_, 120) == WAIT_OBJECT_0) break;
    }
    closeProcs();
    } // mic — до CoUninitialize
    if (com) CoUninitialize();
    if (audioEv) CloseHandle(audioEv);
    if (ev) CloseHandle(ev);
    if (root) RegCloseKey(root);
}

} // namespace tahoe
