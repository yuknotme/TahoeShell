#include "ui/InfoWindow.h"
#include "core/Lang.h"
#include "core/Log.h"
#include "design/Design.h"
#include "platform/AppleIcons.h"
#include "platform/ShellOps.h"
#include "render/Draw2D.h"

#include <aclapi.h>
#include <propkey.h>
#include <sddl.h>

#include <thread>

namespace tahoe {

namespace {

// Сокращения месяцев и полные названия — как в Finder («3 сент. 2026 г.», «21 октября 2026 г.»; по-английски
// «Sep 3, 2026», «October 21, 2026»)
const wchar_t* kMonthShort[12] = {L"янв.", L"февр.", L"мар.", L"апр.", L"мая", L"июн.", L"июл.", L"авг.", L"сент.", L"окт.", L"нояб.", L"дек."};
const wchar_t* kMonthLong[12] = {L"января", L"февраля", L"марта", L"апреля", L"мая", L"июня",
                                 L"июля", L"августа", L"сентября", L"октября", L"ноября", L"декабря"};
const wchar_t* kMonthShortEn[12] = {L"Jan", L"Feb", L"Mar", L"Apr", L"May", L"Jun", L"Jul", L"Aug", L"Sep", L"Oct", L"Nov", L"Dec"};
const wchar_t* kMonthLongEn[12] = {L"January", L"February", L"March", L"April", L"May", L"June",
                                   L"July", L"August", L"September", L"October", L"November", L"December"};

bool localTime(FILETIME ft, SYSTEMTIME& st) {
    if (ft.dwHighDateTime == 0 && ft.dwLowDateTime == 0) return false;
    FILETIME local{};
    return FileTimeToLocalFileTime(&ft, &local) && FileTimeToSystemTime(&local, &st);
}

std::wstring timeOf(const SYSTEMTIME& st) {
    wchar_t buf[64]{};
    GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, buf, 64);
    return buf;
}

std::wstring dateShort(FILETIME ft) {
    SYSTEMTIME st{};
    if (!localTime(ft, st)) return L"—";
    if (lang::en()) // «Oct 23, 2026 at 10:36 AM»
        return std::wstring(kMonthShortEn[st.wMonth - 1]) + L" " + std::to_wstring(st.wDay) + L", " + std::to_wstring(st.wYear) + L" at " + timeOf(st);
    return std::to_wstring(st.wDay) + L" " + kMonthShort[st.wMonth - 1] + L" " + std::to_wstring(st.wYear) + L" г., " + timeOf(st);
}

std::wstring dateLong(FILETIME ft) {
    SYSTEMTIME st{};
    if (!localTime(ft, st)) return L"—";
    if (lang::en()) // «October 23, 2026 at 10:36 AM»
        return std::wstring(kMonthLongEn[st.wMonth - 1]) + L" " + std::to_wstring(st.wDay) + L", " + std::to_wstring(st.wYear) + L" at " + timeOf(st);
    return std::to_wstring(st.wDay) + L" " + kMonthLong[st.wMonth - 1] + L" " + std::to_wstring(st.wYear) + L" г. в " + timeOf(st);
}

// «Сегодня, 22:25», «Вчера, 9:10», иначе дата
std::wstring dateRelative(FILETIME ft) {
    SYSTEMTIME st{}, now{};
    if (!localTime(ft, st)) return L"—";
    GetLocalTime(&now);
    auto dayNo = [](const SYSTEMTIME& s) {
        FILETIME f{};
        SYSTEMTIME d = s;
        d.wHour = d.wMinute = d.wSecond = d.wMilliseconds = 0;
        SystemTimeToFileTime(&d, &f);
        return (((uint64_t)f.dwHighDateTime << 32) | f.dwLowDateTime) / 864000000000ull;
    };
    const uint64_t a = dayNo(st), b = dayNo(now);
    if (a == b) return lang::trf(L"Сегодня, {0}", {timeOf(st)});
    if (a + 1 == b) return lang::trf(L"Вчера, {0}", {timeOf(st)});
    return dateShort(ft);
}

// Разряды через узкий неразрывный пробел: «545 209 997»; по-английски — запятые: «545,209,997»
std::wstring groupDigits(uint64_t v) {
    std::wstring s = std::to_wstring(v), out;
    for (size_t i = 0; i < s.size(); ++i) {
        if (i && (s.size() - i) % 3 == 0) out += lang::en() ? L',' : L' ';
        out += s[i];
    }
    return out;
}

// Как Finder — десятичные единицы: «12 КБ», «545,2 МБ», «1,23 ГБ»
std::wstring human(uint64_t b) {
    if (b < 1000) return lang::trf(L"{0} байт", {std::to_wstring(b)});
    const std::wstring units[] = {lang::tr(L"КБ"), lang::tr(L"МБ"), lang::tr(L"ГБ"), lang::tr(L"ТБ")};
    double v = b / 1000.0;
    int u = 0;
    while (v >= 1000 && u < 3) {
        v /= 1000;
        ++u;
    }
    return lang::number(v, u == 0 ? 0 : u == 1 ? 1 : 2) + L" " + units[u];
}

std::wstring takeStr(PWSTR s) {
    std::wstring out = s ? s : L"";
    CoTaskMemFree(s);
    return out;
}

// Права доступа к объекту: кто и что может (ACL), и что можем мы
void readAccess(const std::wstring& path, InfoWindow::Data& d) {
    PACL dacl = nullptr;
    PSECURITY_DESCRIPTOR sd = nullptr;
    if (GetNamedSecurityInfoW(path.c_str(), SE_FILE_OBJECT, DACL_SECURITY_INFORMATION, nullptr, nullptr, &dacl, nullptr, &sd) != ERROR_SUCCESS)
        return;
    // Наш SID
    std::vector<BYTE> me;
    HANDLE token = nullptr;
    if (OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &token)) {
        DWORD len = 0;
        GetTokenInformation(token, TokenUser, nullptr, 0, &len);
        me.resize(len);
        if (!GetTokenInformation(token, TokenUser, me.data(), len, &len)) me.clear();
        CloseHandle(token);
    }
    PSID mySid = me.empty() ? nullptr : reinterpret_cast<TOKEN_USER*>(me.data())->User.Sid;
    struct Entry {
        std::vector<BYTE> sid;
        ACCESS_MASK allow = 0, deny = 0;
    };
    std::vector<Entry> entries;
    ACL_SIZE_INFORMATION info{};
    if (dacl && GetAclInformation(dacl, &info, sizeof(info), AclSizeInformation)) {
        for (DWORD i = 0; i < info.AceCount; ++i) {
            void* ace = nullptr;
            if (!GetAce(dacl, i, &ace)) continue;
            auto* h = static_cast<ACE_HEADER*>(ace);
            if (h->AceFlags & INHERIT_ONLY_ACE) continue; // только для вложенного — к самому объекту не относится
            PSID sid = nullptr;
            ACCESS_MASK mask = 0;
            bool deny = false;
            if (h->AceType == ACCESS_ALLOWED_ACE_TYPE) {
                auto* a = static_cast<ACCESS_ALLOWED_ACE*>(ace);
                sid = &a->SidStart;
                mask = a->Mask;
            } else if (h->AceType == ACCESS_DENIED_ACE_TYPE) {
                auto* a = static_cast<ACCESS_DENIED_ACE*>(ace);
                sid = &a->SidStart;
                mask = a->Mask;
                deny = true;
            } else {
                continue;
            }
            auto it = std::find_if(entries.begin(), entries.end(), [&](const Entry& e) { return EqualSid((PSID)e.sid.data(), sid); });
            if (it == entries.end()) {
                Entry e;
                e.sid.assign((BYTE*)sid, (BYTE*)sid + GetLengthSid(sid));
                entries.push_back(std::move(e));
                it = entries.end() - 1;
            }
            (deny ? it->deny : it->allow) |= mask;
        }
    }
    auto rightsText = [](ACCESS_MASK allow, ACCESS_MASK deny) -> std::wstring {
        if (deny & (FILE_READ_DATA | GENERIC_READ | GENERIC_ALL)) return L"Нет доступа";
        if ((allow & FILE_ALL_ACCESS) == FILE_ALL_ACCESS || (allow & GENERIC_ALL)) return L"Полный доступ";
        const bool r = allow & (FILE_READ_DATA | GENERIC_READ), w = allow & (FILE_WRITE_DATA | GENERIC_WRITE);
        if (r && w) return L"Чтение и запись";
        if (r) return L"Только чтение";
        if (w) return L"Только запись";
        return L"Особые права";
    };
    for (const Entry& e : entries) {
        wchar_t name[256]{}, domain[256]{};
        DWORD nl = 256, dl = 256;
        SID_NAME_USE use = SidTypeUnknown;
        InfoWindow::Access a;
        if (LookupAccountSidW(nullptr, (PSID)e.sid.data(), name, &nl, domain, &dl, &use)) {
            a.name = name;
        } else {
            // Метки программ из Магазина (S-1-15-…) — служебные, у Finder таких нет; прочие — как пишет Windows
            const SID_IDENTIFIER_AUTHORITY* auth = GetSidIdentifierAuthority((PSID)e.sid.data());
            if (auth && auth->Value[5] == 15) continue;
            a.name = L"Неизвестная учётная запись";
        }
        a.group = use == SidTypeGroup || use == SidTypeWellKnownGroup || use == SidTypeAlias;
        a.me = mySid && EqualSid(mySid, (PSID)e.sid.data());
        if (a.me) a.name += L" " + lang::tr(L"(я)");
        a.rights = rightsText(e.allow, e.deny);
        d.access.push_back(std::move(a));
    }
    std::stable_sort(d.access.begin(), d.access.end(), [](const InfoWindow::Access& x, const InfoWindow::Access& y) { return x.me && !y.me; });
    // Что можем мы сами (с учётом групп)
    if (mySid && dacl) {
        TRUSTEE_W t{};
        BuildTrusteeWithSidW(&t, mySid);
        ACCESS_MASK mask = 0;
        if (GetEffectiveRightsFromAclW(dacl, &t, &mask) == ERROR_SUCCESS) {
            const bool r = mask & FILE_READ_DATA, w = mask & FILE_WRITE_DATA;
            d.accessSummary = r && w ? L"Вы можете читать и записывать" : r ? L"Вы можете только читать" : w ? L"Вы можете только записывать"
                                                                                                               : L"У Вас нет доступа";
        }
    }
    LocalFree(sd);
}

