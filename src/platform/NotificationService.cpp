#include "platform/NotificationService.h"
#include "core/Log.h"
#include "platform/Launcher.h"
#include "platform/MediaService.h"

#include <chrono>
#include <map>
#include <notificationactivationcallback.h>
#include <propkey.h>
#include <propsys.h>
#include <shellapi.h>
#include <shlobj.h>
#include <shlwapi.h>
#include <shobjidl.h>
#include <wincodec.h>
#include <winrt/Windows.ApplicationModel.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Storage.Streams.h>
#include <winrt/Windows.UI.Notifications.Management.h>
#include <winrt/Windows.UI.Notifications.h>

namespace tahoe {

namespace wn = winrt::Windows::UI::Notifications;
namespace wm = winrt::Windows::UI::Notifications::Management;

namespace {

constexpr UINT kMsgPoke = WM_APP + 77;
constexpr UINT kLogoSide = 96;
constexpr UINT kPhotoSide = 128; // фото отправителя: на значке 40 pt при 200 % — 80 px, с запасом
constexpr UINT kPhotoMin = 32;   // мельче — растянутое пятно: лучше значок программы
NotificationService* g_service = nullptr;

std::string toastPayload(uint32_t id); // XML тоста из базы уведомлений Windows (ниже)
CLSID activatorFor(const std::wstring& aumid); // активатор уведомлений программы (ниже)
std::wstring shortcutFor(const std::wstring& aumid); // ярлык меню «Пуск» программы (ниже)
DWORD g_shellHost = 0; // процесс ShellExperienceHost: его окна — баннеры уведомлений

std::wstring exeName(DWORD pid) {
    std::wstring name;
    if (HANDLE h = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid)) {
        wchar_t buf[MAX_PATH];
        DWORD n = MAX_PATH;
        if (QueryFullProcessImageNameW(h, 0, buf, &n)) name = buf;
        CloseHandle(h);
    }
    const size_t slash = name.find_last_of(L"\\/");
    return toLower(slash == std::wstring::npos ? name : name.substr(slash + 1));
}

// Значок программы от Windows: поток картинки → квадрат kLogoSide (PBGRA) и его живой цвет
void decodeLogo(const winrt::Windows::Storage::Streams::RandomAccessStreamReference& ref, Notice& n) {
    if (!ref) return;
    auto stream = ref.OpenReadAsync().get();
    if (!stream || stream.Size() == 0 || stream.Size() > (4u << 20)) return;
    winrt::Windows::Storage::Streams::Buffer buf((uint32_t)stream.Size());
    auto read = stream.ReadAsync(buf, (uint32_t)stream.Size(), winrt::Windows::Storage::Streams::InputStreamOptions::None).get();
    if (!read || read.Length() == 0) return;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICStream> ws;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return;
    if (FAILED(wic->CreateStream(&ws)) || FAILED(ws->InitializeFromMemory(read.data(), read.Length()))) return;
    if (FAILED(wic->CreateDecoderFromStream(ws.Get(), nullptr, WICDecodeMetadataCacheOnLoad, &dec)) || FAILED(dec->GetFrame(0, &frame))) return;
    if (FAILED(wic->CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(frame.Get(), kLogoSide, kLogoSide, WICBitmapInterpolationModeHighQualityCubic))) return;
    if (FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return;
    std::vector<uint8_t> px(kLogoSide * kLogoSide * 4);
    if (FAILED(conv->CopyPixels(nullptr, kLogoSide * 4, (UINT)px.size(), px.data()))) return;
    mediaArtTint(px, n.accent);
    n.logo = std::move(px);
    n.logoSide = kLogoSide;
}

} // namespace

void NotificationService::start(HWND notify, double pollSeconds) {
    if (thread_.joinable()) return;
    notify_ = notify;
    {
        // Запуск после stop() — с чистого листа: иначе поток видит прежний quit_ и выходит сразу после первой сверки
        // (так остров переставал видеть уведомления после переключения в настройках)
        std::lock_guard lock(mutex_);
        quit_ = false;
        pending_ = false;
        poll_ = std::max(0.5, pollSeconds);
        added_.clear();
        removed_.clear();
        all_.clear();
        toRemove_.clear();
        seen_.clear();
    }
    available_ = false;
    alive_ = false;
    threadId_ = 0;
    g_service = this;
    thread_ = std::thread([this] { worker(); });
}

void NotificationService::stop() {
    {
        std::lock_guard lock(mutex_);
        quit_ = true;
    }
    if (threadId_) PostThreadMessageW(threadId_, WM_QUIT, 0, 0);
    if (thread_.joinable()) thread_.join();
    available_ = false;
    threadId_ = 0;
    g_service = nullptr;
}

void NotificationService::setPoll(double seconds) {
    std::lock_guard lock(mutex_);
    poll_ = std::max(0.5, seconds);
}

void NotificationService::take(std::vector<Notice>& added, std::vector<uint32_t>& removed) {
    std::lock_guard lock(mutex_);
    added = std::move(added_);
    removed = std::move(removed_);
    added_.clear();
    removed_.clear();
    pending_ = false;
}

std::vector<Notice> NotificationService::current() {
    std::lock_guard lock(mutex_);
    return all_;
}

void NotificationService::remove(uint32_t id) {
    {
        std::lock_guard lock(mutex_);
        toRemove_.push_back(id);
    }
    if (threadId_) PostThreadMessageW(threadId_, kMsgPoke, 0, 0);
}

void NotificationService::refresh() {
    if (threadId_) PostThreadMessageW(threadId_, kMsgPoke, 0, 0);
}

void CALLBACK NotificationService::winEvent(HWINEVENTHOOK, DWORD, HWND hwnd, LONG obj, LONG child, DWORD, DWORD) {
    if (obj != OBJID_WINDOW || child != CHILDID_SELF || !hwnd || !g_service || !g_service->available()) return;
    DWORD pid = 0;
    GetWindowThreadProcessId(hwnd, &pid);
    if (pid != g_shellHost) {
        // Процесс баннеров мог смениться (перезапуск оболочки Windows): узнаём по имени, один раз на процесс
        static DWORD checked = 0;
        if (pid == checked) return;
        checked = pid;
        if (exeName(pid) != L"shellexperiencehost.exe") return;
        g_shellHost = pid;
    }
    // Баннер появляется чуть раньше, чем уведомление встаёт в список: сверка — через миг
    SetTimer(nullptr, 0, 150, nullptr);
}

void NotificationService::worker() {
    SetThreadDescription(GetCurrentThread(), L"TahoeShell Notifications");
    threadId_ = GetCurrentThreadId();
    winrt::init_apartment(winrt::apartment_type::multi_threaded);
    MSG msg;
    PeekMessageW(&msg, nullptr, WM_USER, WM_USER, PM_NOREMOVE); // очередь сообщений потока
    sync(true);
    HWINEVENTHOOK hook = SetWinEventHook(EVENT_OBJECT_SHOW, EVENT_OBJECT_SHOW, nullptr, winEvent, 0, 0, WINEVENT_OUTOFCONTEXT | WINEVENT_SKIPOWNPROCESS);
    alive_ = true;
    ULONGLONG lastSync = GetTickCount64();
    for (;;) {
        double poll;
        {
            std::lock_guard lock(mutex_);
            if (quit_) break;
            poll = available_ ? poll_ : std::max(15.0, poll_);
        }
        const ULONGLONG now = GetTickCount64();
        const DWORD wait = (DWORD)std::max<LONGLONG>(10, (LONGLONG)(poll * 1000) - (LONGLONG)(now - lastSync));
        const DWORD r = MsgWaitForMultipleObjectsEx(0, nullptr, wait, QS_ALLINPUT, MWMO_INPUTAVAILABLE);
        bool doSync = r == WAIT_TIMEOUT;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) {
            if (msg.message == WM_QUIT) goto done;
            if (msg.message == kMsgPoke) doSync = true;
            if (msg.message == WM_TIMER && msg.hwnd == nullptr) {
                KillTimer(nullptr, msg.wParam);
                doSync = true;
                continue;
            }
            DispatchMessageW(&msg);
        }
        if (doSync) {
            sync(!available_); // после возврата доступа — текущая история без повторного показа старых баннеров
            lastSync = GetTickCount64();
        }
    }
done:
    alive_ = false;
    if (hook) UnhookWinEvent(hook);
    winrt::uninit_apartment();
}