// Размер папки: файлы (байты и место на диске по кластерам) и число объектов, без перехода по ссылкам-точкам
void walk(const std::wstring& dir, uint64_t cluster, InfoWindow::Data& d, const std::atomic<bool>& cancel, ULONGLONG& lastPost,
          const std::function<void()>& progress) {
    WIN32_FIND_DATAW fd;
    HANDLE h = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
    if (h == INVALID_HANDLE_VALUE) return;
    do {
        if (cancel) break;
        if (wcscmp(fd.cFileName, L".") == 0 || wcscmp(fd.cFileName, L"..") == 0) continue;
        ++d.objects;
        if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
            if (!(fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT)) walk(dir + L"\\" + fd.cFileName, cluster, d, cancel, lastPost, progress);
            continue;
        }
        const uint64_t size = ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
        d.bytes += size;
        d.onDisk += cluster ? (size + cluster - 1) / cluster * cluster : size;
        if (GetTickCount64() - lastPost > 250) {
            lastPost = GetTickCount64();
            progress();
        }
    } while (FindNextFileW(h, &fd));
    FindClose(h);
}

} // namespace

// ───────────────────────────── данные ─────────────────────────────

void InfoWindow::postUi(std::function<void()> fn) {
    auto* p = new std::function<void()>(std::move(fn));
    if (!app_ || !PostMessageW(app_, WM_APP_DESKTOP, 0, reinterpret_cast<LPARAM>(p))) delete p;
}

void InfoWindow::openFor(const std::wstring& parsing, const MonitorInfo& monitor, POINT at) {
    if (isOpen() && parsing == parsing_) {
        SetForegroundWindow(inputWindow());
        return;
    }
    if (cancel_) *cancel_ = true;
    parsing_ = parsing;
    data_ = Data{};
    const size_t slash = parsing.find_last_of(L"\\/");
    data_.name = slash == std::wstring::npos ? parsing : parsing.substr(slash + 1);
    icon_.Reset();
    preview_.Reset();
    titleIcon_.Reset();
    title_ = lang::trf(L"{0} — свойства", {data_.name});
    windowTitle = title_;
    windowTitleRaw = true;
    for (Section& s : sections_) s.open = true;
    const auto& d = env_.cfg->theme().desktopWindows;
    openWindow(monitor, SIZE{(LONG)d.infoWidth, 420}, at);
    relayout();
    load();
}

void InfoWindow::onHide() {
    // Окно закрыли — обход папки останавливается, запоздавшие итоги отбрасываются (gen_). Раньше счёт шёл до конца
    // диска и раз в 250 мс слал обновления закрытому окну
    if (cancel_) *cancel_ = true;
    ++gen_;
    TahoeWindow::onHide();
}

void InfoWindow::load() {
    const uint64_t gen = ++gen_;
    cancel_ = std::make_shared<std::atomic<bool>>(false);
    const std::wstring parsing = parsing_;
    const int previewPx = (int)std::ceil(env_.cfg->theme().desktopWindows.infoPreview * scale() * 2);
    auto cancel = cancel_;
    // Значки Apple из выгрузки — как в Dock: стиль и цвет папок
    const appleicons::Style style = appleicons::styleFrom(env_.cfg->theme().iconAppearance, env_.cfg->isDark());
    const std::string folderColor = appleicons::folderColor(env_.cfg->theme().folderColor, env_.cfg->theme().accent);
    std::thread([this, gen, parsing, previewPx, cancel, style, folderColor] {
        CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
        Data d;
        ComPtr<IShellItem2> si;
        if (SUCCEEDED(SHCreateItemFromParsingName(parsing.c_str(), nullptr, IID_PPV_ARGS(&si)))) {
            PWSTR s = nullptr;
            if (SUCCEEDED(si->GetDisplayName(SIGDN_NORMALDISPLAY, &s))) d.name = takeStr(s);
            SFGAOF attr = 0;
            si->GetAttributes(SFGAO_FOLDER | SFGAO_STREAM | SFGAO_FILESYSTEM, &attr);
            d.folder = (attr & SFGAO_FOLDER) && !(attr & SFGAO_STREAM);
            d.fileSystem = (attr & SFGAO_FILESYSTEM) != 0;
            if (d.fileSystem && SUCCEEDED(si->GetDisplayName(SIGDN_FILESYSPATH, &s))) d.path = takeStr(s);
            if (SUCCEEDED(si->GetString(PKEY_ItemTypeText, &s))) d.kind = takeStr(s);
            // У Windows тип папки — на её языке («File folder»), у Finder — «Папка» на языке интерфейса (пусто — «Тип:»
            // переводит сам)
            if (d.folder && d.fileSystem) d.kind.clear();
            si->GetFileTime(PKEY_DateCreated, &d.created);
            si->GetFileTime(PKEY_DateModified, &d.modified);
            si->GetFileTime(PKEY_DateAccessed, &d.accessed);
            if (!d.folder && SUCCEEDED(si->GetUInt64(PKEY_Size, &d.bytes))) d.sizeKnown = d.sizeDone = true;
            // «Где»: родительские папки от диска («Локальный диск (C:) ▸ Users ▸ имя»). У файлов на диске — по пути:
            // в пространстве оболочки папка пользователя лежит «на Рабочем столе», и цепочка начиналась бы с него
            std::vector<std::wstring> chain;
            if (!d.path.empty()) {
                const size_t slash = d.path.find_last_of(L'\\');
                const std::wstring dir = slash == std::wstring::npos ? std::wstring() : d.path.substr(0, slash);
                // Корень: «C:\» или «\\сервер\ресурс»
                size_t pos = 0;
                if (dir.rfind(L"\\\\", 0) == 0) {
                    pos = dir.find(L'\\', 2);
                    pos = pos == std::wstring::npos ? dir.size() : dir.find(L'\\', pos + 1);
                    if (pos == std::wstring::npos) pos = dir.size();
                } else {
                    pos = std::min<size_t>(dir.size(), 2);
                }
                std::wstring prefix = dir.substr(0, pos) + (dir.rfind(L"\\\\", 0) == 0 ? L"" : L"\\");
                for (;;) {
                    std::wstring shown;
                    ComPtr<IShellItem> part;
                    PWSTR p = nullptr;
                    if (SUCCEEDED(SHCreateItemFromParsingName(prefix.c_str(), nullptr, IID_PPV_ARGS(&part))) &&
                        SUCCEEDED(part->GetDisplayName(SIGDN_NORMALDISPLAY, &p)))
                        shown = takeStr(p);
                    if (shown.empty()) shown = prefix;
                    chain.push_back(shown);
                    if (pos >= dir.size()) break;
                    const size_t next = dir.find(L'\\', pos + 1);
                    const size_t end = next == std::wstring::npos ? dir.size() : next;
                    prefix = dir.substr(0, end);
                    pos = end;
                }
            }
            ComPtr<IShellItem> cur;
            if (chain.empty()) si->GetParent(&cur);
            while (cur && chain.size() < 12) {
                PWSTR p = nullptr;
                std::wstring parse;
                if (SUCCEEDED(cur->GetDisplayName(SIGDN_DESKTOPABSOLUTEPARSING, &p))) parse = takeStr(p);
                // Выше диска («Этот компьютер», «Рабочий стол») не поднимаемся
                if (parse.empty() || parse.rfind(L"::", 0) == 0) break;
                if (SUCCEEDED(cur->GetDisplayName(SIGDN_NORMALDISPLAY, &p))) chain.insert(chain.begin(), takeStr(p));
                ComPtr<IShellItem> up;
                if (FAILED(cur->GetParent(&up))) break;
                cur = up;
            }
            for (size_t i = 0; i < chain.size(); ++i) d.where += (i ? L" ▸ " : L"") + chain[i];
            // «Подробнее»: что Windows знает о файле
            PROPVARIANT pv;
            PropVariantInit(&pv);
            if (SUCCEEDED(si->GetString(PKEY_Image_Dimensions, &s))) {
                std::wstring dims = takeStr(s); // «860 x 1024» → «860 × 1024», как у Finder
                for (size_t p; (p = dims.find(L" x ")) != std::wstring::npos;) dims.replace(p, 3, L" × ");
                d.details.push_back({L"Размеры:", dims});
            }
            ULONGLONG dur = 0;
            if (SUCCEEDED(si->GetUInt64(PKEY_Media_Duration, &dur)) && dur) {
                const uint64_t sec = dur / 10000000ull;
                wchar_t buf[32]{};
                if (sec >= 3600) swprintf(buf, 32, L"%llu:%02llu:%02llu", sec / 3600, sec / 60 % 60, sec % 60);
                else swprintf(buf, 32, L"%llu:%02llu", sec / 60, sec % 60);
                d.details.push_back({L"Длительность:", buf});
            }
            if (SUCCEEDED(si->GetString(PKEY_FileVersion, &s))) d.details.push_back({L"Версия:", takeStr(s)});
            if (SUCCEEDED(si->GetString(PKEY_Link_TargetParsingPath, &s))) d.details.push_back({L"Оригинал:", takeStr(s)});
        }
        if (!d.path.empty()) {
            const DWORD a = GetFileAttributesW(d.path.c_str());
            if (a != INVALID_FILE_ATTRIBUTES) {
                d.readOnly = (a & FILE_ATTRIBUTE_READONLY) != 0;
                d.hidden = (a & FILE_ATTRIBUTE_HIDDEN) != 0;
            }
            readAccess(d.path, d);
        }
        // Папка и программа (exe, ярлык) с двойником на Mac — значок Apple, как в Dock
        std::wstring apple;
        if (d.folder && d.fileSystem && !d.path.empty()) {
            apple = appleicons::folder(appleicons::folderKind(d.path), folderColor, 256);
        } else if (!d.path.empty()) {
            std::wstring ext = d.path.substr(d.path.find_last_of(L'.') == std::wstring::npos ? d.path.size() : d.path.find_last_of(L'.'));
            for (wchar_t& ch : ext) ch = (wchar_t)towlower(ch);
            if (ext == L".exe" || ext == L".lnk") apple = appleicons::forWindowsApp(d.name, ext == L".exe" ? d.path : std::wstring(), L"", style, 256);
        }
        d.icon = IconLoader::loadNow(apple.empty() ? parsing : apple, 64, {});
        d.preview = apple.empty() ? IconLoader::loadNow(L"thumb:" + parsing, previewPx, {}) : IconLoader::loadNow(apple, previewPx, {});
        if (!d.preview.valid()) d.preview = IconLoader::loadNow(parsing, previewPx, {});
        if (!d.folder && d.fileSystem && !d.path.empty() && d.sizeKnown) {
            // Место на диске — по кластерам тома
            DWORD spc = 0, bps = 0, fc = 0, tc = 0;
            std::wstring root = d.path.substr(0, 3);
            if (GetDiskFreeSpaceW(root.c_str(), &spc, &bps, &fc, &tc) && spc && bps) {
                const uint64_t cl = (uint64_t)spc * bps;
                d.onDisk = (d.bytes + cl - 1) / cl * cl;
            }
        }
        postUi([this, gen, d] { apply(d, gen); });
        // Размер папки — обход в этом же потоке, с промежуточными итогами
        if (d.folder && !d.path.empty() && !*cancel) {
            Data acc = d;
            acc.sizeKnown = true;
            DWORD spc = 0, bps = 0, fc = 0, tc = 0;
            uint64_t cluster = 0;
            if (GetDiskFreeSpaceW(d.path.substr(0, 3).c_str(), &spc, &bps, &fc, &tc)) cluster = (uint64_t)spc * bps;
            ULONGLONG last = GetTickCount64();
            auto progress = [&] {
                Data snap = acc;
                snap.icon = {};
                snap.preview = {};
                postUi([this, gen, snap] {
                    if (gen != gen_) return;
                    data_.bytes = snap.bytes;
                    data_.onDisk = snap.onDisk;
                    data_.objects = snap.objects;
                    data_.sizeKnown = true;
                    relayout();
                    invalidate();
                });
            };
            walk(d.path, cluster, acc, *cancel, last, progress);
            if (!*cancel) {
                Data snap = acc;
                snap.icon = {};
                snap.preview = {};
                postUi([this, gen, snap] {
                    if (gen != gen_) return;
                    data_.bytes = snap.bytes;
                    data_.onDisk = snap.onDisk;
                    data_.objects = snap.objects;
                    data_.sizeKnown = data_.sizeDone = true;
                    relayout();
                    invalidate();
                });
            }
        }
        CoUninitialize();
    }).detach();
}