void NotificationService::setAvailable(bool now) {
    if (available_.exchange(now) == now) return;
    if (!now) {
        std::lock_guard lock(mutex_);
        all_.clear();
        added_.clear();
        removed_.clear();
        seen_.clear();
        pending_ = false;
    }
    TLOG("notifications: listener %s", now ? "ready" : "unavailable");
    PostMessageW(notify_, WM_APP_NOTIFY, kAvailabilityChanged, 0);
}

void NotificationService::sync(bool initial) {
    std::vector<uint32_t> removeNow;
    {
        std::lock_guard lock(mutex_);
        removeNow.swap(toRemove_);
    }
    try {
        auto listener = wm::UserNotificationListener::Current();
        // Разрешение может быть отозвано после запуска. Пустой список сам по себе не подтверждает доступ.
        if (listener.GetAccessStatus() != wm::UserNotificationListenerAccessStatus::Allowed) {
            setAvailable(false);
            return;
        }
        for (uint32_t id : removeNow) {
            try {
                listener.RemoveNotification(id);
            } catch (...) {
            }
        }
        auto list = listener.GetNotificationsAsync(wn::NotificationKinds::Toast).get();
        if (listener.GetAccessStatus() != wm::UserNotificationListenerAccessStatus::Allowed) {
            setAvailable(false);
            return;
        }
        std::vector<uint32_t> ids;
        std::vector<Notice> fresh;
        for (const auto& un : list) {
            const uint32_t id = un.Id();
            ids.push_back(id);
            if (std::find(seen_.begin(), seen_.end(), id) != seen_.end()) continue;
            // Одно уведомление не должно ломать остальные
            try {
                Notice n;
                n.id = id;
                if (auto info = un.AppInfo()) {
                    n.aumid = info.AppUserModelId().c_str();
                    try {
                        n.app = info.DisplayInfo().DisplayName().c_str();
                        decodeLogo(info.DisplayInfo().GetLogo(winrt::Windows::Foundation::Size(64, 64)), n);
                    } catch (...) {
                    }
                }
                const auto when = un.CreationTime();
                n.time = std::chrono::duration_cast<std::chrono::milliseconds>(winrt::clock::to_sys(when).time_since_epoch()).count();
                auto visual = un.Notification().Visual();
                auto binding = visual.GetBinding(wn::KnownNotificationBindings::ToastGeneric());
                if (!binding && visual.Bindings().Size() > 0) binding = visual.Bindings().GetAt(0); // старый шаблон (ToastImageAndText…)
                if (binding) {
                    std::vector<std::wstring> lines;
                    for (const auto& t : binding.GetTextElements()) {
                        std::wstring text = t.Text().c_str();
                        if (!text.empty()) lines.push_back(std::move(text)); // пустые — места под необязательную строку
                    }
                    noticeLines(lines, n);
                }
                if (n.title.empty() && n.body.empty()) continue;
                // Фото отправителя: Windows его через список не отдаёт — адрес из самого тоста (база уведомлений), файл —
                // сразу: временные файлы программы (Chrome) живут недолго
                const std::string xml = toastPayload(id);
                const ToastReply rp = toastReply(xml);
                n.canReply = !rp.arguments.empty() && !n.aumid.empty() && activatorFor(n.aumid) != CLSID{};
                n.replyHint = rp.placeholder;
                const ToastImage image = toastImage(xml);
                if (!image.src.empty()) {
                    const std::wstring path = toastImagePath(image.src, n.aumid);
                    if (!path.empty() && noticePhotoFromFile(path, image.round, n) && !initial) TLOG("notifications: %u has a sender photo", id);
                }
                // Картинка сообщения (присланное фото, кадр из игры) — тоже сразу из файла. Адреса https:// не скачиваются:
                // Windows сама их у программ без пакета не показывает, а запрос по адресу из чужого тоста — метка «прочитано»
                const ToastImage pic = toastPicture(xml);
                if (!pic.src.empty()) {
                    const std::wstring path = toastImagePath(pic.src, n.aumid);
                    if (!path.empty() && noticePictureFromFile(path, pictureMax_, n) && !initial) TLOG("notifications: %u has a picture", id);
                }
                fresh.push_back(std::move(n));
            } catch (...) {
            }
        }
        std::vector<uint32_t> gone;
        for (uint32_t id : seen_)
            if (std::find(ids.begin(), ids.end(), id) == ids.end()) gone.push_back(id);
        seen_ = ids;
        setAvailable(true);
        if (fresh.empty() && gone.empty() && !initial) return;
        std::sort(fresh.begin(), fresh.end(), [](const Notice& a, const Notice& b) { return a.time < b.time; });
        {
            std::lock_guard lock(mutex_);
            all_.erase(std::remove_if(all_.begin(), all_.end(), [&](const Notice& n) { return std::find(gone.begin(), gone.end(), n.id) != gone.end(); }),
                       all_.end());
            for (const Notice& n : fresh) all_.push_back(n);
            if (!initial) {
                for (auto& n : fresh) added_.push_back(std::move(n));
                removed_.insert(removed_.end(), gone.begin(), gone.end());
            }
            if (pending_) return;
            pending_ = true;
        }
        PostMessageW(notify_, WM_APP_NOTIFY, initial ? 1 : 0, 0);
    } catch (const winrt::hresult_error& e) {
        if (available_) TLOG("notifications: read failed 0x%08x", (unsigned)e.code());
        setAvailable(false);
    }
}