void InfoWindow::apply(Data d, uint64_t gen) {
    if (gen != gen_) return;
    const bool keepSize = data_.sizeKnown && d.folder; // промежуточный итог папки мог прийти раньше
    const uint64_t b = data_.bytes, o = data_.onDisk, n = data_.objects;
    data_ = std::move(d);
    if (keepSize) {
        data_.bytes = b;
        data_.onDisk = o;
        data_.objects = n;
        data_.sizeKnown = true;
    }
    icon_ = makeBitmap(data_.icon);
    preview_ = makeBitmap(data_.preview);
    titleIcon_ = icon_;
    title_ = lang::trf(L"{0} — свойства", {data_.name});
    relayout();
    invalidate();
}

std::wstring InfoWindow::sizeLine() const {
    if (!data_.sizeKnown) return data_.folder ? L"Подсчёт…" : L"—";
    std::wstring s = lang::trf(L"{0} Б", {groupDigits(data_.bytes)});
    if (data_.onDisk) s += L" " + lang::trf(L"({0} на диске)", {human(data_.onDisk)});
    if (data_.folder) s += lang::trf(L", объекты ({0})", {groupDigits(data_.objects) + (data_.sizeDone ? L"" : L"\u2026")});
    return s;
}

std::wstring InfoWindow::headerSize() const {
    if (!data_.sizeKnown) return data_.fileSystem ? L"--" : L"";
    return human(data_.bytes);
}

void InfoWindow::toggleAttribute(DWORD attr, bool on) {
    if (data_.path.empty()) return;
    const std::wstring path = data_.path;
    std::thread([path, attr, on] {
        const DWORD a = GetFileAttributesW(path.c_str());
        if (a == INVALID_FILE_ATTRIBUTES) return;
        SetFileAttributesW(path.c_str(), on ? (a | attr) : (a & ~attr));
        SHChangeNotify(SHCNE_ATTRIBUTES, SHCNF_PATHW | SHCNF_FLUSHNOWAIT, path.c_str(), nullptr);
    }).detach();
    if (attr == FILE_ATTRIBUTE_READONLY) data_.readOnly = on;
    if (attr == FILE_ATTRIBUTE_HIDDEN) data_.hidden = on;
    invalidate();
}

// ───────────────────────────── раскладка ─────────────────────────────

ComPtr<IDWriteTextLayout> InfoWindow::wrapped(const Font& f, const std::wstring& text, float width) {
    ComPtr<IDWriteTextLayout> lay;
    env_.dev->dwrite->CreateTextLayout(text.c_str(), (UINT32)text.size(), f.format.Get(), std::max(1.0f, width), 4000, &lay);
    if (!lay) return lay;
    lay->SetWordWrapping(DWRITE_WORD_WRAPPING_WRAP);
    lay->SetParagraphAlignment(DWRITE_PARAGRAPH_ALIGNMENT_NEAR); // форматы шрифтов центрируют по высоте — здесь от верха строки
    return lay;
}