std::wstring noticeOneLine(const std::wstring& s) {
    std::wstring out;
    out.reserve(s.size());
    for (wchar_t c : s) {
        if (c == L'\r') continue;
        if (c == L'\n') {
            if (!out.empty() && out.back() != L' ') out += L' ';
            continue;
        }
        out += c;
    }
    return out;
}

void noticeLines(const std::vector<std::wstring>& lines, Notice& n) {
    n.title.clear();
    n.body.clear();
    if (lines.empty()) return;
    n.title = lines[0];
    // Три строки — заголовок, кто, что: Telegram Desktop в группе кладёт «группа», «имя отправителя», «текст» (в личном
    // чате средняя пустая). В одну строку баннера — «Имя: текст», как сообщения групп на iPhone; раньше в баннер попадало
    // только имя (вторая строка текста не видна)
    size_t from = 1;
    if (lines.size() >= 3) {
        n.body = lines[1] + L": " + lines[2];
        from = 3;
    }
    for (size_t i = from; i < lines.size(); ++i) n.body += (n.body.empty() ? L"" : L"\n") + lines[i];
}

// ───────────────────────── нажатие на уведомление ─────────────────────────

namespace {

// Системная SQLite (winsqlite3.dll есть в каждой Windows 10/11) — только нужные функции; нет — нет и адреса
struct Sqlite {
    using Open = int(__stdcall*)(const char*, void**, int, const char*);
    using Prepare = int(__stdcall*)(void*, const char*, int, void**, const char**);
    using BindInt64 = int(__stdcall*)(void*, int, long long);
    using Step = int(__stdcall*)(void*);
    using Blob = const void*(__stdcall*)(void*, int);
    using Bytes = int(__stdcall*)(void*, int);
    using Finalize = int(__stdcall*)(void*);
    using Close = int(__stdcall*)(void*);
    using Busy = int(__stdcall*)(void*, int);
    Open open = nullptr;
    Prepare prepare = nullptr;
    BindInt64 bind = nullptr;
    Step step = nullptr;
    Blob blob = nullptr;
    Bytes bytes = nullptr;
    Finalize finalize = nullptr;
    Close close = nullptr;
    Busy busy = nullptr;
    bool load() {
        HMODULE m = LoadLibraryExW(L"winsqlite3.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
        if (!m) return false;
        open = (Open)GetProcAddress(m, "sqlite3_open_v2");
        prepare = (Prepare)GetProcAddress(m, "sqlite3_prepare_v2");
        bind = (BindInt64)GetProcAddress(m, "sqlite3_bind_int64");
        step = (Step)GetProcAddress(m, "sqlite3_step");
        blob = (Blob)GetProcAddress(m, "sqlite3_column_blob");
        bytes = (Bytes)GetProcAddress(m, "sqlite3_column_bytes");
        finalize = (Finalize)GetProcAddress(m, "sqlite3_finalize");
        close = (Close)GetProcAddress(m, "sqlite3_close");
        busy = (Busy)GetProcAddress(m, "sqlite3_busy_timeout");
        return open && prepare && bind && step && blob && bytes && finalize && close;
    }
};

// XML тоста из базы уведомлений Windows по его номеру (тот же, что UserNotification.Id)
std::string toastPayload(uint32_t id) {
    static Sqlite sql;
    static const bool ok = sql.load();
    if (!ok) return {};
    wchar_t local[MAX_PATH];
    if (!GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH)) return {};
    const std::string path = narrow(std::wstring(local) + L"\\Microsoft\\Windows\\Notifications\\wpndatabase.db");
    void* db = nullptr;
    std::string out;
    if (sql.open(path.c_str(), &db, 0x00000001 /*SQLITE_OPEN_READONLY*/, nullptr) == 0 && db) {
        if (sql.busy) sql.busy(db, 300);
        void* st = nullptr;
        if (sql.prepare(db, "SELECT Payload FROM Notification WHERE Id = ?", -1, &st, nullptr) == 0 && st) {
            sql.bind(st, 1, id);
            if (sql.step(st) == 100 /*SQLITE_ROW*/) {
                const char* p = (const char*)sql.blob(st, 0);
                const int n = sql.bytes(st, 0);
                if (p && n > 0) out.assign(p, p + n);
            }
            sql.finalize(st);
        }
    }
    if (db) sql.close(db);
    return out;
}

// Атрибут тега (текст от «<» до «>»): name="…" (сущности XML — обратно в символы)
std::wstring tagAttr(const std::string& head, const char* name) {
    const std::string key = std::string(name) + "=";
    size_t at = head.find(key);
    while (at != std::string::npos && (at == 0 || !isspace((unsigned char)head[at - 1]))) at = head.find(key, at + 1); // не хвост другого имени
    if (at == std::string::npos) return {};
    at += key.size();
    if (at >= head.size()) return {};
    const char q = head[at];
    if (q != '"' && q != '\'') return {};
    const size_t close = head.find(q, at + 1);
    if (close == std::string::npos) return {};
    std::string v = head.substr(at + 1, close - at - 1);
    std::string r;
    for (size_t i = 0; i < v.size(); ++i) {
        if (v[i] != '&') {
            r += v[i];
            continue;
        }
        const size_t semi = v.find(';', i);
        if (semi == std::string::npos) {
            r += v[i];
            continue;
        }
        const std::string ent = v.substr(i + 1, semi - i - 1);
        if (ent == "amp") r += '&';
        else if (ent == "lt") r += '<';
        else if (ent == "gt") r += '>';
        else if (ent == "quot") r += '"';
        else if (ent == "apos") r += '\'';
        else if (!ent.empty() && ent[0] == '#') {
            const unsigned long cp = ent.size() > 1 && (ent[1] == 'x' || ent[1] == 'X') ? strtoul(ent.c_str() + 2, nullptr, 16) : strtoul(ent.c_str() + 1, nullptr, 10);
            r += narrow(std::wstring(1, (wchar_t)cp));
        } else {
            r += '&' + ent + ';';
        }
        i = semi;
    }
    return widen(r);
}

// Теги с этим именем по порядку: текст каждого от «<» до «>»
std::vector<std::string> tags(const std::string& xml, const char* name) {
    std::vector<std::string> out;
    const std::string open = std::string("<") + name;
    for (size_t at = xml.find(open); at != std::string::npos; at = xml.find(open, at + 1)) {
        const char next = at + open.size() < xml.size() ? xml[at + open.size()] : '>';
        if (!isspace((unsigned char)next) && next != '>' && next != '/') continue; // <imageX — другой тег
        const size_t end = xml.find('>', at);
        out.push_back(xml.substr(at, end == std::string::npos ? std::string::npos : end - at));
    }
    return out;
}

// Атрибут тега <toast …>: launch="…", activationType="…"
std::wstring toastAttr(const std::string& xml, const char* name) {
    const auto t = tags(xml, "toast");
    return t.empty() ? std::wstring() : tagAttr(t.front(), name);
}

// Активатор уведомлений программы: свой CLSID в реестре (новый способ регистрации) или в ярлыке меню «Пуск»
CLSID findActivator(const std::wstring& aumid);

CLSID activatorFor(const std::wstring& aumid) {
    // Обход ярлыков — доли секунды: ответ запоминаем на программу
    static std::mutex m;
    static std::map<std::wstring, CLSID> cache;
    {
        std::lock_guard lock(m);
        if (auto it = cache.find(toLower(aumid)); it != cache.end()) return it->second;
    }
    const CLSID c = findActivator(aumid);
    std::lock_guard lock(m);
    cache[toLower(aumid)] = c;
    return c;
}

CLSID findActivator(const std::wstring& aumid) {
    CLSID clsid{};
    const std::wstring key = L"Software\\Classes\\AppUserModelId\\" + aumid;
    for (HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        wchar_t buf[64];
        DWORD size = sizeof(buf);
        if (RegGetValueW(root, key.c_str(), L"CustomActivator", RRF_RT_REG_SZ, nullptr, buf, &size) == ERROR_SUCCESS && SUCCEEDED(CLSIDFromString(buf, &clsid)))
            return clsid;
    }
    // Ярлык меню «Пуск» с этим AUMID — у него и ToastActivatorCLSID
    const std::wstring lnk = shortcutFor(aumid);
    if (lnk.empty()) return clsid;
    ComPtr<IPropertyStore> props;
    if (FAILED(SHGetPropertyStoreFromParsingName(lnk.c_str(), nullptr, GPS_DEFAULT, IID_PPV_ARGS(&props)))) return clsid;
    PROPVARIANT v;
    PropVariantInit(&v);
    if (SUCCEEDED(props->GetValue(PKEY_AppUserModel_ToastActivatorCLSID, &v)) && v.vt == VT_CLSID && v.puuid) clsid = *v.puuid;
    PropVariantClear(&v);
    return clsid;
}

std::wstring findShortcut(const std::wstring& aumid) {
    wchar_t dirs[2][MAX_PATH]{};
    SHGetFolderPathW(nullptr, CSIDL_PROGRAMS, nullptr, 0, dirs[0]);
    SHGetFolderPathW(nullptr, CSIDL_COMMON_PROGRAMS, nullptr, 0, dirs[1]);
    std::vector<std::wstring> stack{dirs[0], dirs[1]};
    int seen = 0;
    while (!stack.empty() && seen < 3000) {
        const std::wstring dir = stack.back();
        stack.pop_back();
        WIN32_FIND_DATAW fd;
        HANDLE h = FindFirstFileW((dir + L"\\*").c_str(), &fd);
        if (h == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.cFileName[0] == L'.') continue;
            const std::wstring path = dir + L"\\" + fd.cFileName;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                stack.push_back(path);
                continue;
            }
            const size_t len = wcslen(fd.cFileName);
            if (len < 4 || _wcsicmp(fd.cFileName + len - 4, L".lnk") != 0) continue;
            ++seen;
            ComPtr<IPropertyStore> props;
            if (FAILED(SHGetPropertyStoreFromParsingName(path.c_str(), nullptr, GPS_DEFAULT, IID_PPV_ARGS(&props)))) continue;
            PROPVARIANT v;
            PropVariantInit(&v);
            bool match = false;
            if (SUCCEEDED(props->GetValue(PKEY_AppUserModel_ID, &v)) && v.vt == VT_LPWSTR && v.pwszVal) match = _wcsicmp(v.pwszVal, aumid.c_str()) == 0;
            PropVariantClear(&v);
            if (!match) continue;
            FindClose(h);
            return path;
        } while (FindNextFileW(h, &fd));
        FindClose(h);
    }
    return {};
}