void InfoWindow::relayout() {
    const auto& d = env_.cfg->theme().desktopWindows;
    auto P = [&](float v) { return pt(v); };
    Font text = design().font(d.infoTextSize, scale());
    const float valueX = P(d.infoLabelColumn + 6), valueW = width_ - valueX - P(d.infoPad);
    auto rowsOf = [&](std::vector<Line>& lines, float& y) {
        for (Line& l : lines) {
            l.y = y;
            float h = P(d.infoLine);
            if (auto lay = wrapped(text, l.value, valueW)) {
                DWRITE_TEXT_METRICS tm{};
                lay->GetMetrics(&tm);
                h = std::max(h, std::ceil(tm.height));
            }
            l.h = h;
            y += h;
        }
    };
    general_.clear();
    general_.push_back({L"Тип:", data_.kind.empty() ? lang::tr(data_.folder ? L"Папка" : L"Файл") : data_.kind});
    if (data_.fileSystem) general_.push_back({L"Размер:", sizeLine()});
    if (!data_.where.empty()) general_.push_back({L"Где:", data_.where});
    general_.push_back({L"Дата создания:", dateShort(data_.created)});
    general_.push_back({L"Дата изменения:", dateShort(data_.modified)});
    details_.clear();
    details_.push_back({L"Использован:", dateLong(data_.accessed)});
    for (const auto& [k, v] : data_.details) details_.push_back({k, v});

    float y = titleHeight() + P(d.infoHeader);
    for (int i = 0; i < 4; ++i) {
        Section& s = sections_[i];
        s.y = y;
        s.h = P(d.infoSectionHeight);
        y += s.h;
        const float body0 = y;
        if (s.open) {
            switch (i) {
            case 0:
                rowsOf(general_, y);
                checksY_ = y + P(6);
                if (!data_.path.empty()) y = checksY_ + P(22) * (data_.folder ? 1 : 2);
                y += P(6);
                break;
            case 1:
                rowsOf(details_, y);
                y += P(6);
                break;
            case 2:
                previewY_ = y + P(4);
                y = previewY_ + P(d.infoPreview) + P(8);
                break;
            default:
                accessY_ = y;
                if (data_.access.empty()) y += P(d.infoLine) + P(6);
                else y += P(d.infoLine) + P(4) + P(d.infoTableRow) * (float)(data_.access.size() + 1) + P(8) + P(24) + P(8);
                break;
            }
        }
        s.bodyH = y - body0;
        y += P(1); // линия
    }
    buttonY_ = y + P(10);
    y = buttonY_ + P(24) + P(d.infoPad);
    contentH_ = y;
    setHeightPt(contentH_ / scale());
}

// ───────────────────────────── рисование ─────────────────────────────

void InfoWindow::drawBody(ID2D1DeviceContext* d2d, float a) {
    const auto& d = env_.cfg->theme().desktopWindows;
    const Palette& pal = env_.cfg->palette();
    auto P = [&](float v) { return pt(v); };
    const float x0 = P(d.infoPad), right = width_ - P(d.infoPad);
    Font text = design().font(d.infoTextSize, scale());
    Font textR = design().font(d.infoTextSize, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Trailing);
    Font bold = design().font(d.infoSectionSize, scale(), DWRITE_FONT_WEIGHT_SEMI_BOLD);
    Font smallFont = design().font(11, scale());
    const Color sep = env_.cfg->isDark() ? Color{1, 1, 1, 0.10f} : Color{0, 0, 0, 0.10f};

    // Шапка: значок, имя, размер, «Изменен:»
    const float top = titleHeight();
    const float ic = P(d.infoIcon);
    if (icon_) d2d->DrawBitmap(icon_.Get(), D2D1::RectF(x0, top + (P(d.infoHeader) - ic) / 2, x0 + ic, top + (P(d.infoHeader) + ic) / 2), a);
    const std::wstring size = headerSize();
    const float sw = design().measure(bold, size);
    const float tx = x0 + ic + P(8);
    design().drawTextRaw(d2d, bold, data_.name, D2D1::RectF(tx, top + P(8), right - sw - P(8), top + P(26)), col(pal.label, a));
    design().drawText(d2d, bold, size, D2D1::RectF(right - sw, top + P(8), right + P(2), top + P(26)), col(pal.label, a));
    design().drawText(d2d, smallFont, lang::trf(L"Изменен: {0}", {dateRelative(data_.modified)}), D2D1::RectF(tx, top + P(26), right, top + P(42)),
                      col(pal.secondaryLabel, a));

    auto line = [&](float y) { d2d->FillRectangle(D2D1::RectF(x0 - P(4), y, right + P(4), y + std::max(1.0f, P(0.5f))), col(sep, a)); };
    line(top + P(d.infoHeader) - P(1));
    const float valueX = P(d.infoLabelColumn + 6), valueW = right - valueX;
    auto drawRows = [&](const std::vector<Line>& rows) {
        for (const Line& l : rows) {
            // Подпись — по правому краю колонки, без переноса и многоточия (шире колонки — заходит в поле слева)
            if (auto lab = wrapped(textR, lang::tr(l.label), P(d.infoLabelColumn) - x0)) {
                lab->SetWordWrapping(DWRITE_WORD_WRAPPING_NO_WRAP);
                d2d->DrawTextLayout(D2D1::Point2F(x0, l.y), lab.Get(), col(pal.label, a));
            }
            if (auto lay = wrapped(text, l.value, valueW)) d2d->DrawTextLayout(D2D1::Point2F(valueX, l.y), lay.Get(), col(pal.label, a));
        }
    };
    auto checkbox = [&](RectF& box, float y, const std::wstring& label, bool on) {
        const float s = P(14);
        box = RectF{valueX, y + (P(22) - s) / 2, s + P(6) + design().measure(text, label), s};
        const RectF b{valueX, box.y, s, s};
        // В неактивном окне отмеченный флажок — серый с галочкой цвета текста, как у Mac
        const Color off = env_.cfg->isDark() ? Color{1, 1, 1, 0.12f} : Color{0, 0, 0, 0.06f};
        d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(b), P(3.5f), P(3.5f)), col(on && active_ ? pal.accent : off, a));
        if (on)
            design().drawSymbol(d2d, "checkmark", D2D1::Point2F(b.cx(), b.cy()), P(9), col(active_ ? pal.accentText : pal.label, a),
                                DWRITE_FONT_WEIGHT_BOLD);
        design().drawText(d2d, text, label, D2D1::RectF(b.right() + P(6), y, right, y + P(22)), col(pal.label, a));
    };
    for (int i = 0; i < 4; ++i) {
        const Section& s = sections_[i];
        design().drawSymbol(d2d, s.open ? "chevron.down" : "chevron.right", D2D1::Point2F(x0 + P(4), s.y + s.h / 2), P(9),
                            col(pal.secondaryLabel, a), DWRITE_FONT_WEIGHT_BOLD);
        design().drawText(d2d, bold, s.title, D2D1::RectF(x0 + P(14), s.y, right, s.y + s.h), col(pal.label, a));
        if (s.open) {
            switch (i) {
            case 0:
                drawRows(general_);
                if (!data_.path.empty()) {
                    float y = checksY_;
                    if (!data_.folder) {
                        checkbox(readOnlyBox_, y, L"Защита", data_.readOnly);
                        y += P(22);
                    }
                    checkbox(hiddenBox_, y, L"Скрытый", data_.hidden);
                }
                break;
            case 1: drawRows(details_); break;
            case 2:
                if (preview_) {
                    const D2D1_SIZE_F bs = preview_->GetSize();
                    const float side = P(d.infoPreview), k = std::min(side / std::max(1.0f, bs.width), side / std::max(1.0f, bs.height));
                    const float w = bs.width * k, h = bs.height * k, cx = width_ / 2;
                    d2d->DrawBitmap(preview_.Get(), D2D1::RectF(cx - w / 2, previewY_ + (side - h) / 2, cx + w / 2, previewY_ + (side + h) / 2), a,
                                    D2D1_BITMAP_INTERPOLATION_MODE_LINEAR);
                }
                break;
            default: {
                float y = accessY_;
                const std::wstring summary = data_.access.empty() ? (data_.fileSystem ? L"Права доступа недоступны" : L"Не на диске")
                                                                    : (data_.accessSummary.empty() ? L"Особые права" : data_.accessSummary);
                design().drawText(d2d, text, summary, D2D1::RectF(x0, y, right, y + P(d.infoLine)), col(pal.label, a));
                y += P(d.infoLine) + P(4);
                if (data_.access.empty()) break;
                // Таблица «Имя | Права» — как у Finder
                const float rowH = P(d.infoTableRow), tableH = rowH * (float)(data_.access.size() + 1);
                const RectF t{x0, y, right - x0, tableH};
                d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(t), P(6), P(6)), col(env_.cfg->isDark() ? Color{1, 1, 1, 0.05f} : Color{0, 0, 0, 0.03f}, a));
                d2d->DrawRoundedRectangle(D2D1::RoundedRect(toD2D(t), P(6), P(6)), col(sep, a), std::max(1.0f, P(0.5f)));
                const float split = x0 + t.w * 0.5f;
                d2d->FillRectangle(D2D1::RectF(split, y + P(3), split + std::max(1.0f, P(0.5f)), y + tableH - P(3)), col(sep, a));
                design().drawText(d2d, smallFont, L"Имя", D2D1::RectF(x0 + P(8), y, split, y + rowH), col(pal.secondaryLabel, a));
                design().drawText(d2d, smallFont, L"Права", D2D1::RectF(split + P(8), y, right, y + rowH), col(pal.secondaryLabel, a));
                for (const Access& acc : data_.access) {
                    y += rowH;
                    d2d->FillRectangle(D2D1::RectF(x0, y, right, y + std::max(1.0f, P(0.5f))), col(sep, a));
                    design().drawSymbol(d2d, acc.group ? "person.2.fill" : "person.crop.circle", D2D1::Point2F(x0 + P(14), y + rowH / 2), P(10),
                                        col(pal.secondaryLabel, a));
                    design().drawTextRaw(d2d, smallFont, acc.name, D2D1::RectF(x0 + P(24), y, split - P(4), y + rowH), col(pal.label, a));
                    design().drawText(d2d, smallFont, acc.rights, D2D1::RectF(split + P(8), y, right - P(4), y + rowH), col(pal.label, a));
                }
                y += rowH + P(8);
                // «Изменить…» — вкладка «Безопасность» Windows; замок — как у Finder (менять права — там)
                Font btn = design().font(12, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
                const float bw = design().measure(btn, L"Изменить…") + P(20);
                editAccess_ = RectF{x0, y, bw, P(22)};
                d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(editAccess_), P(6), P(6)),
                                          col(pressed_ == 12 ? pal.accent : pal.toolbarButton, a));
                design().drawText(d2d, btn, L"Изменить…", toD2D(editAccess_), col(pressed_ == 12 ? pal.accentText : pal.label, a));
                design().drawSymbol(d2d, "lock.fill", D2D1::Point2F(right - P(8), y + P(11)), P(12), col(pal.secondaryLabel, a));
                break;
            }
            }
        }
        line(s.y + s.h + s.bodyH);
    }
    // «Свойства Windows…» — всё, чего нет у Finder (вкладки «Безопасность», «Предыдущие версии», «Настройка»…)
    Font btn = design().font(12, scale(), DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
    const float bw = design().measure(btn, L"Свойства Windows…") + P(24);
    windowsProps_ = RectF{(width_ - bw) / 2, buttonY_, bw, P(24)};
    d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(windowsProps_), P(12), P(12)), col(pressed_ == 13 ? pal.accent : pal.toolbarButton, a));
    design().drawText(d2d, btn, L"Свойства Windows…", toD2D(windowsProps_), col(pressed_ == 13 ? pal.accentText : pal.label, a));
}