std::wstring shortcutFor(const std::wstring& aumid) {
    // Обход ярлыков — доли секунды: ответ запоминаем на программу
    static std::mutex m;
    static std::map<std::wstring, std::wstring> cache;
    {
        std::lock_guard lock(m);
        if (auto it = cache.find(toLower(aumid)); it != cache.end()) return it->second;
    }
    std::wstring lnk = findShortcut(aumid);
    std::lock_guard lock(m);
    cache[toLower(aumid)] = lnk;
    return lnk;
}

// Вышло ли вперёд чужое окно (не наше и не то, что было впереди до нажатия) за wait секунд: событие смены активного окна
// (WinEvent в этом потоке), не опрос
std::atomic<HWND> g_foreground = nullptr;
void CALLBACK foregroundEvent(HWINEVENTHOOK, DWORD, HWND hwnd, LONG, LONG, DWORD, DWORD) { g_foreground = hwnd; }

bool cameForward(HWND before, double wait) {
    HWINEVENTHOOK hook = SetWinEventHook(EVENT_SYSTEM_FOREGROUND, EVENT_SYSTEM_FOREGROUND, nullptr, foregroundEvent, 0, 0, WINEVENT_OUTOFCONTEXT);
    auto fresh = [&] {
        HWND fg = GetForegroundWindow();
        DWORD pid = 0;
        if (fg) GetWindowThreadProcessId(fg, &pid);
        return fg && fg != before && pid != GetCurrentProcessId();
    };
    const ULONGLONG until = GetTickCount64() + (ULONGLONG)(wait * 1000.0);
    bool ok = fresh();
    while (!ok) {
        const ULONGLONG now = GetTickCount64();
        if (now >= until) break;
        MsgWaitForMultipleObjects(0, nullptr, FALSE, (DWORD)(until - now), QS_ALLINPUT);
        MSG msg;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE)) DispatchMessageW(&msg);
        ok = fresh();
    }
    if (hook) UnhookWinEvent(hook);
    return ok;
}

// exe активатора уведомлений программы (LocalServer32 его CLSID: "…\Telegram.exe" -ToastActivated); нет — пусто
std::wstring activatorExe(const std::wstring& aumid) {
    const CLSID clsid = activatorFor(aumid);
    wchar_t guid[64];
    if (clsid == CLSID{} || !StringFromGUID2(clsid, guid, (int)std::size(guid))) guid[0] = 0;
    const std::wstring key = std::wstring(L"Software\\Classes\\CLSID\\") + guid + L"\\LocalServer32";
    for (HKEY root : {HKEY_CURRENT_USER, HKEY_LOCAL_MACHINE}) {
        if (!guid[0]) break;
        wchar_t buf[MAX_PATH * 2];
        DWORD size = sizeof(buf);
        if (RegGetValueW(root, key.c_str(), nullptr, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, buf, &size) != ERROR_SUCCESS) continue;
        std::wstring cmd = buf;
        if (!cmd.empty() && cmd[0] == L'"') {
            const size_t end = cmd.find(L'"', 1);
            cmd = end == std::wstring::npos ? std::wstring() : cmd.substr(1, end - 1);
        } else {
            const size_t exe = toLower(cmd).find(L".exe");
            cmd = exe == std::wstring::npos ? std::wstring() : cmd.substr(0, exe + 4);
        }
        return cmd;
    }
    // [M 17.11] Telegram свой активатор в реестре не пишет (регистрирует только у работающей копии) — exe его ярлыка
    const std::wstring lnk = shortcutFor(aumid);
    if (lnk.empty()) return {};
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> pf;
    wchar_t path[MAX_PATH]{};
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || FAILED(link.As(&pf)) ||
        FAILED(pf->Load(lnk.c_str(), STGM_READ)) || FAILED(link->GetPath(path, MAX_PATH, nullptr, 0)))
        return {};
    const size_t n = wcslen(path);
    return n > 4 && _wcsicmp(path + n - 4, L".exe") == 0 ? std::wstring(path) : std::wstring();
}