// ───────────────────────────── мышь ─────────────────────────────

bool InfoWindow::bodyMouse(UINT msg, POINT p) {
    const float fx = (float)p.x, fy = (float)p.y;
    auto hit = [&]() -> int {
        for (int i = 0; i < 4; ++i)
            if (fy >= sections_[i].y && fy < sections_[i].y + sections_[i].h) return i;
        if (sections_[0].open && !data_.path.empty()) {
            if (!data_.folder && readOnlyBox_.contains(fx, fy)) return 10;
            if (hiddenBox_.contains(fx, fy)) return 11;
        }
        if (sections_[3].open && editAccess_.contains(fx, fy)) return 12;
        if (windowsProps_.contains(fx, fy)) return 13;
        return -1;
    };
    switch (msg) {
    case WM_LBUTTONDOWN: {
        pressed_ = hit();
        invalidate();
        return pressed_ >= 0;
    }
    case WM_LBUTTONUP: {
        const int was = pressed_;
        pressed_ = -1;
        invalidate();
        if (was < 0 || hit() != was) return was >= 0;
        if (was < 4) {
            sections_[was].open = !sections_[was].open;
            relayout();
        } else if (was == 10) {
            toggleAttribute(FILE_ATTRIBUTE_READONLY, !data_.readOnly);
        } else if (was == 11) {
            toggleAttribute(FILE_ATTRIBUTE_HIDDEN, !data_.hidden);
        } else {
            const std::wstring target = data_.path.empty() ? parsing_ : data_.path;
            const std::wstring page = was == 12 ? shellops::uiPageName(L"Security") : std::wstring();
            std::thread([target, page] {
                CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED);
                shellops::properties(target, nullptr, page.empty() ? nullptr : page.c_str());
                // Окно свойств Windows живёт в своём потоке оболочки — даём ему открыться, прежде чем уйти
                Sleep(500);
                CoUninitialize();
            }).detach();
        }
        return true;
    }
    default: return false;
    }
}

} // namespace tahoe