bool activateNow(const std::wstring& aumid, uint32_t id, HWND before, double wait) {
    const std::string xml = toastPayload(id);
    const std::wstring launch = toastAttr(xml, "launch");
    const std::wstring kind = toastAttr(xml, "activationType");
    // Нажатие пришло к нам — разрешаем программе выйти вперёд (как Windows разрешает её активатору)
    AllowSetForegroundWindow(ASFW_ANY);
    if (_wcsicmp(kind.c_str(), L"protocol") == 0 && !launch.empty()) {
        const bool ok = (INT_PTR)ShellExecuteW(nullptr, L"open", launch.c_str(), nullptr, nullptr, SW_SHOWNORMAL) > 32;
        TLOG("notifications: open %u by protocol: %s", id, ok ? "ok" : "failed");
        return ok;
    }
    if (_wcsicmp(kind.c_str(), L"background") == 0) return false; // фоновое действие без окна — просто программу вперёд
    // Своя программа с активатором COM — как Windows: Activate(AUMID, launch). Без launch — тоже: программа откроется сама
    const CLSID clsid = activatorFor(aumid);
    if (clsid != CLSID{}) {
        ComPtr<INotificationActivationCallback> cb;
        HRESULT hr = CoCreateInstance(clsid, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&cb));
        if (SUCCEEDED(hr)) hr = cb->Activate(aumid.c_str(), launch.c_str(), nullptr, 0);
        // [M 16.11] Discord (Electron) отвечает S_OK и ничего не открывает: его тосты без launch, а пустой вызов он
        // пропускает. Успех — только если программа вышла вперёд; нет — её окно вперёд (или запуск), как без активатора
        const bool shown = SUCCEEDED(hr) && cameForward(before, wait);
        TLOG("notifications: open %u by activator (%s): 0x%08lx, %s", id, launch.empty() ? "no args" : "args", (unsigned long)hr,
             shown ? "came forward" : "nothing came forward");
        if (shown) return true;
    }
    // Упакованная программа (AUMID с «!») — запуск с аргументами уведомления
    if (aumid.find(L'!') != std::wstring::npos) {
        ComPtr<IApplicationActivationManager> mgr;
        DWORD pid = 0;
        if (SUCCEEDED(CoCreateInstance(CLSID_ApplicationActivationManager, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&mgr))) &&
            SUCCEEDED(mgr->ActivateApplication(aumid.c_str(), launch.empty() ? nullptr : launch.c_str(), AO_NONE, &pid))) {
            TLOG("notifications: open %u by package activation", id);
            return true;
        }
    }
    return false;
}

} // namespace

// ───────────────────────── фото отправителя ─────────────────────────

ToastImage toastImage(const std::string& xml) {
    ToastImage out;
    const auto bindings = tags(xml, "binding");
    const bool generic = !bindings.empty() && _wcsicmp(tagAttr(bindings.front(), "template").c_str(), L"ToastGeneric") == 0;
    for (const std::string& img : tags(xml, "image")) {
        const std::wstring src = tagAttr(img, "src");
        if (src.empty()) continue;
        // У ToastGeneric картинка без placement — вложение в тексте (присланное фото), hero — большая сверху: не значок
        if (generic && _wcsicmp(tagAttr(img, "placement").c_str(), L"appLogoOverride") != 0) continue;
        out.src = src;
        out.round = _wcsicmp(tagAttr(img, "hint-crop").c_str(), L"circle") == 0;
        break;
    }
    return out;
}

ToastImage toastPicture(const std::string& xml) {
    ToastImage out;
    const auto bindings = tags(xml, "binding");
    if (bindings.empty() || _wcsicmp(tagAttr(bindings.front(), "template").c_str(), L"ToastGeneric") != 0) return out; // у старых — значок
    for (const std::string& img : tags(xml, "image")) {
        const std::wstring src = tagAttr(img, "src"), place = tagAttr(img, "placement");
        if (src.empty() || (!place.empty() && _wcsicmp(place.c_str(), L"hero") != 0 && _wcsicmp(place.c_str(), L"inline") != 0)) continue;
        out.src = src;
        break;
    }
    return out;
}

std::wstring toastImagePath(const std::wstring& src, const std::wstring& aumid) {
    auto starts = [&](const wchar_t* p) { return _wcsnicmp(src.c_str(), p, wcslen(p)) == 0; };
    std::wstring path;
    if (starts(L"file:")) {
        wchar_t buf[2048];
        DWORD n = 2048;
        if (SUCCEEDED(PathCreateFromUrlW(src.c_str(), buf, &n, 0))) path = buf; // и %20 → пробел («Telegram Desktop»)
    } else if (src.size() > 2 && src[1] == L':' && (src[2] == L'\\' || src[2] == L'/')) {
        path = src;
    } else if (starts(L"ms-appdata:///")) {
        // Данные упакованной программы: local/ → LocalState, roaming/ → RoamingState, temp/ → TempState
        const size_t bang = aumid.find(L'!');
        if (bang == std::wstring::npos) return {};
        static const std::pair<const wchar_t*, const wchar_t*> dirs[] = {{L"local/", L"LocalState"}, {L"roaming/", L"RoamingState"}, {L"temp/", L"TempState"}};
        std::wstring rest = src.substr(wcslen(L"ms-appdata:///"));
        for (const auto& [prefix, dir] : dirs) {
            if (_wcsnicmp(rest.c_str(), prefix, wcslen(prefix)) != 0) continue;
            rest = rest.substr(wcslen(prefix));
            std::vector<wchar_t> buf(rest.begin(), rest.end());
            buf.push_back(0);
            UrlUnescapeW(buf.data(), nullptr, nullptr, URL_UNESCAPE_INPLACE);
            rest = buf.data();
            if (rest.find(L"..") != std::wstring::npos) return {}; // не выше папки программы
            std::replace(rest.begin(), rest.end(), L'/', L'\\');
            wchar_t local[MAX_PATH];
            if (!GetEnvironmentVariableW(L"LOCALAPPDATA", local, MAX_PATH)) return {};
            path = std::wstring(local) + L"\\Packages\\" + aumid.substr(0, bang) + L"\\" + dir + L"\\" + rest;
            break;
        }
    }
    // Только файл на этом ПК: сетевой путь может ждать ответа минутами
    if (path.empty() || path.rfind(L"\\\\", 0) == 0) return {};
    return path;
}

bool noticePhotoFromFile(const std::wstring& path, bool round, Notice& n) {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa) || (fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fa.nFileSizeHigh ||
        fa.nFileSizeLow > (16u << 20))
        return false;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICBitmapClipper> clip;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) || FAILED(dec->GetFrame(0, &frame)))
        return false;
    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || std::min(w, h) < kPhotoMin) return false;
    // Квадрат из середины — как обрезает Windows
    const UINT side = std::min(w, h);
    const WICRect square{(INT)(w - side) / 2, (INT)(h - side) / 2, (INT)side, (INT)side};
    if (FAILED(wic->CreateBitmapClipper(&clip)) || FAILED(clip->Initialize(frame.Get(), &square))) return false;
    if (FAILED(wic->CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(clip.Get(), kPhotoSide, kPhotoSide, WICBitmapInterpolationModeHighQualityCubic)))
        return false;
    if (FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return false;
    std::vector<uint8_t> px(kPhotoSide * kPhotoSide * 4);
    if (FAILED(conv->CopyPixels(nullptr, kPhotoSide * 4, (UINT)px.size(), px.data()))) return false;
    n.photo = std::move(px);
    n.photoSide = kPhotoSide;
    n.photoRound = round;
    return true;
}

ToastReply toastReply(const std::string& xml) {
    ToastReply out;
    for (const std::string& in : tags(xml, "input")) {
        if (_wcsicmp(tagAttr(in, "type").c_str(), L"text") != 0) continue;
        const std::wstring id = tagAttr(in, "id");
        if (id.empty()) continue;
        for (const std::string& act : tags(xml, "action"))
            if (tagAttr(act, "hint-inputId") == id) {
                out.inputId = id;
                out.placeholder = tagAttr(in, "placeHolderContent");
                out.arguments = tagAttr(act, "arguments");
                if (out.arguments.empty()) out.inputId.clear();
                return out;
            }
    }
    return ToastReply{};
}

bool NotificationService::replyNow(const std::wstring& aumid, uint32_t id, const std::wstring& text, std::string* why) {
    auto fail = [&](const char* w) {
        if (why) *why = w;
        TLOG("notifications: reply to %u: %s", id, w);
        return false;
    };
    const ToastReply rp = toastReply(toastPayload(id));
    if (rp.arguments.empty()) return fail("no reply field in the toast");
    const CLSID clsid = activatorFor(aumid);
    if (clsid == CLSID{}) return fail("the app has no activator");
    ComPtr<INotificationActivationCallback> cb;
    HRESULT hr = CoCreateInstance(clsid, nullptr, CLSCTX_LOCAL_SERVER, IID_PPV_ARGS(&cb));
    if (FAILED(hr)) return fail("the activator did not start");
    NOTIFICATION_USER_INPUT_DATA data{rp.inputId.c_str(), text.c_str()};
    hr = cb->Activate(aumid.c_str(), rp.arguments.c_str(), &data, 1);
    TLOG("notifications: reply to %u by activator: 0x%08lx", id, (unsigned long)hr);
    if (FAILED(hr)) return fail("the activator refused");
    if (why) why->clear();
    return true;
}

void NotificationService::reply(const Notice& n, const std::wstring& text, HWND notify) {
    const std::wstring aumid = n.aumid;
    const uint32_t id = n.id;
    std::thread([aumid, id, text, notify] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        bool ok = false;
        try {
            ok = replyNow(aumid, id, text);
        } catch (...) {
        }
        CoUninitialize();
        if (notify) PostMessageW(notify, WM_APP_NOTIFY, 3, ok ? 1 : 0);
    }).detach();
}

bool noticePictureFromFile(const std::wstring& path, UINT maxSide, Notice& n) {
    WIN32_FILE_ATTRIBUTE_DATA fa;
    if (!GetFileAttributesExW(path.c_str(), GetFileExInfoStandard, &fa) || (fa.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) || fa.nFileSizeHigh ||
        fa.nFileSizeLow > (32u << 20))
        return false;
    ComPtr<IWICImagingFactory> wic;
    ComPtr<IWICBitmapDecoder> dec;
    ComPtr<IWICBitmapFrameDecode> frame;
    ComPtr<IWICBitmapScaler> scaler;
    ComPtr<IWICFormatConverter> conv;
    if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&wic)))) return false;
    if (FAILED(wic->CreateDecoderFromFilename(path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &dec)) || FAILED(dec->GetFrame(0, &frame)))
        return false;
    UINT w = 0, h = 0;
    if (FAILED(frame->GetSize(&w, &h)) || std::min(w, h) < 16) return false;
    const double k = std::min(1.0, (double)maxSide / std::max(w, h));
    const UINT sw = std::max(1u, (UINT)std::lround(w * k)), sh = std::max(1u, (UINT)std::lround(h * k));
    if (FAILED(wic->CreateBitmapScaler(&scaler)) || FAILED(scaler->Initialize(frame.Get(), sw, sh, WICBitmapInterpolationModeHighQualityCubic))) return false;
    if (FAILED(wic->CreateFormatConverter(&conv)) ||
        FAILED(conv->Initialize(scaler.Get(), GUID_WICPixelFormat32bppPBGRA, WICBitmapDitherTypeNone, nullptr, 0, WICBitmapPaletteTypeCustom)))
        return false;
    std::vector<uint8_t> px((size_t)sw * sh * 4);
    if (FAILED(conv->CopyPixels(nullptr, sw * 4, (UINT)px.size(), px.data()))) return false;
    n.picture = std::move(px);
    n.pictureW = sw;
    n.pictureH = sh;
    return true;
}

std::string NotificationService::describe(uint32_t id, const std::wstring& aumid) {
    const std::string xml = toastPayload(id);
    const CLSID clsid = activatorFor(aumid);
    wchar_t guid[64] = L"-";
    if (clsid != CLSID{}) StringFromGUID2(clsid, guid, 64);
    // Фото отправителя: адрес из тоста → файл → получилось ли
    const ToastImage image = toastImage(xml);
    std::string photo = "-";
    if (!image.src.empty()) {
        const std::wstring path = toastImagePath(image.src, aumid);
        Notice probe;
        photo = narrow(image.src).substr(0, 200) + (image.round ? " (circle)" : "") + " -> " +
                (path.empty() ? std::string("not a local file") : noticePhotoFromFile(path, image.round, probe) ? "ok" : "not loaded");
    }
    const ToastImage pic = toastPicture(xml);
    std::string picture = "-";
    if (!pic.src.empty()) {
        const std::wstring path = toastImagePath(pic.src, aumid);
        Notice probe;
        picture = narrow(pic.src).substr(0, 200) + " -> " +
                  (path.empty() ? std::string("not a local file") : noticePictureFromFile(path, 360, probe) ? "ok" : "not loaded");
    }
    photo += " | picture " + picture;
    char line[2560];
    snprintf(line, sizeof(line), "%u | %s | payload %zu B | launch=\"%s\" | activationType=%s | activator %s | photo %s", id, narrow(aumid).c_str(), xml.size(),
             narrow(toastAttr(xml, "launch")).substr(0, 300).c_str(), narrow(toastAttr(xml, "activationType")).c_str(), narrow(guid).c_str(), photo.c_str());
    return line;
}

void NotificationService::activate(const Notice& n, HWND notify, double wait) {
    const std::wstring aumid = n.aumid;
    const uint32_t id = n.id;
    HWND before = GetForegroundWindow();
    std::thread([aumid, id, notify, before, wait] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
        bool ok = false;
        try {
            // Активатор запускает вторую копию программы (Telegram.exe -ToastActivated), и она, как из Dock, просит первую
            // открыть чат — со страховкой от сломанной фоновой копии (platform/Launcher.h → RelaunchGuard)
            const RelaunchGuard guard = aumid.empty() ? RelaunchGuard{} : beforeRelaunch(activatorExe(aumid));
            ok = !aumid.empty() && activateNow(aumid, id, before, wait);
            if (guard.oldPid && relaunchFailed(guard, nullptr)) ok = activateNow(aumid, id, before, wait);
        } catch (...) {
        }
        CoUninitialize();
        if (!ok && notify) PostMessageW(notify, WM_APP_NOTIFY, 2, (LPARAM) new std::wstring(aumid)); // просто программу вперёд
    }).detach();
}

} // namespace tahoe
