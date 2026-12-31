// «Основные» и подстраницы, «Энергия/Аккумулятор», «Экран блокировки», «Универсальный доступ», «Уведомления»,
// «Фокусирование». Строки — по Mac пользователя [M] s1, s3, s5, s6; содержимое — настоящие настройки Windows
#include "core/DateText.h"
#include "core/Focus.h"
#include "core/LocaleNames.h"
#include "core/Log.h"
#include "core/Paths.h"
#include "core/Version.h"
#include "core/RuntimeMetrics.h"
#include "render/Draw2D.h"
#include "platform/AppIdentity.h"
#include "platform/Autostart.h"
#include "platform/Monitors.h"
#include "platform/SystemControls.h"
#include "settings/PrefsBuild.h"
#include "core/Lang.h"
#include "settings/WinSettings.h"

#include <map>
#include <powrprof.h>
#include <shlwapi.h>
#include <wuapi.h>

#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.System.UserProfile.h>

namespace tahoe::prefs {

using namespace b;

// ───────────────────────────── Центр обновления (в фоне) ─────────────────────────────

namespace {

struct UpdateState {
    std::mutex m;
    bool searching = false, done = false, failed = false;
    std::vector<std::wstring> titles;
    ULONGLONG at = 0;
};
// Не разрушается при выходе: фоновый поток может ещё работать, когда программа закрывается
UpdateState& g_updates = *new UpdateState;

void searchUpdates(HWND notify) {
    {
        std::lock_guard<std::mutex> l(g_updates.m);
        if (g_updates.searching) return;
        g_updates.searching = true;
    }
    std::thread([notify] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        std::vector<std::wstring> titles;
        bool ok = false;
        ComPtr<IUpdateSession> session;
        if (SUCCEEDED(CoCreateInstance(CLSID_UpdateSession, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&session)))) {
            ComPtr<IUpdateSearcher> searcher;
            if (SUCCEEDED(session->CreateUpdateSearcher(&searcher))) {
                ComPtr<ISearchResult> result;
                BSTR q = SysAllocString(L"IsInstalled=0 and IsHidden=0");
                if (SUCCEEDED(searcher->Search(q, &result)) && result) {
                    ok = true;
                    ComPtr<IUpdateCollection> list;
                    LONG n = 0;
                    if (SUCCEEDED(result->get_Updates(&list)) && list && SUCCEEDED(list->get_Count(&n)))
                        for (LONG i = 0; i < n; ++i) {
                            ComPtr<IUpdate> u;
                            BSTR t = nullptr;
                            if (SUCCEEDED(list->get_Item(i, &u)) && u && SUCCEEDED(u->get_Title(&t)) && t) {
                                titles.emplace_back(t);
                                SysFreeString(t);
                            }
                        }
                }
                SysFreeString(q);
            }
        }
        CoUninitialize();
        {
            std::lock_guard<std::mutex> l(g_updates.m);
            g_updates.searching = false;
            g_updates.done = true;
            g_updates.failed = !ok;
            g_updates.titles = std::move(titles);
            g_updates.at = GetTickCount64();
        }
        PostMessageW(notify, WM_APP_RADIO, 0, 0); // любое «состояние сменилось» — страница перестроится
    }).detach();
}

// ───────────────────────────── электропитание ─────────────────────────────

DWORD powerValue(const GUID& sub, const GUID& setting, bool dc) {
    GUID* scheme = nullptr;
    DWORD v = 0;
    if (PowerGetActiveScheme(nullptr, &scheme) == ERROR_SUCCESS && scheme) {
        if (dc) PowerReadDCValueIndex(nullptr, scheme, &sub, &setting, &v);
        else PowerReadACValueIndex(nullptr, scheme, &sub, &setting, &v);
        LocalFree(scheme);
    }
    return v;
}

void setPowerValue(const GUID& sub, const GUID& setting, DWORD v, bool dc) {
    GUID* scheme = nullptr;
    if (PowerGetActiveScheme(nullptr, &scheme) != ERROR_SUCCESS || !scheme) return;
    if (dc) PowerWriteDCValueIndex(nullptr, scheme, &sub, &setting, v);
    else PowerWriteACValueIndex(nullptr, scheme, &sub, &setting, v);
    PowerSetActiveScheme(nullptr, scheme); // применить сразу
    LocalFree(scheme);
}

// Пробуждение по таймерам (RTC wake) — подгруппа сна
const GUID kWakeTimers = {0xbd3b718a, 0x0680, 0x4d9d, {0x8a, 0xb2, 0xe1, 0xd2, 0xb4, 0xac, 0x80, 0x6d}};

std::vector<Option> timeoutOptions(bool withNever = true) {
    std::vector<Option> o;
    // [M] s8: «2 минуты», «15 минут» — словами, как у Mac
    for (int m : {1, 2, 3, 5, 10, 15, 20, 25, 30, 45}) o.push_back(opt(std::to_string(m * 60), forCount(m, L"минута", L"минуты", L"минут", L"minute", L"minutes")));
    for (int h : {1, 2, 3, 4, 5}) o.push_back(opt(std::to_string(h * 3600), forCount(h, L"час", L"часа", L"часов", L"hour", L"hours")));
    if (withNever) o.push_back(opt("0", L"Никогда", true));
    return o;
}

std::string nearestTimeout(DWORD v) {
    if (v == 0) return "0";
    static const int steps[] = {60, 120, 180, 300, 600, 900, 1200, 1500, 1800, 2700, 3600, 7200, 10800, 14400, 18000};
    int best = steps[0];
    for (int s : steps)
        if (std::abs((int)v - s) < std::abs((int)v - best)) best = s;
    return std::to_string(best);
}

// ───────────────────────────── объекты входа ─────────────────────────────

struct LoginItem {
    std::wstring name, command, source; // source: run-hkcu / run-hklm / folder
    std::wstring approvedKey;           // где Windows хранит «включено/выключено»
    std::wstring file;                  // ярлык в папке автозагрузки
    bool enabled = true;
    bool canToggle = true;
};

bool approved(HKEY root, const wchar_t* key, const std::wstring& name) {
    const std::vector<uint8_t> v = win::regBinary(root, key, name.c_str());
    // 02/06 — включено, 03/07 — выключено (так пишет «Диспетчер задач»)
    return v.empty() || (v[0] & 1) == 0;
}

std::vector<LoginItem> loginItems() {
    std::vector<LoginItem> out;
    const wchar_t* runKey = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
    const wchar_t* apprRun = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
    const wchar_t* apprFolder = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder";
    // Свои (HKCU), общие (HKLM) и общие 32-разрядные (HKLM WOW6432Node — одобрение в StartupApproved\Run32), как у
    // «Диспетчера задач». Общие переключаются с запросом прав администратора (UAC) на это действие
    struct Src {
        HKEY root;
        const wchar_t *run, *appr, *name;
    };
    const Src srcs[] = {{HKEY_CURRENT_USER, runKey, apprRun, L"run-hkcu"},
                        {HKEY_LOCAL_MACHINE, runKey, apprRun, L"run-hklm"},
                        {HKEY_LOCAL_MACHINE, L"Software\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Run",
                         L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run32", L"run-hklm32"}};
    for (const Src& src : srcs) {
        HKEY k = nullptr;
        if (RegOpenKeyExW(src.root, src.run, 0, KEY_READ, &k) != ERROR_SUCCESS) continue;
        wchar_t name[512];
        for (DWORD i = 0;; ++i) {
            DWORD len = (DWORD)std::size(name), type = 0;
            if (RegEnumValueW(k, i, name, &len, nullptr, &type, nullptr, nullptr) != ERROR_SUCCESS) break;
            LoginItem it;
            it.name = std::wstring(name, len);
            it.command = win::regString(src.root, src.run, it.name.c_str());
            it.source = src.name;
            it.enabled = approved(src.root, src.appr, it.name);
            out.push_back(it);
        }
        RegCloseKey(k);
    }
    wchar_t dir[MAX_PATH];
    if (SHGetFolderPathW(nullptr, CSIDL_STARTUP, nullptr, 0, dir) == S_OK) {
        WIN32_FIND_DATAW fd;
        HANDLE f = FindFirstFileW((std::wstring(dir) + L"\\*.*").c_str(), &fd);
        if (f != INVALID_HANDLE_VALUE) {
            do {
                if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) continue;
                std::wstring n = fd.cFileName;
                if (_wcsicmp(n.c_str(), L"desktop.ini") == 0) continue;
                LoginItem it;
                it.file = std::wstring(dir) + L"\\" + n;
                it.name = n.size() > 4 && _wcsicmp(n.substr(n.size() - 4).c_str(), L".lnk") == 0 ? n.substr(0, n.size() - 4) : n;
                it.command = it.file;
                it.source = L"folder";
                it.enabled = approved(HKEY_CURRENT_USER, apprFolder, n);
                out.push_back(it);
            } while (FindNextFileW(f, &fd));
            FindClose(f);
        }
    }
    std::sort(out.begin(), out.end(), [](const LoginItem& a, const LoginItem& b) { return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0; });
    return out;
}

// Имя значения реестра — шестнадцатеричной строкой (в командной строке для UAC пробелы и кавычки не мешают)
std::wstring hexName(const std::wstring& n) {
    std::wstring h;
    wchar_t b[8];
    for (wchar_t ch : n) {
        swprintf_s(b, L"%04x", (unsigned)ch);
        h += b;
    }
    return h;
}

bool setLoginEnabled(const LoginItem& it, bool on) {
    if (it.source == L"run-hklm" || it.source == L"run-hklm32")
        return win::runElevated(std::wstring(L"loginapprove ") + (it.source == L"run-hklm32" ? L"run32 " : L"run ") + hexName(it.name) +
                                (on ? L" on" : L" off"));
    const wchar_t* key = it.source == L"folder" ? L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\StartupFolder"
                                                : L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\StartupApproved\\Run";
    const std::wstring name = it.source == L"folder" ? it.file.substr(it.file.find_last_of(L'\\') + 1) : it.name;
    uint8_t v[12] = {};
    v[0] = on ? 2 : 3;
    if (!on) {
        FILETIME ft;
        GetSystemTimeAsFileTime(&ft);
        memcpy(v + 4, &ft, 8);
    }
    if (win::sandboxBlocks(L"реестр: StartupApproved " + name)) return false;
    HKEY k = nullptr;
    bool ok = false;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) == ERROR_SUCCESS) {
        ok = RegSetValueExW(k, name.c_str(), 0, REG_BINARY, v, sizeof(v)) == ERROR_SUCCESS;
        RegCloseKey(k);
    }
    return ok;
}

// Что за объект в папке автозагрузки — по цели ярлыка: «Программа», «Папка», «Документ»
std::wstring loginTarget(const std::wstring& file) {
    if (file.size() > 4 && _wcsicmp(file.c_str() + file.size() - 4, L".lnk") == 0) {
        ComPtr<IShellLinkW> link;
        ComPtr<IPersistFile> pf;
        wchar_t target[MAX_PATH * 2] = {};
        if (SUCCEEDED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) && SUCCEEDED(link.As(&pf)) &&
            SUCCEEDED(pf->Load(file.c_str(), STGM_READ)) && SUCCEEDED(link->GetPath(target, (int)std::size(target), nullptr, 0)) && target[0])
            return target;
    }
    return file;
}

std::wstring loginKind(const std::wstring& target) {
    const DWORD a = GetFileAttributesW(target.c_str());
    if (a != INVALID_FILE_ATTRIBUTES && (a & FILE_ATTRIBUTE_DIRECTORY)) return L"Папка";
    const std::wstring low = toLower(target);
    for (const wchar_t* ext : {L".exe", L".com", L".bat", L".cmd", L".ps1", L".msc"})
        if (low.size() > wcslen(ext) && low.compare(low.size() - wcslen(ext), wcslen(ext), ext) == 0) return L"Программа";
    return L"Документ";
}

// «+»: выбрать программу или документ — ярлык в папку автозагрузки (как «Открывать при входе» у Mac)
bool addLoginObject(HWND owner) {
    if (win::sandboxBlocks(L"диалог: добавить объект входа")) return false;
    ComPtr<IFileOpenDialog> dlg;
    if (FAILED(CoCreateInstance(CLSID_FileOpenDialog, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dlg)))) return false;
    const std::wstring programs = lang::tr(L"Программы"), all = lang::tr(L"Все файлы");
    COMDLG_FILTERSPEC spec[] = {{programs.c_str(), L"*.exe;*.lnk;*.bat;*.cmd"}, {all.c_str(), L"*.*"}};
    dlg->SetFileTypes(2, spec);
    dlg->SetTitle(lang::tr(L"Открывать при входе").c_str());
    dlg->SetOkButtonLabel(lang::tr(L"Добавить").c_str());
    ComPtr<IShellItem> item;
    LPWSTR path = nullptr;
    if (FAILED(dlg->Show(owner)) || FAILED(dlg->GetResult(&item)) || FAILED(item->GetDisplayName(SIGDN_FILESYSPATH, &path)) || !path) return false;
    std::wstring target = path;
    CoTaskMemFree(path);
    wchar_t dir[MAX_PATH];
    if (SHGetFolderPathW(nullptr, CSIDL_STARTUP, nullptr, 0, dir) != S_OK) return false;
    std::wstring stem = target.substr(target.find_last_of(L"\\/") + 1);
    if (const size_t dot = stem.find_last_of(L'.'); dot != std::wstring::npos && dot > 0) stem.resize(dot);
    std::wstring lnk = std::wstring(dir) + L"\\" + stem + L".lnk";
    for (int n = 2; GetFileAttributesW(lnk.c_str()) != INVALID_FILE_ATTRIBUTES && n < 100; ++n)
        lnk = std::wstring(dir) + L"\\" + stem + L" (" + std::to_wstring(n) + L").lnk";
    ComPtr<IShellLinkW> link;
    ComPtr<IPersistFile> pf;
    if (FAILED(CoCreateInstance(CLSID_ShellLink, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&link))) || FAILED(link.As(&pf))) return false;
    link->SetPath(target.c_str());
    link->SetWorkingDirectory(target.substr(0, target.find_last_of(L"\\/")).c_str());
    return SUCCEEDED(pf->Save(lnk.c_str(), TRUE));
}

// «−»: убрать выбранный объект — файл из папки автозагрузки в Корзину (можно вернуть)
bool removeLoginObject(const std::wstring& file) {
    if (file.empty() || win::sandboxBlocks(L"в Корзину: " + file)) return false;
    std::wstring from = file;
    from.push_back(L'\0'); // двойной ноль в конце списка
    SHFILEOPSTRUCTW op{};
    op.wFunc = FO_DELETE;
    op.pFrom = from.c_str();
    op.fFlags = FOF_ALLOWUNDO | FOF_NOCONFIRMATION | FOF_SILENT | FOF_NOERRORUI;
    return SHFileOperationW(&op) == 0 && !op.fAnyOperationsAborted;
}

std::wstring exeFromCommand(std::wstring cmd) {
    if (cmd.empty()) return cmd;
    if (cmd.front() == L'"') return cmd.substr(1, cmd.find(L'"', 1) - 1);
    const size_t sp = cmd.find(L".exe");
    return sp == std::wstring::npos ? cmd : cmd.substr(0, sp + 4);
}

// ───────────────────────────── хранилище ─────────────────────────────

// Категории хранилища [M] s8 (кадры 7650…7950): у Mac под рекомендациями — список «Документы, Книги, Корзина, Музыка…»
// с размерами, которые считаются в фоне («Вычисление…»). У Windows — папки пользователя, Корзина, установленные программы
// (их собственная оценка размера) и временные файлы; считаются в фоновом потоке по очереди, страница обновляется по мере
struct StorageScan {
    std::mutex m;
    bool running = false;
    ULONGLONG at = 0;                      // когда закончен последний подсчёт
    std::map<std::string, uint64_t> sizes; // посчитанные категории
};
StorageScan& g_storage = *new StorageScan; // не разрушается при выходе — поток подсчёта может ещё работать

// Размер папки со всеми вложенными (логический размер файлов; облачные «заглушки» без данных на диске не считаются)
uint64_t folderSize(const std::wstring& root) {
    uint64_t total = 0;
    std::vector<std::wstring> stack{root};
    while (!stack.empty()) {
        const std::wstring dir = std::move(stack.back());
        stack.pop_back();
        WIN32_FIND_DATAW fd;
        HANDLE f = FindFirstFileExW((dir + L"\\*").c_str(), FindExInfoBasic, &fd, FindExSearchNameMatch, nullptr, FIND_FIRST_EX_LARGE_FETCH);
        if (f == INVALID_HANDLE_VALUE) continue;
        do {
            if (fd.cFileName[0] == L'.' && (!fd.cFileName[1] || (fd.cFileName[1] == L'.' && !fd.cFileName[2]))) continue;
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_REPARSE_POINT) continue; // ссылки и точки подключения — не наши байты
            if (fd.dwFileAttributes & FILE_ATTRIBUTE_DIRECTORY) {
                stack.push_back(dir + L"\\" + fd.cFileName);
            } else if (!(fd.dwFileAttributes & (FILE_ATTRIBUTE_RECALL_ON_DATA_ACCESS | FILE_ATTRIBUTE_RECALL_ON_OPEN | FILE_ATTRIBUTE_OFFLINE))) {
                total += ((uint64_t)fd.nFileSizeHigh << 32) | fd.nFileSizeLow;
            }
        } while (FindNextFileW(f, &fd));
        FindClose(f);
    }
    return total;
}

std::wstring knownFolder(REFKNOWNFOLDERID id) {
    PWSTR p = nullptr;
    std::wstring s;
    if (SUCCEEDED(SHGetKnownFolderPath(id, KF_FLAG_DONT_VERIFY, nullptr, &p)) && p) s = p;
    CoTaskMemFree(p);
    return s;
}

// Установленные программы — сумма их оценок размера (EstimatedSize, КБ) в списке «Программы и компоненты»
uint64_t installedAppsSize() {
    uint64_t total = 0;
    const std::pair<HKEY, const wchar_t*> keys[] = {{HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall"},
                                                    {HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall"},
                                                    {HKEY_CURRENT_USER, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall"}};
    for (const auto& [root, path] : keys) {
        HKEY k = nullptr;
        if (RegOpenKeyExW(root, path, 0, KEY_READ, &k) != ERROR_SUCCESS) continue;
        wchar_t name[256];
        for (DWORD i = 0;; ++i) {
            DWORD len = (DWORD)std::size(name);
            if (RegEnumKeyExW(k, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
            total += (uint64_t)win::regDword(root, (std::wstring(path) + L"\\" + name).c_str(), L"EstimatedSize", 0) * 1024;
        }
        RegCloseKey(k);
    }
    return total;
}

void scanStorage(HWND notify) {
    {
        std::lock_guard<std::mutex> l(g_storage.m);
        if (g_storage.running || (g_storage.at && GetTickCount64() - g_storage.at < 5 * 60 * 1000)) return; // свежий — не пересчитываем
        g_storage.running = true;
        g_storage.sizes.clear();
    }
    std::thread([notify] {
        CoInitializeEx(nullptr, COINIT_MULTITHREADED);
        auto done = [notify](const char* id, uint64_t bytes) {
            {
                std::lock_guard<std::mutex> l(g_storage.m);
                g_storage.sizes[id] = bytes;
            }
            PostMessageW(notify, WM_APP_RADIO, 0, 0); // страница перестроится с новым размером
        };
        SHQUERYRBINFO rb{sizeof(rb)};
        done("trash", SUCCEEDED(SHQueryRecycleBinW(nullptr, &rb)) ? (uint64_t)rb.i64Size : 0);
        done("apps", installedAppsSize());
        wchar_t tmp[MAX_PATH] = {};
        GetTempPathW(MAX_PATH, tmp);
        done("temp", folderSize(std::wstring(tmp).substr(0, wcslen(tmp) - (tmp[0] && tmp[wcslen(tmp) - 1] == L'\\' ? 1 : 0))));
        const std::pair<const char*, const KNOWNFOLDERID*> folders[] = {{"desktop", &FOLDERID_Desktop}, {"docs", &FOLDERID_Documents},
                                                                        {"downloads", &FOLDERID_Downloads}, {"pictures", &FOLDERID_Pictures},
                                                                        {"music", &FOLDERID_Music}, {"videos", &FOLDERID_Videos}};
        for (const auto& [id, kf] : folders) done(id, folderSize(knownFolder(*kf)));
        CoUninitialize();
        {
            std::lock_guard<std::mutex> l(g_storage.m);
            g_storage.running = false;
            g_storage.at = GetTickCount64();
        }
        PostMessageW(notify, WM_APP_RADIO, 0, 0);
    }).detach();
}

// Языки пользователя по порядку (как «Язык» в «Параметрах Windows»): HKCU\Control Panel\International\User Profile
std::vector<std::wstring> userLanguages() {
    std::vector<std::wstring> out;
    HKEY k = nullptr;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\International\\User Profile", 0, KEY_READ, &k) == ERROR_SUCCESS) {
        DWORD type = 0, size = 0;
        if (RegQueryValueExW(k, L"Languages", nullptr, &type, nullptr, &size) == ERROR_SUCCESS && type == REG_MULTI_SZ && size) {
            std::wstring buf(size / sizeof(wchar_t) + 1, L'\0');
            if (RegQueryValueExW(k, L"Languages", nullptr, nullptr, reinterpret_cast<BYTE*>(buf.data()), &size) == ERROR_SUCCESS)
                for (const wchar_t* p = buf.c_str(); *p; p += wcslen(p) + 1) out.emplace_back(p);
        }
        RegCloseKey(k);
    }
    if (out.empty()) {
        ULONG n = 0, len = 0;
        GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &n, nullptr, &len);
        std::wstring buf(len, L'\0');
        if (len && GetUserPreferredUILanguages(MUI_LANGUAGE_NAME, &n, buf.data(), &len))
            for (const wchar_t* p = buf.c_str(); *p; p += wcslen(p) + 1) out.emplace_back(p);
    }
    return out;
}

// «−» в «Предпочитаемых языках»: список без языка — как «Удалить» в «Параметрах Windows» (WinRT GlobalizationPreferences)
bool removeUserLanguage(const std::wstring& tag) {
    if (win::sandboxBlocks(L"язык: убрать " + tag)) return false;
    std::vector<winrt::hstring> keep;
    for (const std::wstring& l : userLanguages())
        if (_wcsicmp(l.c_str(), tag.c_str()) != 0) keep.emplace_back(l);
    if (keep.empty()) return false;
    try {
        return winrt::Windows::System::UserProfile::GlobalizationPreferences::TrySetLanguages(winrt::single_threaded_vector(std::move(keep)));
    } catch (...) {
        return false;
    }
}

// Календари Windows (CAL_*) по-русски — у Windows названия на языке системы
const wchar_t* calendarName(CALID id) {
    switch (id) {
    case CAL_GREGORIAN: return L"Григорианский";
    case CAL_GREGORIAN_US: return L"Григорианский (английский, США)";
    case CAL_JAPAN: return L"Японский";
    case CAL_TAIWAN: return L"Тайваньский";
    case CAL_KOREA: return L"Корейский";
    case CAL_HIJRI: return L"Хиджры";
    case CAL_THAI: return L"Буддийский";
    case CAL_HEBREW: return L"Еврейский";
    case CAL_GREGORIAN_ME_FRENCH: return L"Григорианский (французский, Ближний Восток)";
    case CAL_GREGORIAN_ARABIC: return L"Григорианский (арабский)";
    case CAL_GREGORIAN_XLIT_ENGLISH: return L"Григорианский (английский транслит)";
    case CAL_GREGORIAN_XLIT_FRENCH: return L"Григорианский (французский транслит)";
    case CAL_UMALQURA: return L"Умм аль-Кура";
    default: return nullptr;
    }
}

struct Drive {
    std::wstring root, label;
    uint64_t total = 0, free = 0;
};

std::vector<Drive> drives() {
    std::vector<Drive> out;
    const DWORD mask = GetLogicalDrives();
    for (int i = 0; i < 26; ++i) {
        if (!(mask & (1u << i))) continue;
        std::wstring root = std::wstring(1, (wchar_t)(L'A' + i)) + L":\\";
        if (GetDriveTypeW(root.c_str()) != DRIVE_FIXED) continue;
        ULARGE_INTEGER freeU{}, total{}, freeAll{};
        if (!GetDiskFreeSpaceExW(root.c_str(), &freeU, &total, &freeAll)) continue;
        wchar_t label[MAX_PATH] = {};
        GetVolumeInformationW(root.c_str(), label, MAX_PATH, nullptr, nullptr, nullptr, nullptr, 0);
        Drive d;
        d.root = root;
        d.label = (label[0] ? std::wstring(label) : lang::tr(L"Локальный диск")) + L" (" + root.substr(0, 2) + L")";
        d.total = total.QuadPart;
        d.free = freeAll.QuadPart;
        out.push_back(d);
    }
    return out;
}

// ───────────────────────────── уведомления ─────────────────────────────

constexpr wchar_t kNotif[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Notifications\\Settings";
constexpr wchar_t kPush[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\PushNotifications";

// Программа, присылающая уведомления (подраздел Notifications\Settings): имя и значок — как их показывает Windows.
// Пустое имя — служебная запись без имени (NotifyIconGeneratedAumid_…, внутренние Windows.*, расширения браузера):
// в списке её нет, как и в «Параметрах» Windows
struct NotifApp {
    std::wstring name;
    Icon icon;
};

NotifApp notifApp(const std::wstring& id) {
    NotifApp a;
    // Программы из меню «Пуск» (ярлык с этим AppUserModelID) и Магазина
    a.name = displayNameForAumid(id);
    if (!a.name.empty()) {
        a.icon = appIcon(L"shell:AppsFolder\\" + id, a.name, {}, id);
        return a;
    }
    // Классические программы регистрируют имя и картинку для уведомлений сами
    const std::wstring reg = L"Software\\Classes\\AppUserModelId\\" + id;
    std::wstring name = win::regString(HKEY_CURRENT_USER, reg.c_str(), L"DisplayName");
    if (!name.empty() && name[0] == L'@') {
        wchar_t buf[256] = {};
        if (SUCCEEDED(SHLoadIndirectString(name.c_str(), buf, (UINT)std::size(buf), nullptr))) name = buf;
    }
    if (!name.empty()) {
        a.name = name;
        const std::wstring iconPath = win::regString(HKEY_CURRENT_USER, reg.c_str(), L"IconUri");
        a.icon = !iconPath.empty() && GetFileAttributesW(iconPath.c_str()) != INVALID_FILE_ATTRIBUTES ? appIcon(iconPath, name, {}, id)
                                                                                                   : icon("app.badge.fill", tint::gray, 0.6f);
        return a;
    }
    if (id == L"Windows.Defender.SecurityCenter") {
        a.name = L"Безопасность Windows";
        a.icon = icon("checkmark.shield.fill", tint::blue, 0.6f);
    }
    return a;
}

std::wstring appTitle(const std::wstring& id) {
    const NotifApp a = notifApp(id);
    return a.name.empty() ? id : a.name;
}

// Параметр страницы «notifications/app:…» — один или несколько id через «|» (одна программа под разными id:
// три версии Plarium Play — одна строка, переключатели меняют все)
std::vector<std::wstring> splitIds(const std::wstring& s) {
    std::vector<std::wstring> out;
    size_t a = 0;
    while (a <= s.size()) {
        const size_t b = s.find(L'|', a);
        out.push_back(s.substr(a, b == std::wstring::npos ? std::wstring::npos : b - a));
        if (b == std::wstring::npos) break;
        a = b + 1;
    }
    return out;
}

} // namespace

bool updatesAvailable() {
    std::lock_guard<std::mutex> l(g_updates.m);
    return g_updates.done && !g_updates.titles.empty();
}

Page runtimePage(const Ctx& c,const RuntimeMetrics& m) {
    using M=RuntimeMetrics;
    Page p;
    p.title=L"Состояние TahoeShell";
    auto number=[&](M::Field f)->std::wstring {
        return m[f]==M::missing ? L"—" : std::to_wstring(m[f]);
    };
    auto bytes=[&](M::Field f)->std::wstring {
        return m[f]==M::missing ? L"—" : win::formatBytes(uint64_t(m[f])*1024);
    };
    auto refresh=button("runtime.refresh",L"Основной процесс",L"Обновить",[c]{ c.win->refreshSoon(); });
    if (m[M::Version]==M::missing) {
        refresh.desc=L"Запустите TahoeShell v282 или новее и обновите показания.";
        p.groups.push_back(group({refresh}));
        return p;
    }
    refresh.title=lang::tr(L"Основной процесс")+L" · v"+number(M::Version);
    std::wstring cpu=L"—";
    if (m[M::CpuTenths]!=M::missing)
        cpu=std::to_wstring(m[M::CpuTenths]/10)+L"."+std::to_wstring(m[M::CpuTenths]%10)+L" %";
    p.groups.push_back(group({refresh,
        info("runtime.cpu",L"Процессор между замерами",cpu),
        info("runtime.ws",L"Рабочий набор",bytes(M::WorkingKiB)),
        info("runtime.priv",L"Выделено процессу",bytes(M::PrivateKiB)),
        info("runtime.handles",L"Дескрипторы",number(M::Handles)),
        info("runtime.ui",L"GDI / USER",number(M::Gdi)+L" / "+number(M::User)),
        info("runtime.nt",L"Приём уведомлений",m[M::Listener]==2 ? L"Работает" : m[M::Listener]==1 ? L"Нет данных" : L"Выключено")
    }));
    p.groups.push_back(group({
        info("runtime.local",L"Локальная память GPU",bytes(M::GpuLocalKiB)),
        info("runtime.nonlocal",L"Нелокальная память GPU",bytes(M::GpuSharedKiB)),
        info("runtime.captures",L"Захваты окон / в очереди",number(M::Captures)+L" / "+number(M::Waiting)),
        info("runtime.buffers",L"Буферы захвата, оценка",bytes(M::BufferKiB))
    },L"Графика"));
    p.groups.push_back(group({text("runtime.tip",
        L"Нажмите «Обновить» повторно, чтобы увидеть среднюю загрузку ЦП. Показатели памяти могут пересекаться. Складывать их не нужно.")}));
    return p;
}

void registerSystemPanes(Registry& r) {
    r.page("general/runtime",[](const Ctx& c) {
        return runtimePage(c,c.win && c.win->page()=="general/runtime" ? RuntimeMetrics::read(FindWindowW(L"TahoeShell.App",nullptr)) : RuntimeMetrics{});
    },"general/about");
    // ───────────── Основные ─────────────
    r.page("general", [](const Ctx& c) {
        Page p;
        p.title = L"Основные";
        p.helpUri = appleHelp(L"welcome");
        p.groups.push_back(group({header(L"Основные", apple("type:com.apple.settings.section.icon.general|type:com.apple.graphic-icon.gear", icon("tahoe.gear", tint::gray)),
                                         L"Настройте основные параметры компьютера, такие как обновление ПО, язык устройства и обмен с устройствами "
                                         L"поблизости.")}));
        p.groups.push_back(group({nav("about", L"Описание", icon(sys::powerState().hasBattery ? "laptopcomputer" : "desktopcomputer", tint::gray, 0.6f),
                                      "general/about"),
                                  nav("update", L"Обновление ПО",
                                      apple("SoftwareUpdateSettingsExtension.appex", icon("gearshape.arrow.triangle.2.circlepath", tint::gray, 0.62f)),
                                      "general/update"),
                                  nav("storage", L"Хранилище", apple("Storage.appex", icon("internaldrive.fill", tint::gray, 0.6f)), "general/storage")}));
        p.groups.push_back(group({nav("nearby", L"Обмен с устройствами поблизости",
                                      apple("AirDropHandoffExtension.appex",
                                            Icon::sym("dot.radiowaves.left.and.right", tint::white, Color{0.0f, 0.48f, 1.0f, 1}, 0.6f)),
                                      "general/nearby")}));
        p.groups.push_back(group({nav("autofill", L"Автозаполнение и пароли",
                                      apple("type:com.apple.graphic-icon.autofill", icon("rectangle.and.pencil.and.ellipsis", tint::gray, 0.6f)),
                                      "general/autofill"),
                                  nav("datetime", L"Дата и время", apple("DateAndTime Extension.appex", icon("calendar.badge.clock", tint::blue, 0.6f)),
                                      "general/datetime"),
                                  nav("startup", L"Загрузочный диск", apple("StartupDisk.appex", icon("internaldrive.fill", tint::gray, 0.6f)), "general/startup"),
                                  nav("sharing", L"Общий доступ", apple("Sharing.appex", icon("figure.walk.diamond.fill", tint::gray, 0.62f)), "general/sharing"),
                                  nav("login", L"Объекты входа", apple("LoginItems.appex", icon("list.bullet.rectangle", tint::gray, 0.6f)), "general/login"),
                                  nav("language", L"Язык и регион", apple("Localization.appex", icon("globe", tint::blue, 0.62f)), "general/language"),
                                  nav("apps", L"Приложения", apple("type:com.apple.graphic-icon.default-apps", icon("square.grid.2x2.fill", tint::gray, 0.56f)),
                                      "general/apps"),
                                  nav("backup", L"Резервное копирование", apple("TimeMachineSettings.appex", icon("clock.arrow.circlepath", tint::gray, 0.6f)),
                                      "general/backup")}));
        p.groups.push_back(group({action("mdm", L"Управление устройством", apple("ProfilesSettingsExt.appex", icon("gearshape.fill", tint::gray, 0.6f)),
                                         [c] { c.openWindows(L"ms-settings:workplace"); })}));
        p.groups.push_back(group({nav("reset", L"Перенос или сброс", apple("TransferResetExtension.appex", icon("arrow.counterclockwise", tint::gray, 0.6f)),
                                      "general/reset")}));
        (void)c;
        return p;
    });

    // Описание [M] s3: картинка, модель, имя, процессор, графика, память, серийный номер; ОС, дисплеи, хранилище
    r.page("general/about", [](const Ctx& c) {
        Page p;
        p.title = L"Описание";
        p.helpUri = L"ms-settings:about";
        // [M] s3: картинка устройства с его экраном (у нас — монитор с обоями рабочего стола) и модель 24 pt
        Row hdr;
        hdr.kind = Kind::Profile;
        hdr.wide = true;
        hdr.id = "about.header";
        hdr.title = win::productName();
        hdr.icon.image = win::currentWallpaper();
        {
            const COLORREF back = win::desktopColor();
            hdr.icon.tint = Color{GetRValue(back) / 255.0f, GetGValue(back) / 255.0f, GetBValue(back) / 255.0f, 1};
        }
        p.groups.push_back(group({hdr}));
        p.groups.back().plain = true;
        std::vector<Row> hw{info("about.name", L"Имя", win::computerName()), info("about.cpu", L"Процессор", win::cpuName()),
                            info("about.gpu", L"Графика", win::gpuName()), info("about.ram", L"Память", win::formatBytes(win::memoryBytes()))};
        if (hdr.title == L"Настольный компьютер" && !win::boardName().empty()) hw.push_back(info("about.board", L"Системная плата", win::boardName()));
        {
            // Серийный номер — если плата его знает (у самосборных часто «System Serial Number» / «To be filled by O.E.M.»)
            const std::wstring sn = win::biosSerial();
            const std::wstring low = toLower(sn);
            const bool junk = sn.empty() || low.find(L"serial number") != std::wstring::npos || low.find(L"to be filled") != std::wstring::npos ||
                              low.find(L"default string") != std::wstring::npos || low.find(L"o.e.m") != std::wstring::npos;
            if (!junk) hw.push_back(info("about.serial", L"Серийный номер", sn));
        }
        p.groups.push_back(group(hw));
        {
            // [M] s3 «macOS»: значок системы, «macOS Tahoe» и «Версия 26.7» справа
            std::wstring os = win::windowsVersion(), ver;
            if (const size_t paren = os.rfind(L" ("); paren != std::wstring::npos) {
                const size_t sp = os.rfind(L' ', paren - 1);
                if (sp != std::wstring::npos && sp > 0) {
                    ver = lang::trf(L"Версия {0}", {os.substr(sp + 1)});
                    os.resize(sp);
                }
            }
            Row osRow = info("about.os", os, ver);
            osRow.icon = Icon::plain("tahoe.windows", Color{0.0f, 0.47f, 0.84f, 1});
            // [M] s3: значок системы 28 с центром в 25.5 от края группы, подпись с 53; строка 52 [M] s8 кадр 6750 (группа
            // 529…580; прежде высота группы до строк сведений не доходила — строка была 38)
            osRow.iconSize = 28;
            osRow.iconX = 25.5f;
            osRow.textX = 53;
            Group og = group({osRow}, L"Windows");
            og.rowHeight = 52;
            p.groups.push_back(std::move(og));
        }
        {
            // TahoeShell — как «macOS Tahoe, версия» на Mac; здесь же — всё, что было в «О TahoeShell» прежнего окна настроек
            const std::wstring font = pickFontFamily(c.win->device()->dwrite.Get(), c.cfg->theme().typography.textFamilies);
            std::vector<Row> rows{info("about.tahoe", L"TahoeShell", L"v"+std::to_wstring(version::number())+L" · macOS Tahoe 26"),
                                  info("about.font", L"Шрифт интерфейса", font)};
            if (font.rfind(L"SF Pro", 0) != 0)
                rows.push_back(text("about.fontNote", L"Шрифт SF Pro не установлен — текст рисуется шрифтом Windows. Для точного вида macOS "
                                                      L"установите SF Pro с developer.apple.com/fonts."));
            rows.push_back(nav("about.runtime",L"Состояние TahoeShell",icon("waveform.path.ecg",tint::blue,.6f),"general/runtime"));
            rows.push_back(button("about.config", L"Файлы настроек", L"Открыть папку", [c] { c.open(c.cfg->dir()); }));
            rows.push_back(button("about.restart", L"Перезапустить Dock и строку меню", L"Перезапустить", [c] {
                if (!c.shell("{\"cmd\":\"restart\"}"))
                    c.alert(L"TahoeShell не запущен", L"Dock и строку меню можно запустить ярлыком TahoeShell.", {{L"OK", {}, true, true}});
            }));
            rows.push_back(button("about.quit", L"Выйти из TahoeShell и вернуть панель задач Windows", L"Выйти…", [c] {
                c.alert(L"Выйти из TahoeShell?", L"Dock и строка меню закроются, вернётся панель задач Windows.",
                        {{L"Отменить", {}, false, true},
                         {L"Выйти", [c] {
                              if (!c.shell("{\"cmd\":\"quit\"}"))
                                  c.alert(L"TahoeShell не запущен", L"Панель задач Windows уже на месте.", {{L"OK", {}, true, true}});
                          },
                          true, false}});
            }));
            p.groups.push_back(group(rows, L"TahoeShell"));
        }
        {
            std::vector<Row> rows;
            for (const MonitorInfo& m : enumerateMonitors()) {
                DISPLAY_DEVICEW dd{sizeof(dd)};
                std::wstring name = m.device;
                if (EnumDisplayDevicesW(m.device.c_str(), 0, &dd, 0)) name = dd.DeviceString;
                Row row = info("about.display", name,
                               std::to_wstring(m.rect.right - m.rect.left) + L" × " + std::to_wstring(m.rect.bottom - m.rect.top) + L", " +
                                   lang::trf(L"{0} Гц", {std::to_wstring(m.refreshHz)}));
                row.icon = Icon::plain("display", Color{0.35f, 0.36f, 0.4f, 1});
                rows.push_back(row);
            }
            rows.push_back(button("about.displays", L"", L"Настройки дисплеев…", [c] { c.navigate("displays"); }));
            Group dg = group(rows, L"Дисплеи");
            dg.rowHeight = 52; // [M] s8 кадр 6750: строка дисплея 52 (637…688), под ней кнопка
            p.groups.push_back(std::move(dg));
        }
        {
            std::vector<Row> rows;
            for (const auto& d : drives()) {
                Row row = info("about.disk", d.label, lang::trf(L"Свободно {0} из {1}", {win::formatBytes(d.free), win::formatBytes(d.total)}));
                row.icon = Icon::plain("internaldrive.fill", Color{0.45f, 0.46f, 0.5f, 1});
                rows.push_back(row);
            }
            rows.push_back(button("about.storage", L"", L"Настройки хранилища…", [c] { c.navigate("general/storage"); }));
            p.groups.push_back(group(rows, L"Хранилище"));
        }
        p.buttons.push_back(footer(L"Отчет о системе…", [c] { c.open(L"msinfo32.exe"); }));
        return p;
    }, "general");

    // Обновление ПО [M] s3 — Центр обновления Windows
    r.page("general/update", [](const Ctx& c) {
        Page p;
        p.title = L"Обновление ПО";
        p.helpUri = L"ms-settings:windowsupdate";
        bool searching, done, failed;
        std::vector<std::wstring> titles;
        {
            std::lock_guard<std::mutex> l(g_updates.m);
            searching = g_updates.searching;
            done = g_updates.done;
            failed = g_updates.failed;
            titles = g_updates.titles;
        }
        if (!searching && !done) {
            searchUpdates(FindWindowW(L"TahoeShell.SettingsApp", nullptr));
            searching = true;
        }
        // Не из macOS: обновление самого TahoeShell с GitHub (docs/architecture.md → «GitHub и обновления») — есть, если
        // программа поставлена из выпуска (рядом с exe — update.ps1 и update.json). Обновлятор закрывает TahoeShell
        // (и это окно), заменяет программу и запускает её снова
        {
            wchar_t exe[MAX_PATH * 2] = {};
            GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
            std::wstring dir = exe;
            dir = dir.substr(0, dir.find_last_of(L'\\'));
            const std::wstring script = dir + L"\\update.ps1";
            if (GetFileAttributesW(script.c_str()) != INVALID_FILE_ATTRIBUTES) {
                // Версия — та, что вшита в саму программу (core/Version), а не update.json рядом: файл мог обновиться
                // без программы (или наоборот), и тогда «последняя версия» была неправдой
                const int own = version::number();
                bool ok = false;
                const Json v = Json::parse(readFileUtf8(dir + L"\\update.json", &ok));
                const int files = ok && v["version"].isNumber() ? (int)v["version"].num() : 0;
                const std::wstring ver = own > 0 ? std::to_wstring(own) : std::wstring(L"?");
                std::wstring note = lang::tr(L"Обновления доступны без входа в GitHub. Настройки, шрифты и значки сохранятся.");
                if (own > 0 && files > 0 && files != own)
                    note = lang::trf(L"Программа — версии {0}, а файлы обновления рядом с ней — версии {1}. Обновите, чтобы они совпали.",
                                     {std::to_wstring(own), std::to_wstring(files)});
                p.groups.push_back(group({button("update.tahoe", lang::trf(L"TahoeShell — версия {0}", {ver}), L"Обновить…",
                                                 [script,dir,c] {
                                                     if (win::sandboxBlocks(L"Обновление TahoeShell")) return;
                                                     const std::wstring args = L"-NoProfile -ExecutionPolicy Bypass -File \"" + script +
                                                         L"\" -Online -Target \"" + dir + L"\"";
                                                     wchar_t system[MAX_PATH]{};
                                                     const auto n = GetSystemDirectoryW(system, MAX_PATH);
                                                     if (!n || n >= MAX_PATH || reinterpret_cast<INT_PTR>(ShellExecuteW(nullptr, L"open",
                                                         (std::wstring(system) + L"\\WindowsPowerShell\\v1.0\\powershell.exe").c_str(),
                                                         args.c_str(), dir.c_str(), SW_SHOWNORMAL)) <= 32) {
                                                         c.alert(L"Не удалось открыть обновление", L"Запустите «Обновить TahoeShell.cmd» в папке программы.", {{L"OK", {}, true, true}});
                                                         return;
                                                     }
                                                     // Окно настроек — тот же exe: закрыться, чтобы обновлятор мог его заменить
                                                     PostMessageW(FindWindowW(L"TahoeShell.SettingsApp", nullptr), WM_CLOSE, 0, 0);
                                                 },
                                                 note)},
                                         L"TahoeShell"));
            }
        }
        if (searching) {
            Row r0 = info("update.status", L"Проверка наличия обновлений…", L"");
            r0.spinner = true;
            p.groups.push_back(group({r0}));
        } else if (failed) {
            p.groups.push_back(group({button("update.retry", L"Не удалось проверить наличие обновлений", L"Повторить", [c] {
                {
                    std::lock_guard<std::mutex> l(g_updates.m);
                    g_updates.done = false;
                }
                c.refresh();
            })}));
        } else if (titles.empty()) {
            p.groups.push_back(group({button("update.none", L"Компьютер обновлен", L"Проверить снова", [c] {
                {
                    std::lock_guard<std::mutex> l(g_updates.m);
                    g_updates.done = false;
                }
                c.refresh();
            })}));
        } else {
            std::vector<Row> rows;
            for (const std::wstring& t : titles) {
                Row row = info("update.item", t, L"");
                row.icon = apple("type:com.apple.graphic-icon.software-update|SoftwareUpdateSettingsExtension.appex",
                                 icon("arrow.down.circle.fill", tint::blue, 0.6f));
                rows.push_back(row);
            }
            // Установка — силами Windows (у неё права и перезагрузка); Центр обновления откроется на кнопке «Установить»
            rows.push_back(button("update.install", L"Доступны обновления", L"Обновить сейчас…",
                                  [c] { c.openWindows(L"ms-settings:windowsupdate-action"); }));
            p.groups.push_back(group(rows, L"Доступные обновления"));
        }
        p.groups.push_back(group({info("update.installed", L"Установлено", win::windowsVersion())}));
        Row aut = info("update.auto", L"Автообновление", L"Вкл.");
        aut.info = true;
        aut.infoAction = [c] {
            c.alert(L"Автообновление", L"Windows сама загружает и устанавливает обновления. Приостановить их на несколько недель можно в «Параметрах Windows».",
                    {{L"Открыть в Параметрах Windows…", [c] { c.openWindows(L"ms-settings:windowsupdate-options"); }}, {L"OK", {}, true, true}});
        };
        const bool insider = win::regExists(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\WindowsSelfHost\\Applicability") &&
                             win::regDword(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\WindowsSelfHost\\Applicability", L"EnablePreviewBuilds", 0) != 0;
        Row beta = info("update.beta", L"Бета-обновления", insider ? L"Вкл." : L"Выкл.");
        beta.info = true;
        beta.infoAction = [c] {
            c.alert(L"Бета-обновления", L"Предварительные сборки Windows — программа предварительной оценки Windows.",
                    {{L"Открыть в Параметрах Windows…", [c] { c.openWindows(L"ms-settings:windowsinsider"); }}, {L"OK", {}, true, true}});
        };
        p.groups.push_back(group({aut, beta}));
        p.groups.push_back(group({text("update.legal", L"Обновления загружает и устанавливает Центр обновления Windows.", L"Подробнее…",
                                       [c] { c.openWindows(L"ms-settings:windowsupdate"); })}));
        return p;
    }, "general");

    // Хранилище [M] s3: диск с полосой, «Рекомендации»
    r.page("general/storage", [](const Ctx& c) {
        Page p;
        p.title = L"Хранилище";
        p.helpUri = L"ms-settings:storagesense";
        // Категории (считаются в фоне — scanStorage): что уже посчитано и закончен ли подсчёт
        scanStorage(FindWindowW(L"TahoeShell.SettingsApp", nullptr));
        std::map<std::string, uint64_t> sizes;
        bool scanning = false;
        {
            std::lock_guard<std::mutex> l(g_storage.m);
            sizes = g_storage.sizes;
            scanning = g_storage.running;
        }
        struct Cat {
            const char* id;
            const wchar_t* title;
            Color tint;
            Icon ic;
            std::function<void()> open;
        };
        auto folder = [c](REFKNOWNFOLDERID kf) { return [c, path = knownFolder(kf)] { c.open(path); }; };
        const Cat cats[] = {
            {"videos", L"Видео", tint::purple, apple("app:TV", icon("film.fill", tint::purple, 0.6f)), folder(FOLDERID_Videos)},
            {"temp", L"Временные файлы", tint::gray, apple("type:com.apple.storage.settings.ellipsis", icon("clock.fill", tint::gray, 0.6f)),
         [c] { c.openWindows(L"ms-settings:storagepolicies"); }},
            {"docs", L"Документы", tint::teal, apple("type:com.apple.storage.settings.doc.fill", icon("doc.fill", tint::gray, 0.6f)), folder(FOLDERID_Documents)},
            {"downloads", L"Загрузки", tint::cyan, icon("arrow.down.circle.fill", tint::blue, 0.6f), folder(FOLDERID_Downloads)},
            {"pictures", L"Изображения", tint::orange, apple("app:Photos", icon("photo.fill", tint::orange, 0.6f)), folder(FOLDERID_Pictures)},
            {"trash", L"Корзина", tint::gray, apple("type:com.apple.storage.settings.trash.fill", icon("trash.fill", tint::gray, 0.6f)),
         [c] { c.open(L"shell:RecycleBinFolder"); }},
            {"music", L"Музыка", tint::red, apple("app:Music", icon("music.note", tint::red, 0.6f)), folder(FOLDERID_Music)},
            {"apps", L"Приложения", tint::blue, apple("type:com.apple.storage.settings.appstore", icon("square.grid.2x2.fill", tint::blue, 0.6f)),
         [c] { c.openWindows(L"ms-settings:appsfeatures"); }},
            {"desktop", L"Рабочий стол", tint::yellow, icon("menubar.dock.rectangle", tint::gray, 0.6f), folder(FOLDERID_Desktop)},
        };
        const std::wstring profile = knownFolder(FOLDERID_Profile);
        uint64_t known = 0;
        for (const auto& [k, v] : sizes) known += v;
        for (const Drive& d : drives()) {
            Row row;
            row.kind = Kind::Progress;
            row.id = "storage." + narrow(d.root.substr(0, 1));
            row.title = d.label;
            row.value = lang::trf(L"Используется: {0} из {1}", {win::formatBytes(d.total - d.free), win::formatBytes(d.total)});
            const double used = d.total ? double(d.total - d.free) / double(d.total) : 0;
            const Color usedC = c.win->C().progressUsed;
            row.segments = {{used, usedC}};
            row.title2 = win::formatBytes(d.free); // подпись свободного места внутри полосы
            row.options = {colorOpt("used", L"Занято", usedC), colorOpt("free", L"Свободно", Color{0.82f, 0.82f, 0.83f, 1})};
            // [M] s8 кадр 7800: на диске с папкой пользователя полоса — по категориям их цветом, в легенде — крупные и, пока
            // считается, «Вычисление…»; остаток занятого — «Системные данные»
            if (d.total && !profile.empty() && towupper(profile[0]) == towupper(d.root[0]) && !sizes.empty()) {
                std::vector<std::pair<uint64_t, const Cat*>> big;
                for (const Cat& k : cats)
                    if (auto it = sizes.find(k.id); it != sizes.end() && it->second > d.total / 200) big.push_back({it->second, &k});
                std::sort(big.begin(), big.end(), [](const auto& a, const auto& b) { return a.first > b.first; });
                row.segments.clear();
                row.options.clear();
                for (const auto& [bytes, k] : big) {
                    row.segments.push_back({double(bytes) / double(d.total), k->tint});
                    if (row.options.size() < 4) row.options.push_back(colorOpt(k->id, k->title, k->tint));
                }
                const uint64_t usedBytes = d.total - d.free;
                if (!scanning && usedBytes > known) row.segments.push_back({double(usedBytes - known) / double(d.total), usedC});
                row.options.push_back(scanning ? colorOpt("busy", L"Вычисление\u2026", usedC) : colorOpt("system", L"Системные данные", usedC));
            }
            p.groups.push_back(group({row}));
        }
        const wchar_t* ss = L"Software\\Microsoft\\Windows\\CurrentVersion\\StorageSense\\Parameters\\StoragePolicy";
        Row sense = toggle("storage.sense", L"Контроль памяти", [ss] { return win::regDword(HKEY_CURRENT_USER, ss, L"01", 0) != 0; },
                           [ss](bool on) { win::setRegDword(HKEY_CURRENT_USER, ss, L"01", on ? 1 : 0); },
                           L"Windows автоматически освобождает место: удаляет временные файлы и старое содержимое Корзины.");
        sense.icon = apple("type:com.apple.storage.settings.internaldrive.fill|Storage.appex", icon("internaldrive.fill", tint::gray, 0.6f));
        Row trash = popup("storage.trash", L"Автоматическая очистка Корзины",
                          {opt("0", L"Никогда"), opt("1", L"Через 1 день"), opt("14", L"Через 14 дней"), opt("30", L"Через 30 дней"),
                           opt("60", L"Через 60 дней")},
                          [ss] { return std::to_string(win::regDword(HKEY_CURRENT_USER, ss, L"256", 30)); },
                          [ss](const std::string& v) { win::setRegDword(HKEY_CURRENT_USER, ss, L"256", (DWORD)std::stoul(v)); },
                          L"Для экономии места на диске автоматически удаляйте объекты, находящиеся в Корзине дольше этого срока.");
        trash.icon = apple("type:com.apple.storage.settings.trash.fill", icon("trash.fill", tint::gray, 0.6f));
        p.groups.push_back(group({sense, trash}, L"Рекомендации"));
        // Категории — по алфавиту, как у Mac; пока считается — индикатор и «Вычисление…», потом размер и «ⓘ» (открыть)
        {
            std::vector<Row> rows;
            for (const Cat& k : cats) {
                const auto it = sizes.find(k.id);
                Row r = info(std::string("storage.cat.") + k.id, k.title, it == sizes.end() ? L"Вычисление\u2026" : win::formatBytes(it->second));
                r.icon = k.ic;
                r.spinner = it == sizes.end();
                r.info = it != sizes.end();
                r.infoAction = k.open;
                r.keywords = {"размер", "место", "категории"};
                rows.push_back(r);
            }
            p.groups.push_back(group(rows));
            // Остаток занятого на диске с папкой пользователя — система, программы вне списка, файлы подкачки
            uint64_t sysUsed = 0;
            for (const Drive& d : drives())
                if (!profile.empty() && towupper(profile[0]) == towupper(d.root[0])) sysUsed = d.total - d.free;
            Row sys = info("storage.cat.system", L"Системные данные", scanning ? L"Вычисление\u2026" : win::formatBytes(sysUsed > known ? sysUsed - known : 0));
            sys.icon = apple("type:com.apple.storage.settings.ellipsis", icon("ellipsis", tint::gray, 0.6f));
            sys.spinner = scanning;
            p.groups.push_back(group({sys}));
        }
        p.buttons.push_back(footer(L"Очистка диска…", [c] { c.open(L"cleanmgr.exe"); }));
        return p;
    }, "general");

    // Обмен с устройствами поблизости — вместо AirDrop [M] s3
    r.page("general/nearby", [](const Ctx& c) {
        Page p;
        p.title = L"Обмен с устройствами поблизости";
        p.helpUri = L"ms-settings:crossdevice";
        const wchar_t* cdp = L"Software\\Microsoft\\Windows\\CurrentVersion\\CDP";
        Row hdr;
        hdr.kind = Kind::HeaderRow;
        hdr.id = "nearby.header";
        hdr.title = L"Обмен с устройствами поблизости";
        hdr.icon = apple("AirDropHandoffExtension.appex", Icon::sym("dot.radiowaves.left.and.right", tint::white, Color{0.0f, 0.48f, 1.0f, 1}, 0.6f));
        hdr.desc = L"Отправляйте файлы и ссылки на компьютеры Windows рядом по Bluetooth и Wi-Fi.";
        p.groups.push_back(group({hdr}));
        p.groups.push_back(group({popup("nearby.who", L"Разрешить обмен с",
                                        {opt("0", L"Никем"), opt("1", L"Только моими устройствами"), opt("2", L"Всеми поблизости")},
                                        [cdp] { return std::to_string(std::min<DWORD>(2, win::regDword(HKEY_CURRENT_USER, cdp, L"NearShareChannelUserAuthzPolicy", 0))); },
                                        [cdp](const std::string& v) {
                                            const DWORD d = (DWORD)std::stoul(v);
                                            win::setRegDword(HKEY_CURRENT_USER, cdp, L"NearShareChannelUserAuthzPolicy", d);
                                            win::setRegDword(HKEY_CURRENT_USER, cdp, L"CdpSessionUserAuthzPolicy", d ? 1 : 0);
                                        })}));
        p.groups.push_back(group({action("nearby.phone", L"Связь с телефоном", apple("app:iPhone Mirroring", icon("iphone", tint::blue, 0.6f)),
                                         [c] { c.open(L"ms-phone:"); })}));
        return p;
    }, "general");

    // Дата и время
    r.page("general/datetime", [](const Ctx& c) {
        Page p;
        p.title = L"Дата и время";
        p.helpUri = L"ms-settings:dateandtime";
        // [M] s8: «Устанавливать дату и время автоматически» + «Источник — … Установить…»; «Дата и время», «24-часовой формат»;
        // «Автоматически устанавливать часовой пояс…», «Часовой пояс». Служба времени Windows — с правами администратора (UAC)
        const wchar_t* w32 = L"SYSTEM\\CurrentControlSet\\Services\\W32Time\\Parameters";
        Row autoTime = toggle("time.auto", L"Устанавливать дату и время автоматически",
                              [w32] { return win::regString(HKEY_LOCAL_MACHINE, w32, L"Type", L"NTP") != L"NoSync"; },
                              [c](bool on) {
                                  if (!win::runElevated(std::wstring(L"autotime ") + (on ? L"on" : L"off")))
                                      c.alert(L"Настройка не изменена", L"Для этого нужны права администратора.", {{L"OK", {}, true, true}});
                                  c.refresh();
                              });
        std::wstring server = win::regString(HKEY_LOCAL_MACHINE, w32, L"NtpServer", L"time.windows.com");
        if (const size_t comma = server.find(L','); comma != std::wstring::npos) server.resize(comma);
        if (const size_t sp = server.find(L' '); sp != std::wstring::npos) server.resize(sp);
        Row source = button("time.source", L"Источник", L"Синхронизировать", [c] {
            if (!win::runElevated(L"timesync"))
                c.alert(L"Время не синхронизировано", L"Синхронизация требует прав администратора.", {{L"OK", {}, true, true}});
        });
        source.note = server;
        p.groups.push_back(group({autoTime, source}));
        SYSTEMTIME st;
        GetLocalTime(&st);
        wchar_t d[64] = {}, t[32] = {};
        // [M] s8: «22 окт. 2026 г., 23:12:38» — дата на языке интерфейса (theme.menuBar.dateLocale), время — как в Windows;
        // по-английски — как у Mac: «Oct 22, 2026 at 11:12:38 PM»
        const std::wstring& loc = c.theme().menuBar.dateLocale;
        const bool en = loc == L"auto" ? lang::en() : loc.rfind(L"en", 0) == 0;
        if (loc.empty()) GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &st, nullptr, d, 64, nullptr);
        else wcsncpy_s(d, formatDate(st, en ? L"MMM d, yyyy" : L"d MMM yyyy 'г.'", loc).c_str(), _TRUNCATE);
        GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &st, nullptr, t, 32);
        Row now = info("time.now", L"Дата и время", std::wstring(d) + (en && !loc.empty() ? L" at " : L", ") + t);
        // Часовой пояс: менять может любой пользователь (право «Изменение часового пояса»)
        std::vector<Option> zones;
        DYNAMIC_TIME_ZONE_INFORMATION z{};
        for (DWORD i = 0; EnumDynamicTimeZoneInformation(i, &z) == ERROR_SUCCESS; ++i) {
            Option o = opt(narrow(z.TimeZoneKeyName), z.TimeZoneKeyName);
            HKEY k = nullptr;
            const std::wstring key = std::wstring(L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Time Zones\\") + z.TimeZoneKeyName;
            o.title = win::regString(HKEY_LOCAL_MACHINE, key.c_str(), L"Display", z.TimeZoneKeyName);
            (void)k;
            zones.push_back(o);
        }
        DYNAMIC_TIME_ZONE_INFORMATION cur{};
        GetDynamicTimeZoneInformation(&cur);
        const std::string curKey = narrow(cur.TimeZoneKeyName);
        Row tz = popup("time.zone", L"Часовой пояс", zones, [curKey] { return curKey; }, [c](const std::string& key) {
            DYNAMIC_TIME_ZONE_INFORMATION z2{};
            for (DWORD i = 0; EnumDynamicTimeZoneInformation(i, &z2) == ERROR_SUCCESS; ++i)
                if (narrow(z2.TimeZoneKeyName) == key) {
                    HANDLE tok = nullptr;
                    if (OpenProcessToken(GetCurrentProcess(), TOKEN_ADJUST_PRIVILEGES | TOKEN_QUERY, &tok)) {
                        TOKEN_PRIVILEGES tp{1};
                        LookupPrivilegeValueW(nullptr, SE_TIME_ZONE_NAME, &tp.Privileges[0].Luid);
                        tp.Privileges[0].Attributes = SE_PRIVILEGE_ENABLED;
                        AdjustTokenPrivileges(tok, FALSE, &tp, 0, nullptr, nullptr);
                        CloseHandle(tok);
                    }
                    if (!SetDynamicTimeZoneInformation(&z2))
                        c.alert(L"Не удалось сменить часовой пояс", L"Windows не разрешила это действие.", {{L"OK", {}, true, true}});
                    win::broadcastSetting(L"intl");
                    break;
                }
        });
        tz.keywords = {"часовой пояс", "timezone"};
        Row autoTz = toggle("time.autotz", L"Автоматически устанавливать часовой пояс в зависимости от текущей геопозиции",
                            [] { return win::regDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\tzautoupdate", L"Start", 4) != 4; },
                            [c](bool on) {
                                if (!win::runElevated(std::wstring(L"autotz ") + (on ? L"on" : L"off")))
                                    c.alert(L"Настройка не изменена", L"Для этого нужны права администратора.", {{L"OK", {}, true, true}});
                                c.refresh();
                            });
        tz.enabled = win::regDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Services\\tzautoupdate", L"Start", 4) == 4;
        p.groups.push_back(group({now, toggle("time.24", L"24-часовой формат",
                                         [] {
                                             return win::intlValue(LOCALE_SSHORTTIME, L"sShortTime").find(L'H') != std::wstring::npos;
                                         },
                                         [](bool on) {
                                             SetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_SSHORTTIME, on ? L"HH:mm" : L"h:mm tt");
                                             SetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_STIMEFORMAT, on ? L"HH:mm:ss" : L"h:mm:ss tt");
                                             win::broadcastSetting(L"intl");
                                         })}));
        p.groups.push_back(group({autoTz, tz}));
        return p;
    }, "general");

    // Общий доступ
    r.page("general/sharing", [](const Ctx& c) {
        Page p;
        p.title = L"Общий доступ";
        p.helpUri = L"ms-settings:remotedesktop";
        p.groups.push_back(group({info("share.name", L"Имя компьютера", win::computerName())}));
        const bool rdp = win::regDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\Terminal Server", L"fDenyTSConnections", 1) == 0;
        Row remote = toggle("share.rdp", L"Удаленный рабочий стол", [rdp] { return rdp; }, [c](bool on) {
            // Как замок на Mac: права администратора — только для этого действия
            if (!win::runElevated(on ? L"rdp on" : L"rdp off"))
                c.alert(L"Не удалось изменить", L"Для этого нужны права администратора.", {{L"OK", {}, true, true}});
            c.refresh();
        }, L"Подключайтесь к этому компьютеру с другого устройства по протоколу RDP.");
        remote.icon = apple("type:com.apple.graphic-icon.screen-sharing", icon("display", tint::gray, 0.6f));
        p.groups.push_back(group({remote}));
        p.groups.push_back(group({action("share.files", L"Общий доступ к файлам и принтерам",
                                         apple("type:com.apple.graphic-icon.file-sharing", icon("folder.fill", tint::blue, 0.6f)),
                                         [c] { c.openWindows(L"ms-settings:network-advancedsharing"); }),
                                  action("share.hotspot", L"Мобильный хот-спот",
                                         apple("type:com.apple.graphic-icon.personal-hotspot", icon("personalhotspot", tint::green, 0.6f)),
                                         [c] { c.openWindows(L"ms-settings:network-mobilehotspot"); })}));
        return p;
    }, "general");

    // Объекты входа [M] s8 (кадры 10140…10320, «Объекты входа и расширения»): «Открывать при входе» — таблица «Объект | Тип» с
    // «+ −» (у Windows — папка автозагрузки); «Фоновая активность приложений» — программы автозагрузки из реестра,
    // переключатели с подписью и лупой «Показать в Проводнике»; сам TahoeShell — первым. «Расширений» у Windows нет
    r.page("general/login", [](const Ctx& c) {
        static std::string selected; // выбранная строка таблицы — только в окне
        Page p;
        p.title = L"Объекты входа";
        p.helpUri = L"ms-settings:startupapps";
        const std::vector<LoginItem> items = loginItems();
        std::vector<Option> objs;
        bool selectedFound = false;
        for (const LoginItem& it : items) {
            if (it.source != L"folder") continue;
            Option o = opt(narrow(it.file), it.name);
            o.detail = loginKind(loginTarget(it.file));
            o.enabled = it.enabled; // выключенный в «Диспетчере задач» — бледным
            selectedFound |= o.key == selected;
            objs.push_back(o);
        }
        if (!selectedFound) selected.clear();
        Row table;
        table.kind = Kind::List;
        table.id = "login.open";
        table.wide = true;
        table.title = L"Объект";
        table.title2 = L"Тип";
        table.split = 0.522f; // [M] «Тип» — в 285 из 545
        table.options = objs;
        table.choice = [] { return selected; };
        table.choose = [c](const std::string& k) {
            selected = k;
            c.refresh();
        };
        table.add = [c] {
            if (addLoginObject(c.win->hwnd())) c.refresh();
        };
        table.remove = [c] {
            if (removeLoginObject(widen(selected))) selected.clear();
            c.refresh();
        };
        table.keywords = {"автозапуск", "при входе", "автозагрузка", "папка автозагрузки"};
        p.groups.push_back(group({table}, L"Открывать при входе", L"Эти объекты будут открываться автоматически при входе."));

        std::vector<Row> rows;
        Row ts = toggle("login.tahoe", L"TahoeShell", [] { return autostartEnabled(); }, [c](bool on) {
            wchar_t exe[MAX_PATH * 2];
            GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
            std::wstring cmd = L"\"" + std::wstring(exe) + L"\" --config \"" + c.app->configDir_ + L"\"";
            if (!c.app->shaderDir_.empty()) cmd += L" --shaders \"" + c.app->shaderDir_ + L"\"";
            setAutostart(on, cmd);
        });
        ts.subtitle = L"Dock, строка меню и Пункт управления";
        ts.icon = icon("menubar.dock.rectangle", tint::black, 0.58f); // значок Dock — у TahoeShell нет своего значка программы
        ts.textX = 52; // [M] s8 кадр 10140: значок 26 с центром в 25.5, подпись с 52, строка 52
        ts.keywords = {"автозапуск", "при входе", "автозагрузка"};
        rows.push_back(ts);
        std::vector<Row> apps;
        for (const LoginItem& it : items) {
            if (it.source == L"folder" || it.command.find(L"TahoeShell") != std::wstring::npos) continue;
            // Имя — как у программы (описание файла: «Microsoft Edge», а не «MicrosoftEdgeAutoLaunch_C436…»); если описания
            // нет — имя записи автозагрузки. Подпись — издатель (у Mac — разработчик), у общих — «для всех пользователей»
            const std::wstring exe = exeFromCommand(it.command);
            std::wstring title = it.name, publisher;
            if (!exe.empty() && GetFileAttributesW(exe.c_str()) != INVALID_FILE_ATTRIBUTES) {
                const std::wstring desc = displayNameForExe(toLower(exe));
                std::wstring stem = exe.substr(exe.find_last_of(L"\\/") + 1);
                if (stem.size() > 4) stem.resize(stem.size() - 4);
                const bool fileName = desc.size() > 4 && _wcsicmp(desc.substr(desc.size() - 4).c_str(), L".exe") == 0;
                if (!desc.empty() && !fileName && _wcsicmp(desc.c_str(), stem.c_str()) != 0) title = desc;
                publisher = exeVersionField(exe, L"CompanyName");
            }
            const bool common = it.source != L"run-hkcu";
            std::wstring sub = publisher.empty() ? L"Издатель неизвестен" : publisher;
            if (common) sub += L" · " + lang::tr(L"для всех пользователей");
            const std::string id = (it.source == L"run-hklm32" ? "login.all32." : common ? "login.all." : "login.") + narrow(it.name);
            Row row = toggle(id, title, [e = it.enabled] { return e; }, [c, it](bool on) {
                setLoginEnabled(it, on);
                c.refresh();
            });
            row.subtitle = sub;
            row.icon = appIcon(exe.empty() ? it.command : exe, title, exe);
            row.textX = 52;
            if (!exe.empty()) {
                row.accessory = "magnifyingglass.circle"; // [M] s8: лупа слева от переключателя — показать, где лежит
                row.infoAction = [c, exe] { c.open(L"explorer.exe", L"/select,\"" + exe + L"\""); };
            }
            apps.push_back(row);
        }
        std::sort(apps.begin(), apps.end(), [](const Row& a, const Row& b) { return _wcsicmp(a.title.c_str(), b.title.c_str()) < 0; });
        rows.insert(rows.end(), apps.begin(), apps.end());
        p.groups.push_back(group(rows, L"Фоновая активность приложений",
                                 L"Эти программы запускаются при входе и работают в фоновом режиме — например, проверяют наличие обновлений "
                                 L"или синхронизируют файлы. Выключенные не запускаются, пока Вы снова их не включите."));
        return p;
    }, "general");

    // Язык и регион [M] s8 (кадры 10650…11700): «Предпочитаемые языки» — заголовок внутри группы и таблица «язык | название»
    // с «+ −»; ниже — образец форматов (дата, время, деньги, числа) и «Регион, Календарь, Система измерений (радио в строку),
    // Первый день недели, Формат даты, Формат чисел». Названия — по-русски из ICU (у Windows — на языке системы). Нет у
    // Windows: «Температура», «Порядок сортировки», «Сканер текста», языки приложений, «Языки перевода…»
    r.page("general/language", [](const Ctx& c) {
        static std::string selected; // выбранный язык в таблице — только в окне
        Page p;
        p.title = L"Язык и регион";
        p.helpUri = L"ms-settings:regionlanguage";
        {
            const std::vector<std::wstring> langs = userLanguages();
            std::vector<Option> opts;
            bool found = false;
            for (size_t i = 0; i < langs.size(); ++i) {
                std::wstring nat = localeNames::native(langs[i]), name = localeNames::display(langs[i]);
                if (nat.empty() || name.empty()) {
                    wchar_t buf[128] = {};
                    GetLocaleInfoEx(langs[i].c_str(), LOCALE_SNATIVELANGUAGENAME, buf, 128);
                    if (nat.empty()) nat = buf;
                    GetLocaleInfoEx(langs[i].c_str(), LOCALE_SLOCALIZEDDISPLAYNAME, buf, 128);
                    if (name.empty()) name = buf;
                    if (!nat.empty()) CharUpperBuffW(&nat[0], 1);
                }
                // «(Соединенные Штаты)» у Mac — «(США)», «(Соединенное Королевство)» — «(Великобритания)»;
                // у английского — «English (US)», «English (UK)»
                for (const auto& [from, to] : {std::pair<const wchar_t*, const wchar_t*>{L"Соединенные Штаты", L"США"},
                                               {L"Соединенное Королевство", L"Великобритания"},
                                               {L"United States", L"US"}, {L"United Kingdom", L"UK"}})
                    if (const size_t at = name.find(from); at != std::wstring::npos) name.replace(at, wcslen(from), to);
                Option o = opt(narrow(langs[i]), nat.empty() ? langs[i] : nat);
                o.detail = name + (i == 0 ? L" — " + lang::tr(L"основной") : std::wstring());
                found |= o.key == selected;
                opts.push_back(o);
            }
            if (!found) selected.clear();
            Row title = info("lang.title", L"Предпочитаемые языки", L"");
            title.bold = true;
            Row table;
            table.kind = Kind::List;
            table.id = "lang.list";
            table.wide = true;
            table.split = 0.31f; // [M] название — в 169 из 545
            table.options = opts;
            table.choice = [] { return selected; };
            table.choose = [c](const std::string& k) {
                selected = k;
                c.refresh();
            };
            table.add = [c] { c.openWindows(L"ms-settings:regionlanguage"); }; // язык ставится с загрузкой — это делает Windows
            table.remove = [c] {
                const std::wstring tag = widen(selected);
                const std::vector<std::wstring> langs = userLanguages();
                if (langs.size() < 2) {
                    c.alert(L"Нельзя убрать единственный язык", L"Добавьте другой язык, затем уберите этот.", {{L"OK", {}, true, true}});
                    return;
                }
                if (removeUserLanguage(tag)) selected.clear();
                c.refresh();
            };
            table.keywords = {"язык", "языки", "language"};
            p.groups.push_back(group({title, table}));
        }
        // Образец форматов [M]: две строки по центру — длинная дата со временем и поясом; короткая дата, деньги, число
        {
            SYSTEMTIME st;
            GetLocalTime(&st);
            wchar_t ld[96] = {}, tm[48] = {}, sd[48] = {}, st2[48] = {}, money[48] = {}, num[48] = {};
            GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_LONGDATE, &st, nullptr, ld, 96, nullptr);
            GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &st, nullptr, tm, 48);
            GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, &st, nullptr, sd, 48, nullptr);
            GetTimeFormatEx(LOCALE_NAME_USER_DEFAULT, TIME_NOSECONDS, &st, nullptr, st2, 48);
            GetCurrencyFormatEx(LOCALE_NAME_USER_DEFAULT, 0, L"12345.67", nullptr, money, 48);
            GetNumberFormatEx(LOCALE_NAME_USER_DEFAULT, 0, L"4567.89", nullptr, num, 48);
            TIME_ZONE_INFORMATION tz{};
            const DWORD tzr = GetTimeZoneInformation(&tz);
            const LONG bias = -(tz.Bias + (tzr == TIME_ZONE_ID_DAYLIGHT ? tz.DaylightBias : 0));
            wchar_t gmt[24];
            if (bias % 60) swprintf_s(gmt, L"GMT%+d:%02d", (int)(bias / 60), (int)std::abs(bias % 60));
            else swprintf_s(gmt, L"GMT%+d", (int)(bias / 60));
            // Связка даты и времени — на языке формата («в» у русского, «at» у английского, как у Mac; иначе запятая):
            // слова даты пишет сама Windows
            wchar_t lang[16] = {};
            GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, LOCALE_SISO639LANGNAME, lang, 16);
            const wchar_t* join = _wcsicmp(lang, L"ru") == 0 ? L" в " : _wcsicmp(lang, L"en") == 0 ? L" at " : L", ";
            const std::wstring line1 = std::wstring(ld) + join + tm + L" " + gmt;
            const std::wstring line2 = std::wstring(sd) + L", " + st2 + L"     " + money + L"     " + num;
            Row sample;
            sample.kind = Kind::Custom;
            sample.id = "lang.sample";
            sample.height = [c](float) { return c.win->pt(c.win->T().langSampleHeight); };
            sample.draw = [line1, line2](DrawCtx& d) {
                PrefsWindow& w = *d.win;
                const Font f = w.font(w.T().descSize, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center);
                const float cy = d.rect.cy(), lh = w.pt(w.T().descLine);
                design().drawText(d.d2d, f, line1, D2D1::RectF(d.rect.x, cy - lh, d.rect.right(), cy), w.brush(w.C().secondaryLabel));
                design().drawText(d.d2d, f, line2, D2D1::RectF(d.rect.x, cy, d.rect.right(), cy + lh), w.brush(w.C().secondaryLabel));
            };
            // Регион — SetUserGeoName (документировано); названия — по-русски
            std::vector<Option> regions;
            EnumSystemGeoNames(GEOCLASS_NATION, [](PWSTR geo, LPARAM lp) -> BOOL {
                auto* v = reinterpret_cast<std::vector<Option>*>(lp);
                std::wstring name = localeNames::country(geo);
                if (name.empty()) {
                    wchar_t buf[128] = {};
                    if (GetGeoInfoEx(geo, GEO_FRIENDLYNAME, buf, 128)) name = buf;
                }
                if (!name.empty()) v->push_back(opt(narrow(geo), name));
                return TRUE;
            }, (LPARAM)&regions);
            std::sort(regions.begin(), regions.end(), [](const Option& a, const Option& b) {
                return CompareStringEx(lang::localeName(), NORM_IGNORECASE, a.title.c_str(), -1, b.title.c_str(), -1, nullptr, nullptr, 0) == CSTR_LESS_THAN;
            });
            wchar_t geo[16] = {};
            GetUserDefaultGeoName(geo, 16);
            const std::string curGeo = narrow(geo);
            // Календарь — какие есть у формата пользователя (CAL_*), выбранный — LOCALE_ICALENDARTYPE
            std::vector<Option> cals;
            EnumCalendarInfoExEx([](LPWSTR, CALID id, LPWSTR, LPARAM lp) -> BOOL {
                auto* v = reinterpret_cast<std::vector<Option>*>(lp);
                if (const wchar_t* n = calendarName(id))
                    if (std::none_of(v->begin(), v->end(), [id](const Option& o) { return o.key == std::to_string(id); })) v->push_back(opt(std::to_string(id), n));
                return TRUE;
            }, LOCALE_NAME_USER_DEFAULT, ENUM_ALL_CALENDARS, nullptr, CAL_SCALNAME, (LPARAM)&cals);
            const std::wstring calType = win::intlValue(LOCALE_ICALENDARTYPE, L"iCalendarType");
            const std::wstring fdow = win::intlValue(LOCALE_IFIRSTDAYOFWEEK, L"iFirstDayOfWeek");
            const std::wstring meas = win::intlValue(LOCALE_IMEASURE, L"iMeasure");
            // Формат даты — краткие форматы, которые предлагает Windows для этого формата, в виде сегодняшней даты
            std::vector<Option> dates;
            {
                std::vector<std::wstring> pats;
                EnumDateFormatsExEx([](LPWSTR f, CALID, LPARAM lp) -> BOOL {
                    reinterpret_cast<std::vector<std::wstring>*>(lp)->emplace_back(f);
                    return TRUE;
                }, LOCALE_NAME_USER_DEFAULT, DATE_SHORTDATE, (LPARAM)&pats);
                const std::wstring cur = win::intlValue(LOCALE_SSHORTDATE, L"sShortDate");
                if (std::find(pats.begin(), pats.end(), cur) == pats.end() && !cur.empty()) pats.insert(pats.begin(), cur);
                for (const std::wstring& f : pats) {
                    wchar_t buf[64] = {};
                    GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &st, f.c_str(), buf, 64, nullptr);
                    if (std::none_of(dates.begin(), dates.end(), [&](const Option& o) { return o.title == buf; })) dates.push_back(opt(narrow(f), buf));
                }
            }
            const std::string curDate = narrow(win::intlValue(LOCALE_SSHORTDATE, L"sShortDate"));
            // Формат чисел — разделители групп и дробной части
            struct NumFmt {
                const char* key;
                const wchar_t *group, *dec;
            };
            static const NumFmt kNums[] = {{"comma", L",", L"."}, {"space", L" ", L","}, {"dot", L".", L","}, {"apos", L"'", L"."}};
            std::vector<Option> nums;
            for (const NumFmt& f : kNums) nums.push_back(opt(f.key, std::wstring(L"1") + f.group + L"234" + f.group + L"567" + f.dec + L"89"));
            const std::wstring curGroup = win::intlValue(LOCALE_STHOUSAND, L"sThousand"), curDec = win::intlValue(LOCALE_SDECIMAL, L"sDecimal");
            std::string curNum;
            for (const NumFmt& f : kNums)
                if ((curGroup == f.group || (curGroup == L" " && f.group[0] == L' ')) && curDec == f.dec) curNum = f.key;
            if (curNum.empty()) {
                nums.insert(nums.begin(), opt("custom", std::wstring(L"1") + curGroup + L"234" + curGroup + L"567" + curDec + L"89"));
                curNum = "custom";
            }
            Row measure;
            measure.kind = Kind::Radio;
            measure.id = "measure";
            measure.title = L"Система измерений";
            measure.inlineOptions = true;
            measure.options = {opt("0", L"Метрическая"), opt("1", L"Американская")};
            measure.choice = [m = narrow(meas)] { return m; };
            measure.choose = [c](const std::string& v) {
                if (!win::sandboxBlocks(L"формат: система мер")) {
                    SetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_IMEASURE, widen(v).c_str());
                    win::broadcastSetting(L"intl");
                }
                c.refresh();
            };
            std::vector<Row> rows{sample,
                                  popup("region", L"Регион", regions, [curGeo] { return curGeo; }, [](const std::string& g) {
                                      SetUserGeoName(widen(g).data());
                                      win::broadcastSetting(L"intl");
                                  })};
            if (!cals.empty())
                rows.push_back(popup("calendar", L"Календарь", cals, [k = narrow(calType)] { return k; }, [c](const std::string& v) {
                    if (!win::sandboxBlocks(L"формат: календарь")) {
                        SetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_ICALENDARTYPE, widen(v).c_str());
                        win::broadcastSetting(L"intl");
                    }
                    c.refresh();
                }));
            rows.push_back(measure);
            rows.push_back(popup("weekstart", L"Первый день недели",
                                 {opt("0", L"Понедельник"), opt("1", L"Вторник"), opt("2", L"Среда"), opt("3", L"Четверг"), opt("4", L"Пятница"),
                                  opt("5", L"Суббота"), opt("6", L"Воскресенье")},
                                 [f = narrow(fdow)] { return f; },
                                 [](const std::string& v) {
                                     SetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_IFIRSTDAYOFWEEK, widen(v).c_str());
                                     win::broadcastSetting(L"intl");
                                 }));
            rows.push_back(popup("dateformat", L"Формат даты", dates, [curDate] { return curDate; }, [c](const std::string& v) {
                if (!win::sandboxBlocks(L"формат: дата")) {
                    SetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_SSHORTDATE, widen(v).c_str());
                    win::broadcastSetting(L"intl");
                }
                c.refresh();
            }));
            rows.push_back(popup("numberformat", L"Формат чисел", nums, [curNum] { return curNum; }, [c](const std::string& v) {
                for (const NumFmt& f : kNums)
                    if (v == f.key && !win::sandboxBlocks(L"формат: числа")) {
                        SetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_STHOUSAND, f.group);
                        SetLocaleInfoW(LOCALE_USER_DEFAULT, LOCALE_SDECIMAL, f.dec);
                        win::broadcastSetting(L"intl");
                    }
                c.refresh();
            }));
            p.groups.push_back(group(rows));
        }
        // [M] «Приложения» у Mac — язык отдельной программы; здесь — язык самого TahoeShell (theme.language).
        // «Как в системе» — язык интерфейса Windows: русский — русский, любой другой — английский
        {
            Row app = popup("lang.tahoe", L"TahoeShell", {opt("auto", L"Как в системе"), opt("en", L"English", true), opt("ru", L"Русский")},
                            [c] {
                                const std::string& v = c.theme().language;
                                return v == "en" || v == "ru" ? v : std::string("auto");
                            },
                            [c](const std::string& v) { c.setUser("theme.language", Json(v)); });
            app.desc = L"Язык меню, Настроек и окон TahoeShell. «Как в системе» — язык интерфейса Windows.";
            app.keywords = {"язык интерфейса", "language", "english", "русский"};
            p.groups.push_back(group({app}, L"Приложения"));
        }
        p.buttons.push_back(footer(L"Форматы…", [c] { c.open(L"intl.cpl"); }));
        return p;
    }, "general");

    // Приложения (только Windows): установленные программы и приложения по умолчанию
    r.page("general/apps", [](const Ctx& c) {
        Page p;
        p.title = L"Приложения";
        p.helpUri = L"ms-settings:appsfeatures";
        p.groups.push_back(group({action("apps.defaults", L"Приложения по умолчанию",
                                         apple("type:com.apple.graphic-icon.default-apps", icon("checkmark.circle.fill", tint::blue, 0.6f)),
                                         [c] { c.openWindows(L"ms-settings:defaultapps"); }),
                                  action("apps.optional", L"Дополнительные компоненты",
                                         apple("type:com.apple.graphic-icon.app-installation", icon("puzzlepiece.extension.fill", tint::gray, 0.6f)),
                                         [c] { c.openWindows(L"ms-settings:optionalfeatures"); })}));
        struct App {
            std::wstring name, version, publisher, uninstall, icon;
            uint64_t size = 0;
        };
        std::vector<App> apps;
        std::set<std::wstring> seen;
        for (auto [root, path] : {std::pair{HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Uninstall"},
                                  std::pair{HKEY_LOCAL_MACHINE, L"SOFTWARE\\WOW6432Node\\Microsoft\\Windows\\CurrentVersion\\Uninstall"},
                                  std::pair{HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\Uninstall"}}) {
            for (const std::wstring& k : win::regSubkeys(root, path)) {
                const std::wstring key = std::wstring(path) + L"\\" + k;
                App a;
                a.name = win::regString(root, key.c_str(), L"DisplayName");
                if (a.name.empty() || win::regDword(root, key.c_str(), L"SystemComponent", 0)) continue;
                if (!win::regString(root, key.c_str(), L"ParentKeyName").empty()) continue;
                if (!seen.insert(toLower(a.name)).second) continue;
                a.version = win::regString(root, key.c_str(), L"DisplayVersion");
                a.publisher = win::regString(root, key.c_str(), L"Publisher");
                a.uninstall = win::regString(root, key.c_str(), L"UninstallString");
                a.icon = win::regString(root, key.c_str(), L"DisplayIcon");
                if (const size_t comma = a.icon.find(L','); comma != std::wstring::npos) a.icon.resize(comma);
                if (!a.icon.empty() && a.icon.front() == L'"') a.icon = a.icon.substr(1, a.icon.find(L'"', 1) - 1);
                a.size = (uint64_t)win::regDword(root, key.c_str(), L"EstimatedSize", 0) * 1024;
                apps.push_back(a);
            }
        }
        std::sort(apps.begin(), apps.end(), [](const App& a, const App& b) { return _wcsicmp(a.name.c_str(), b.name.c_str()) < 0; });
        std::vector<Row> rows;
        for (const App& a : apps) {
            Row row = button("app." + narrow(a.name), a.name, L"Удалить…", [c, a] {
                c.alert(lang::trf(L"Удалить {0}?", {lang::quoted(a.name)}), lang::trf(L"Откроется программа удаления {0}.", {lang::quoted(a.name)}),
                        {{L"Отменить", {}, false, true}, {lang::trc(L"программа", L"Удалить"), [c, a] {
                              // Команда удаления программы — как в «Параметрах» (её собственная программа удаления)
                              STARTUPINFOW si{sizeof(si)};
                              PROCESS_INFORMATION pi{};
                              std::wstring cmd = a.uninstall;
                              if (CreateProcessW(nullptr, cmd.data(), nullptr, nullptr, FALSE, 0, nullptr, nullptr, &si, &pi)) {
                                  CloseHandle(pi.hThread);
                                  CloseHandle(pi.hProcess);
                                  return;
                              }
                              DWORD err = GetLastError();
                              if (err == ERROR_ELEVATION_REQUIRED) {
                                  // Удалятелю нужны права администратора (манифест requireAdministrator — типичный NSIS):
                                  // CreateProcess такой не запускает (ошибка 740), и раньше «Удалить» молча ничего не
                                  // делал. Повтор через ShellExecuteEx «runas» — Windows сама спросит UAC.
                                  // Строку делим на программу и аргументы: «"путь" арг», «путь.exe арг» (путь с пробелами
                                  // без кавычек — до «.exe»), иначе — до первого пробела
                                  std::wstring file, args;
                                  if (!cmd.empty() && cmd.front() == L'"') {
                                      const size_t q = cmd.find(L'"', 1);
                                      file = cmd.substr(1, q == std::wstring::npos ? std::wstring::npos : q - 1);
                                      if (q != std::wstring::npos) args = cmd.substr(q + 1);
                                  } else {
                                      size_t end = toLower(cmd).find(L".exe");
                                      end = end == std::wstring::npos ? cmd.find(L' ') : end + 4;
                                      file = cmd.substr(0, end);
                                      if (end != std::wstring::npos) args = cmd.substr(end);
                                  }
                                  args.erase(0, std::min(args.find_first_not_of(L' '), args.size()));
                                  SHELLEXECUTEINFOW sei{sizeof(sei)};
                                  sei.fMask = SEE_MASK_NOCLOSEPROCESS;
                                  sei.lpVerb = L"runas";
                                  sei.lpFile = file.c_str();
                                  sei.lpParameters = args.empty() ? nullptr : args.c_str();
                                  sei.nShow = SW_SHOWNORMAL;
                                  if (ShellExecuteExW(&sei)) {
                                      if (sei.hProcess) CloseHandle(sei.hProcess);
                                      return;
                                  }
                                  err = GetLastError();
                                  if (err == ERROR_CANCELLED) return; // «Нет» в окне UAC — это ответ, не ошибка
                              }
                              TLOG("apps: uninstall failed (%lu)", err);
                              c.alert(L"Не удалось открыть программу удаления", L"Windows не запустила её. Удалите программу в «Параметрах Windows».",
                                      {{L"OK", {}, true, true}});
                          }, true}});
            });
            row.subtitle = a.publisher + (a.version.empty() ? L"" : (a.publisher.empty() ? L"" : L" · ") + a.version) +
                           (a.size ? L" · " + win::formatBytes(a.size) : L"");
            row.icon = a.icon.empty() ? icon("app.fill", tint::gray, 0.6f) : appIcon(a.icon, a.name, a.icon);
            row.enabled = !a.uninstall.empty();
            rows.push_back(row);
        }
        p.groups.push_back(group(rows, L"Установленные программы"));
        return p;
    }, "general");

    // Автозаполнение и пароли [M] s3 (строка «Основных»): пароли Windows — Диспетчер учётных данных, ключи доступа
    r.page("general/autofill", [](const Ctx& c) {
        Page p;
        p.title = L"Автозаполнение и пароли";
        p.helpUri = L"ms-settings:savedpasskeys";
        p.groups.push_back(group({action("autofill.passwords", L"Пароли", apple("app:Passwords", icon("key.fill", tint::gray, 0.58f)),
                                         [c] { c.open(L"control.exe", L"/name Microsoft.CredentialManager"); }),
                                  action("autofill.passkeys", L"Ключи доступа",
                                         apple("type:com.apple.graphic-icon.person-passkey", icon("person.badge.key.fill", tint::blue, 0.58f)),
                                         [c] { c.openWindows(L"ms-settings:savedpasskeys"); })}));
        p.groups.push_back(group({text("autofill.note", L"Пароли сайтов и программ Windows хранит в Диспетчере учётных данных, ключи "
                                                        L"доступа — в Windows Hello. Пароли браузеров — в настройках самих браузеров.")}));
        return p;
    }, "general");

    // Загрузочный диск [M] s3 (строка «Основных»): с какого тома загружается Windows и вход в особые варианты загрузки
    r.page("general/startup", [](const Ctx& c) {
        Page p;
        p.title = L"Загрузочный диск";
        p.helpUri = L"ms-settings:recovery";
        wchar_t sysDir[MAX_PATH] = {};
        GetSystemWindowsDirectoryW(sysDir, MAX_PATH);
        const std::wstring root = std::wstring(sysDir).substr(0, 3);
        wchar_t label[MAX_PATH] = {};
        GetVolumeInformationW(root.c_str(), label, MAX_PATH, nullptr, nullptr, nullptr, nullptr, 0);
        FIRMWARE_TYPE fw = FirmwareTypeUnknown;
        GetFirmwareType(&fw);
        Row vol = info("startup.volume", label[0] ? std::wstring(label) + L" (" + root.substr(0, 2) + L")" : root.substr(0, 2),
                       win::windowsVersion());
        vol.icon = icon("internaldrive.fill", tint::gray, 0.6f);
        p.groups.push_back(group({vol, info("startup.firmware", L"Режим загрузки", fw == FirmwareTypeUefi ? L"UEFI" : fw == FirmwareTypeBios ? L"BIOS (Legacy)" : L"Неизвестно")},
                                 L"Компьютер загружается с тома"));
        p.groups.push_back(group({button("startup.advanced", L"Особые варианты загрузки", L"Открыть…",
                                         [c] { c.openWindows(L"ms-settings:recovery"); },
                                         L"Запуск с другого диска или флешки, безопасный режим и восстановление — кнопка «Перезагрузить "
                                         L"сейчас» в «Восстановлении» Windows.")}));
        return p;
    }, "general");

    // Резервное копирование — на месте Time Machine [M] s3: архивация Windows и история файлов
    r.page("general/backup", [](const Ctx& c) {
        Page p;
        p.title = L"Резервное копирование";
        p.helpUri = L"ms-settings:backup";
        p.groups.push_back(group({action("backup.windows", L"Архивация Windows",
                                         apple("TimeMachineSettings.appex", icon("arrow.triangle.2.circlepath", tint::blue, 0.56f)),
                                         [c] { c.openWindows(L"ms-settings:backup"); }),
                                  action("backup.history", L"История файлов", apple("app:Time Machine", icon("clock.arrow.circlepath", tint::gray, 0.6f)),
                                         [c] { c.open(L"control.exe", L"/name Microsoft.FileHistory"); }),
                                  nav("backup.onedrive", L"Резервное копирование папок в OneDrive", Icon::sym("cloud.fill", tint::white,
                                                                                                            Color{0.0f, 0.47f, 0.84f, 1}, 0.6f),
                                      "onedrive")}));
        p.groups.push_back(group({text("backup.note", L"Архивация Windows сохраняет настройки, программы и файлы в OneDrive; история файлов — "
                                                      L"копии папок на внешнем диске, как Time Machine.")}));
        return p;
    }, "general");

    // Перенос или сброс
    r.page("general/reset", [](const Ctx& c) {
        Page p;
        p.title = L"Перенос или сброс";
        p.helpUri = L"ms-settings:recovery";
        p.groups.push_back(group({button("reset.pc", L"Вернуть компьютер в исходное состояние", L"Стереть контент и настройки…", [c] {
            c.alert(L"Вернуть компьютер в исходное состояние?",
                    L"Windows переустановится. Можно сохранить личные файлы или удалить всё — выбор будет на следующем шаге.",
                    {{L"Отменить", {}, false, true}, {L"Продолжить…", [c] { c.open(L"systemreset.exe"); }, true}});
        }, L"Переустановка Windows с сохранением личных файлов или без него.")}));
        p.groups.push_back(group({action("reset.recovery", L"Параметры восстановления",
                                         apple("TransferResetExtension.appex", icon("arrow.counterclockwise", tint::gray, 0.6f)),
                                         [c] { c.openWindows(L"ms-settings:recovery"); })}));
        return p;
    }, "general");

    // ───────────── Энергия / Аккумулятор ─────────────
    r.page("energy", [](const Ctx& c) {
        const sys::PowerState ps = sys::powerState();
        Page p;
        p.title = ps.hasBattery ? L"Аккумулятор" : L"Энергия";
        p.helpUri = L"ms-settings:powersleep";
        if (ps.hasBattery) {
            // [M] s2: заголовок в две строки — «Аккумулятор / 🔋 Полностью заряжен»
            p.subtitle = ps.percent >= 100 ? lang::tr(L"Полностью заряжен")
                                           : lang::percent(ps.percent) + (ps.charging ? L", " + lang::tr(L"заряжается") : std::wstring());
            p.subtitleIcon = "battery.100";
            p.toolbarTitleAlways = true;
            p.groups.push_back(group({popup("energy.saver", L"Режим энергосбережения",
                                            {opt("0", L"Никогда"), opt("20", L"При низком заряде"), opt("100", L"Всегда")},
                                            [] {
                                                const DWORD v = powerValue(GUID_ENERGY_SAVER_SUBGROUP, GUID_ENERGY_SAVER_BATTERY_THRESHOLD, true);
                                                return std::string(v == 0 ? "0" : v >= 100 ? "100" : "20");
                                            },
                                            [](const std::string& v) {
                                                setPowerValue(GUID_ENERGY_SAVER_SUBGROUP, GUID_ENERGY_SAVER_BATTERY_THRESHOLD, (DWORD)std::stoul(v), true);
                                            })}));
        } else {
            p.toolbarTitleAlways = true;
        }
        std::vector<Option> plans;
        std::string curPlan;
        for (const sys::PowerPlan& pl : sys::powerPlans()) {
            wchar_t g[64];
            StringFromGUID2(pl.guid, g, 64);
            plans.push_back(opt(narrow(g), pl.name));
            if (pl.active) curPlan = narrow(g);
        }
        p.groups.push_back(group({popup("energy.plan", L"Схема электропитания", plans, [curPlan] { return curPlan; },
                                        [](const std::string& v) {
                                            GUID g{};
                                            if (SUCCEEDED(CLSIDFromString(widen(v).c_str(), &g))) sys::setPowerPlan(g);
                                        })}));
        auto timeoutRow = [](std::string id, std::wstring title, GUID sub, GUID setting, bool dc) {
            return popup(std::move(id), std::move(title), timeoutOptions(),
                         [sub, setting, dc] { return nearestTimeout(powerValue(sub, setting, dc)); },
                         [sub, setting, dc](const std::string& v) { setPowerValue(sub, setting, (DWORD)std::stoul(v), dc); });
        };
        std::vector<Row> ac = {
            timeoutRow("energy.display", L"Выключать дисплей через", GUID_VIDEO_SUBGROUP, GUID_VIDEO_POWERDOWN_TIMEOUT, false),
            timeoutRow("energy.sleep", L"Переходить в режим сна через", GUID_SLEEP_SUBGROUP, GUID_STANDBY_TIMEOUT, false),
            toggle("energy.disks", L"Переводить жесткие диски в режим сна, если это возможно",
                   [] { return powerValue(GUID_DISK_SUBGROUP, GUID_DISK_POWERDOWN_TIMEOUT, false) != 0; },
                   [](bool on) { setPowerValue(GUID_DISK_SUBGROUP, GUID_DISK_POWERDOWN_TIMEOUT, on ? 1200 : 0, false); }),
            toggle("energy.wake", L"Выводить из режима сна для задач по расписанию",
                   [] { return powerValue(GUID_SLEEP_SUBGROUP, kWakeTimers, false) != 0; },
                   [](bool on) { setPowerValue(GUID_SLEEP_SUBGROUP, kWakeTimers, on ? 1 : 0, false); },
                   L"Таймеры пробуждения: Windows и программы могут будить компьютер для обновлений и заданий."),
        };
        p.groups.push_back(group(ac, ps.hasBattery ? L"От сети" : L""));
        if (ps.hasBattery)
            p.groups.push_back(group({timeoutRow("energy.display.dc", L"Выключать дисплей через", GUID_VIDEO_SUBGROUP, GUID_VIDEO_POWERDOWN_TIMEOUT, true),
                                      timeoutRow("energy.sleep.dc", L"Переходить в режим сна через", GUID_SLEEP_SUBGROUP, GUID_STANDBY_TIMEOUT, true)},
                                     L"От аккумулятора"));
        p.buttons.push_back(footer(L"Электропитание…", [c] { c.open(L"control.exe", L"/name Microsoft.PowerOptions"); }));
        return p;
    });

    // ───────────── Экран блокировки ─────────────
    r.page("lockscreen", [](const Ctx& c) {
        Page p;
        p.title = L"Экран блокировки";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:lockscreen";
        // [M] s8: выключение дисплея (от аккумулятора и от сети) и пароль после заставки или выключения дисплея
        std::vector<Row> rows;
        if (sys::powerState().hasBattery)
            rows.push_back(popup("lock.displayDc", L"Выключать дисплей в неактивном режиме при работе от аккумулятора", timeoutOptions(),
                                 [] { return nearestTimeout(powerValue(GUID_VIDEO_SUBGROUP, GUID_VIDEO_POWERDOWN_TIMEOUT, true)); },
                                 [](const std::string& v) { setPowerValue(GUID_VIDEO_SUBGROUP, GUID_VIDEO_POWERDOWN_TIMEOUT, (DWORD)std::stoul(v), true); }));
        rows.push_back(popup("lock.display", L"Выключать дисплей в неактивном режиме при работе от сети питания", timeoutOptions(),
                             [] { return nearestTimeout(powerValue(GUID_VIDEO_SUBGROUP, GUID_VIDEO_POWERDOWN_TIMEOUT, false)); },
                             [](const std::string& v) { setPowerValue(GUID_VIDEO_SUBGROUP, GUID_VIDEO_POWERDOWN_TIMEOUT, (DWORD)std::stoul(v), false); }));
        // Windows: «Если вы отошли, когда Windows должна снова потребовать вход» (DelayLockInterval) и пароль заставки
        const wchar_t* desk = L"Control Panel\\Desktop";
        Row away = popup("pw.away", L"Запрашивать пароль при появлении заставки или выключении дисплея",
                         {opt("0", L"сразу"), opt("60", L"1 минута"), opt("180", L"3 минуты"), opt("300", L"5 минут"), opt("900", L"15 минут"),
                          opt("4294967295", L"никогда", true)},
                         [desk] {
                             const DWORD v = win::regDword(HKEY_CURRENT_USER, desk, L"DelayLockInterval", 0);
                             for (DWORD s : {0u, 60u, 180u, 300u, 900u})
                                 if (v == s) return std::to_string(v);
                             return std::string(v > 900 ? "4294967295" : "0");
                         },
                         [desk](const std::string& v) {
                             win::setRegDword(HKEY_CURRENT_USER, desk, L"DelayLockInterval", (DWORD)std::stoul(v));
                             // Заставка с паролем — тоже (как одна настройка Mac)
                             win::setScreenSaverSecure(v != "4294967295");
                         });
        away.keywords = {"пароль", "блокировка", "отошли"};
        rows.push_back(away);
        p.groups.push_back(group(rows));
        // [M] s8 (кадр 26550): «Показывать сообщение на заблокированном экране» с «Задать…»; «При смене пользователя» —
        // «Показывать в окне входа: список пользователей / поля имени и пароля» и кнопки «Режим сна», «Перезагрузить»,
        // «Выключить». У Windows это политики входа (HKLM, права администратора — запрос UAC на само действие); сообщение
        // Windows показывает перед входом, отдельным окном (у Mac — на экране блокировки)
        const wchar_t* pol = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System";
        auto failed = [c] { c.alert(L"Настройка не изменена", L"Для этого нужны права администратора.", {{L"OK", {}, true, true}}); };
        auto setNotice = [c, failed](const std::wstring& text) {
            if (!win::runElevated(text.empty() ? L"legalnotice off" : L"legalnotice " + hexName(lang::tr(L"Сообщение")) + L" " + hexName(text))) failed();
            c.refresh();
        };
        auto editNotice = [c, pol, setNotice] {
            auto text = std::make_shared<std::wstring>(win::regString(HKEY_LOCAL_MACHINE, pol, L"legalnoticetext"));
            Sheet s;
            s.title = L"Сообщение на экране входа";
            Row f;
            f.kind = Kind::Field;
            f.id = "lock.message.text";
            f.title = L"Сообщение";
            f.placeholder = L"Например: «Если нашли этот компьютер, позвоните…»";
            f.text = [text] { return *text; };
            f.setText = [text](const std::wstring& v) { *text = v; };
            s.groups.push_back(group({f}));
            s.buttons = {{L"Отменить", {}, false, true}, {L"Готово", [text, setNotice] { setNotice(*text); }, true, false}};
            c.sheet(std::move(s));
        };
        Row message = toggle("lock.message", L"Показывать сообщение на заблокированном экране",
                             [pol] { return !win::regString(HKEY_LOCAL_MACHINE, pol, L"legalnoticetext").empty(); },
                             [setNotice, editNotice](bool on) {
                                 if (on) editNotice();
                                 else setNotice(L"");
                             });
        message.value = L"Задать\u2026";
        message.action = editNotice;
        // [M] s8: «Показывать имя пользователя и фото» — у Windows политика «Показывать сведения о пользователе, если
        // сеанс заблокирован» (3 — не показывать)
        Row userInfo = toggle("lock.userinfo", L"Показывать имя пользователя и фото",
                              [pol] { return win::regDword(HKEY_LOCAL_MACHINE, pol, L"DontDisplayLockedUserId", 1) != 3; },
                              [c, failed](bool on) {
                                  if (!win::runElevated(std::wstring(L"loginpolicy lockeduser ") + (on ? L"on" : L"off"))) failed();
                                  c.refresh();
                              });
        userInfo.keywords = {"имя", "фото", "аватар", "сведения о пользователе"};
        p.groups.push_back(group({userInfo, message}));
        Row loginList;
        loginList.kind = Kind::Radio;
        loginList.id = "lock.loginlist";
        loginList.title = L"Показывать в окне входа";
        loginList.inlineOptions = true;
        loginList.options = {opt("list", L"список пользователей"), opt("fields", L"поля имени и пароля")};
        loginList.choice = [pol] { return std::string(win::regDword(HKEY_LOCAL_MACHINE, pol, L"dontdisplaylastusername", 0) ? "fields" : "list"); };
        loginList.choose = [c, failed](const std::string& v) {
            if (!win::runElevated(std::wstring(L"loginpolicy namefields ") + (v == "fields" ? L"on" : L"off"))) failed();
            c.refresh();
        };
        Row shutdown = toggle("lock.shutdown", L"Показывать кнопки «Режим сна», «Перезагрузить», «Выключить»",
                              [pol] { return win::regDword(HKEY_LOCAL_MACHINE, pol, L"shutdownwithoutlogon", 1) != 0; },
                              [c, failed](bool on) {
                                  if (!win::runElevated(std::wstring(L"loginpolicy shutdown ") + (on ? L"on" : L"off"))) failed();
                                  c.refresh();
                              });
        p.groups.push_back(group({loginList, shutdown}, L"При смене пользователя"));
        const wchar_t* cdm = L"Software\\Microsoft\\Windows\\CurrentVersion\\ContentDeliveryManager";
        p.groups.push_back(group({toggle("lock.tips", L"Показывать советы и интересные факты на экране блокировки",
                                         [cdm] { return win::regDword(HKEY_CURRENT_USER, cdm, L"RotatingLockScreenOverlayEnabled", 1) != 0; },
                                         [cdm](bool on) { win::setRegDword(HKEY_CURRENT_USER, cdm, L"RotatingLockScreenOverlayEnabled", on ? 1 : 0); }),
                                  button("lock.picture", L"Картинка экрана блокировки", L"Выбрать…", [c] { c.openWindows(L"ms-settings:lockscreen"); })}));
        p.buttons.push_back(footer(L"Параметры Универсального доступа…", [c] { c.navigate("accessibility"); }));
        return p;
    });

    // ───────────── Универсальный доступ ─────────────
    r.page("accessibility", [](const Ctx& c) {
        Page p;
        p.title = L"Универсальный доступ";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:easeofaccess";
        p.groups.push_back(group({headerCard("acc.header", L"Универсальный доступ", apple("AccessibilitySettingsExtension.appex", icon("tahoe.accessibility", tint::blue, 0.7f)),
                                             L"На компьютере можно настроить функции Универсального доступа для пользователей с особыми "
                                             L"потребностями, связанными со зрением, слухом, подвижностью, речью и когнитивными навыками.",
                                             L"Подробнее…", [c] { c.open(L"https://support.microsoft.com/accessibility/windows"); })}));
        // Значки — как у Mac: чёрные с белым символом, «Дисплей» и «Управление голосом» — синие, «Движение» и RTT — зелёные
        p.groups.push_back(group({nav("acc.narrator", L"Экранный диктор", apple("type:com.apple.accessibility-settings.icon.voiceover", icon("person.wave.2.fill", tint::black, 0.58f)),
                                      "accessibility/narrator"),
                                  nav("acc.zoom", L"Увеличение", apple("type:com.apple.accessibility-settings.icon.zoom", icon("plus.magnifyingglass", tint::black, 0.6f)), "accessibility/zoom"),
                                  nav("acc.display", L"Дисплей", apple("type:com.apple.accessibility-settings.icon.display", icon("display", tint::blue, 0.58f)), "accessibility/display"),
                                  nav("acc.motion", L"Движение", apple("type:com.apple.accessibility-settings.icon.motion", icon("circle.dotted", tint::green, 0.6f)), "accessibility/motion")},
                                 L"Зрение"));
        p.groups.push_back(group({nav("acc.audio", L"Звук", apple("type:com.apple.graphic-icon.sound|Sound.appex", icon("speaker.wave.3.fill", tint::red, 0.56f)),
                                      "accessibility/audio"),
                                  nav("acc.captions", L"Сопроводительный текст", apple("type:com.apple.accessibility-settings.icon.captions", icon("captions.bubble.fill", tint::black, 0.56f)),
                                      "accessibility/captions")},
                                 L"Слух"));
        p.groups.push_back(group({action("acc.voice", L"Управление голосом", apple("type:com.apple.accessibility-settings.icon.voicecontrol", icon("waveform.and.mic", tint::blue, 0.58f)),
                                         [c] { c.openWindows(L"ms-settings:easeofaccess-speechrecognition"); }),
                                  nav("acc.keyboard", L"Клавиатура", apple("type:com.apple.graphic-icon.keyboard|KeyboardSettings.appex", icon("keyboard.fill", tint::gray, 0.56f)),
                                      "accessibility/keyboard"),
                                  nav("acc.pointer", L"Управление указателем", apple("type:com.apple.accessibility-settings.icon.pointercontrol", icon("cursorarrow.rays", tint::gray, 0.58f)),
                                      "accessibility/pointer")},
                                 L"Моторика"));
        p.groups.push_back(group({nav("acc.shortcut", L"Сочетание клавиш", apple("type:com.apple.accessibility-settings.icon.shortcut", icon("command", tint::blue, 0.56f)), "accessibility/shortcut")},
                                 L"Основные"));
        return p;
    });
    r.page("accessibility/narrator", [](const Ctx& c) {
        Page p;
        p.title = L"Экранный диктор";
        p.helpUri = L"ms-settings:easeofaccess-narrator";
        Row t = toggle("acc.narrator.on", L"Экранный диктор", [] { return sys::narratorOn(); }, [c](bool) {
            sys::toggleNarrator();
            c.refresh();
        }, L"Экранный диктор озвучивает текст и элементы на экране, чтобы с компьютером можно было работать без мыши. Включается и "
           L"выключается сочетанием Win + Ctrl + Enter.");
        p.groups.push_back(group({t, button("acc.narrator.more", L"Голос, скорость и подробности", L"Настроить…",
                                            [c] { c.openWindows(L"ms-settings:easeofaccess-narrator"); })}));
        return p;
    }, "accessibility");
    r.page("accessibility/zoom", [](const Ctx& c) {
        Page p;
        p.title = L"Увеличение";
        p.helpUri = L"ms-settings:easeofaccess-magnifier";
        p.groups.push_back(group({toggle("acc.magnifier", L"Экранная лупа", [] { return sys::magnifierOn(); }, [](bool on) { sys::setMagnifier(on); },
                                         L"Win + «+» увеличивает, Win + «−» уменьшает, Win + Esc закрывает лупу."),
                                  button("acc.magnifier.more", L"Вид и шаг увеличения", L"Настроить…",
                                         [c] { c.openWindows(L"ms-settings:easeofaccess-magnifier"); })}));
        return p;
    }, "accessibility");
    r.page("accessibility/display", [](const Ctx& c) {
        Page p;
        p.title = L"Дисплей";
        p.helpUri = L"ms-settings:easeofaccess-display";
        const wchar_t* acc = L"Software\\Microsoft\\Accessibility";
        Row ts = slider("acc.textsize", L"Размер текста", 100, 225, [acc] { return (double)win::regDword(HKEY_CURRENT_USER, acc, L"TextScaleFactor", 100); },
                        [acc](double v, bool final) {
                            if (!final) return;
                            win::setRegDword(HKEY_CURRENT_USER, acc, L"TextScaleFactor", (DWORD)std::lround(v));
                            win::broadcastSetting(L"WindowMetrics");
                        });
        ts.step = 5;
        ts.minIcon = "textformat.size.smaller";
        ts.maxIcon = "textformat.size.larger";
        p.groups.push_back(group({toggle("acc.transparency", L"Уменьшить прозрачность", [] { return !win::transparencyOn(); },
                                         [](bool on) { win::setTransparency(!on); }),
                                  ts},
                                 L"Дисплей"));
        p.groups.push_back(group({toggle("acc.filters", L"Светофильтры", [] { return sys::colorFiltersOn(); },
                                         [c](bool) {
                                             if (!sys::toggleColorFilters()) c.openWindows(L"ms-settings:easeofaccess-colorfilter");
                                             c.refresh();
                                         },
                                         L"Помогают различать цвета при дальтонизме или делают экран оттенками серого. Сочетание Win + Ctrl + C."),
                                  button("acc.contrast", L"Контрастные темы", L"Выбрать…", [c] { c.openWindows(L"ms-settings:easeofaccess-highcontrast"); }),
                                  button("acc.pointerSize", L"Размер и цвет указателя", L"Настроить…",
                                         [c] { c.openWindows(L"ms-settings:easeofaccess-mousepointer"); })},
                                 L"Цвет"));
        return p;
    }, "accessibility");
    r.page("accessibility/motion", [](const Ctx& c) {
        Page p;
        p.title = L"Движение";
        p.helpUri = L"ms-settings:easeofaccess-visualeffects";
        (void)c;
        p.groups.push_back(group({toggle("acc.motion.reduce", L"Уменьшить движение", [] { return !win::spiBool(SPI_GETCLIENTAREAANIMATION); },
                                         [](bool on) {
                                             BOOL v = on ? FALSE : TRUE;
                                             win::setSpi(SPI_SETCLIENTAREAANIMATION, 0, (void*)(uintptr_t)v);
                                         },
                                         L"Окна Windows и TahoeShell появляются и сворачиваются без анимации.")}));
        return p;
    }, "accessibility");
    r.page("accessibility/audio", [](const Ctx& c) {
        Page p;
        p.title = L"Звук";
        p.helpUri = L"ms-settings:easeofaccess-audio";
        (void)c;
        p.groups.push_back(group(
            {toggle("acc.mono", L"Монофонический звук",
                    [] { return win::regDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Multimedia\\Audio", L"AccessibilityMonoMixState", 0) != 0; },
                    [](bool on) { win::setRegDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Multimedia\\Audio", L"AccessibilityMonoMixState", on ? 1 : 0); },
                    L"Левый и правый каналы объединяются, чтобы звук был одинаковым в обоих ушах."),
             toggle("acc.flash", L"Мигать экраном при звуковых уведомлениях",
                    [] {
                        SOUNDSENTRYW s{sizeof(s)};
                        SystemParametersInfoW(SPI_GETSOUNDSENTRY, sizeof(s), &s, 0);
                        return (s.dwFlags & SSF_SOUNDSENTRYON) != 0;
                    },
                    [](bool on) {
                        SOUNDSENTRYW s{sizeof(s)};
                        SystemParametersInfoW(SPI_GETSOUNDSENTRY, sizeof(s), &s, 0);
                        s.dwFlags = on ? (s.dwFlags | SSF_SOUNDSENTRYON) : (s.dwFlags & ~SSF_SOUNDSENTRYON);
                        if (on && !s.iWindowsEffect) s.iWindowsEffect = SSWF_DISPLAY;
                        SystemParametersInfoW(SPI_SETSOUNDSENTRY, sizeof(s), &s, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
                    })}));
        return p;
    }, "accessibility");
    r.page("accessibility/captions", [](const Ctx& c) {
        Page p;
        p.title = L"Сопроводительный текст";
        p.helpUri = L"ms-settings:easeofaccess-closedcaptioning";
        p.groups.push_back(group({toggle("acc.captions.live", L"Живые субтитры", [] { return sys::liveCaptionsOn(); },
                                         [c](bool) {
                                             sys::toggleLiveCaptions();
                                             c.refresh();
                                         },
                                         L"Субтитры к любому звуку на компьютере — речь из видео, звонков и программ. Сочетание Win + Ctrl + L."),
                                  button("acc.captions.style", L"Стиль субтитров", L"Настроить…",
                                         [c] { c.openWindows(L"ms-settings:easeofaccess-closedcaptioning"); })}));
        return p;
    }, "accessibility");
    r.page("accessibility/keyboard", [](const Ctx& c) {
        Page p;
        p.title = L"Клавиатура";
        p.helpUri = L"ms-settings:easeofaccess-keyboard";
        (void)c;
        p.groups.push_back(group(
            {toggle("acc.sticky", L"Залипание клавиш", [] { return sys::stickyKeysOn(); }, [](bool on) { sys::setStickyKeys(on); },
                    L"Сочетания клавиш можно нажимать по одной клавише."),
             toggle("acc.filterkeys", L"Фильтрация ввода",
                    [] {
                        FILTERKEYS f{sizeof(f)};
                        SystemParametersInfoW(SPI_GETFILTERKEYS, sizeof(f), &f, 0);
                        return (f.dwFlags & FKF_FILTERKEYSON) != 0;
                    },
                    [](bool on) {
                        FILTERKEYS f{sizeof(f)};
                        SystemParametersInfoW(SPI_GETFILTERKEYS, sizeof(f), &f, 0);
                        f.dwFlags = on ? (f.dwFlags | FKF_FILTERKEYSON) : (f.dwFlags & ~FKF_FILTERKEYSON);
                        SystemParametersInfoW(SPI_SETFILTERKEYS, sizeof(f), &f, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
                    },
                    L"Короткие и повторные нажатия не учитываются."),
             toggle("acc.osk", L"Экранная клавиатура", [] { return sys::onscreenKeyboardOn(); }, [](bool on) { sys::setOnscreenKeyboard(on); })}));
        return p;
    }, "accessibility");
    r.page("accessibility/pointer", [](const Ctx& c) {
        Page p;
        p.title = L"Управление указателем";
        p.helpUri = L"ms-settings:easeofaccess-mouse";
        p.groups.push_back(group(
            {toggle("acc.mousekeys", L"Управление указателем с клавиатуры",
                    [] {
                        MOUSEKEYS m{sizeof(m)};
                        SystemParametersInfoW(SPI_GETMOUSEKEYS, sizeof(m), &m, 0);
                        return (m.dwFlags & MKF_MOUSEKEYSON) != 0;
                    },
                    [](bool on) {
                        MOUSEKEYS m{sizeof(m)};
                        SystemParametersInfoW(SPI_GETMOUSEKEYS, sizeof(m), &m, 0);
                        m.dwFlags = on ? (m.dwFlags | MKF_MOUSEKEYSON) : (m.dwFlags & ~MKF_MOUSEKEYSON);
                        SystemParametersInfoW(SPI_SETMOUSEKEYS, sizeof(m), &m, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE);
                    },
                    L"Указатель двигается клавишами цифровой клавиатуры."),
             button("acc.pointer.mouse", L"Скорость и кнопки мыши", L"Настроить…", [c] { c.navigate("mouse"); })}));
        return p;
    }, "accessibility");
    r.page("accessibility/shortcut", [](const Ctx& c) {
        Page p;
        p.title = L"Сочетание клавиш";
        p.helpUri = L"ms-settings:easeofaccess";
        (void)c;
        p.groups.push_back(group({info("acc.sc.narrator", L"Экранный диктор", L"Win + Ctrl + Enter"), info("acc.sc.zoom", L"Экранная лупа", L"Win + «+»"),
                                  info("acc.sc.filters", L"Светофильтры", L"Win + Ctrl + C"), info("acc.sc.captions", L"Живые субтитры", L"Win + Ctrl + L"),
                                  info("acc.sc.osk", L"Экранная клавиатура", L"Win + Ctrl + O"), info("acc.sc.voice", L"Голосовой доступ", L"Win + Ctrl + S")},
                                 L"Быстро включить", L"Функции Универсального доступа включаются и выключаются этими сочетаниями в любой программе."));
        return p;
    }, "accessibility");

    // ───────────── Уведомления [M] s5, s6 ─────────────
    r.page("notifications", [](const Ctx& c) {
        Page p;
        p.title = L"Уведомления";
        p.helpUri = L"ms-settings:notifications";
        Row hdr;
        hdr.kind = Kind::HeaderRow;
        hdr.id = "notif.header";
        hdr.title = L"Уведомления в острове";
        hdr.icon = apple("NotificationsSettings.appex", icon("bell.badge.fill", tint::red, 0.6f));
        hdr.desc = L"Показывать сообщения из Центра уведомлений в острове. Уведомления Windows настраиваются отдельно.";
        hdr.get = [c] { return c.theme().island.notifications; };
        hdr.set = [c](bool on) { c.setUser("theme.island.notifications", Json(on)); };
        const bool windowsOn = win::regDword(HKEY_CURRENT_USER, kPush, L"ToastEnabled", 1) != 0;
        p.groups.push_back(group({hdr}));
        p.groups.push_back(group({action("notif.windows", L"Уведомления Windows", icon("bell.fill", tint::red),
                                         [c] { c.openWindows(L"ms-settings:notifications"); }, windowsOn ? L"Вкл." : L"Выкл.")}));
        Row label = info("notif.show", L"Показывать уведомления:", L"");
        p.groups.push_back(group(
            {label,
             [] {
                 Row r0 = toggle("notif.lock", L"когда экран заблокирован",
                                 [] { return win::regDword(HKEY_CURRENT_USER, kPush, L"LockScreenToastEnabled", 1) != 0; },
                                 [](bool on) { win::setRegDword(HKEY_CURRENT_USER, kPush, L"LockScreenToastEnabled", on ? 1 : 0); });
                 r0.indent = 1;
                 return r0;
             }(),
             [] {
                 Row r0 = toggle("notif.critical", L"напоминания и входящие звонки — поверх экрана блокировки",
                                 [] { return win::regDword(HKEY_CURRENT_USER, kNotif, L"NOC_GLOBAL_SETTING_ALLOW_CRITICAL_TOASTS_ABOVE_LOCK", 1) != 0; },
                                 [](bool on) {
                                     win::setRegDword(HKEY_CURRENT_USER, kNotif, L"NOC_GLOBAL_SETTING_ALLOW_CRITICAL_TOASTS_ABOVE_LOCK", on ? 1 : 0);
                                 });
                 r0.indent = 1;
                 return r0;
             }(),
             toggle("notif.sound", L"Воспроизводить звук уведомлений",
                    [] { return win::regDword(HKEY_CURRENT_USER, kNotif, L"NOC_GLOBAL_SETTING_ALLOW_NOTIFICATION_SOUND", 1) != 0; },
                    [](bool on) { win::setRegDword(HKEY_CURRENT_USER, kNotif, L"NOC_GLOBAL_SETTING_ALLOW_NOTIFICATION_SOUND", on ? 1 : 0); })},
            L"Центр уведомлений", L"Центр уведомлений Windows открывается сочетанием Win + N."));
        std::vector<Row> apps;
        // [M] s5: «Уведомления от приложений» — значок, имя, подпись (что разрешено) и «›». Одна программа под
        // несколькими id — одной строкой
        std::map<std::wstring, std::pair<NotifApp, std::vector<std::wstring>>> byName;
        for (const std::wstring& id : win::regSubkeys(HKEY_CURRENT_USER, kNotif)) {
            if (id.rfind(L"Windows.SystemToast", 0) == 0 || id.find(L"Microsoft.Windows.") == 0) continue;
            NotifApp a = notifApp(id);
            if (a.name.empty()) continue;
            auto& slot = byName[a.name];
            if (slot.second.empty()) slot.first = a;
            slot.second.push_back(id);
        }
        for (auto& [name, entry] : byName) {
            const std::wstring& id = entry.second.front();
            const std::wstring key = std::wstring(kNotif) + L"\\" + id;
            const bool on = win::regDword(HKEY_CURRENT_USER, key.c_str(), L"Enabled", 1) != 0;
            const bool banner = win::regDword(HKEY_CURRENT_USER, key.c_str(), L"ShowBanner", 1) != 0;
            const bool center = win::regDword(HKEY_CURRENT_USER, key.c_str(), L"ShowInActionCenter", 1) != 0;
            const bool sound = win::regDword(HKEY_CURRENT_USER, key.c_str(), L"SoundFile", 1) != 0;
            std::wstring ids;
            for (const std::wstring& i : entry.second) ids += (ids.empty() ? L"" : L"|") + i;
            Row row = nav("notif.app." + narrow(id), name, entry.first.icon, "notifications/app:" + narrow(ids));
            std::wstring sub;
            auto add = [&sub](const wchar_t* s) { sub += (sub.empty() ? L"" : L", ") + lang::tr(s); }; // части — каждая со своим переводом
            if (banner) add(L"Баннеры");
            if (center) add(L"Центр уведомлений");
            if (sound) add(L"Звуки");
            row.subtitle = !on ? L"Выкл." : sub.empty() ? L"Без баннеров" : sub;
            apps.push_back(row);
        }
        std::sort(apps.begin(), apps.end(), [](const Row& a, const Row& b) { return _wcsicmp(a.title.c_str(), b.title.c_str()) < 0; });
        if (!apps.empty()) p.groups.push_back(group(apps, L"Уведомления от приложений"));
        (void)c;
        return p;
    });
    r.page("notifications/app", [](const Ctx& c) {
        const std::vector<std::wstring> ids = splitIds(widen(c.param()));
        const std::wstring key = std::wstring(kNotif) + L"\\" + ids.front();
        const NotifApp app = notifApp(ids.front());
        Page p;
        p.title = app.name.empty() ? ids.front() : app.name;
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:notifications";
        // Значение — у первого id, запись — во все (одна программа под несколькими id)
        auto flag = [key, ids](const wchar_t* value) {
            return std::make_pair(std::function<bool()>([key, value] { return win::regDword(HKEY_CURRENT_USER, key.c_str(), value, 1) != 0; }),
                                  std::function<void(bool)>([ids, value](bool on) {
                                      for (const std::wstring& i : ids)
                                          win::setRegDword(HKEY_CURRENT_USER, (std::wstring(kNotif) + L"\\" + i).c_str(), value, on ? 1 : 0);
                                  }));
        };
        // [M] s8: «Допуск уведомлений» со значком программы и её именем; ниже — три картинки (Рабочий стол, Центр
        // уведомлений, Экран блокировки) с флажками под ними; звук; при выключенном допуске всё ниже недоступно
        auto [allowGet, allowSet] = flag(L"Enabled");
        Row allow = toggle("napp.allow", L"Допуск уведомлений", allowGet, [allowSet = allowSet, c](bool on) {
            allowSet(on);
            c.refresh();
        }, p.title);
        allow.icon = app.icon;
        allow.iconSize = 30;
        p.groups.push_back(group({allow}));
        const bool allowed = allowGet();
        auto [bannerGet, bannerSet] = flag(L"ShowBanner");
        auto [centerGet, centerSet] = flag(L"ShowInActionCenter");
        auto [lockGet, lockSet] = flag(L"AllowContentAboveLock");
        auto [soundGet, soundSet] = flag(L"SoundFile");
        {
            struct Place {
                const wchar_t* title;
                std::function<bool()> get;
                std::function<void(bool)> set;
            };
            auto places = std::make_shared<std::vector<Place>>(std::vector<Place>{
                {L"Рабочий стол", bannerGet, bannerSet}, {L"Центр уведомлений", centerGet, centerSet}, {L"Экран блокировки", lockGet, lockSet}});
            Row tiles;
            tiles.kind = Kind::Custom;
            tiles.id = "napp.places";
            tiles.enabled = allowed;
            tiles.keywords = {"баннеры", "центр уведомлений", "экран блокировки"};
            PrefsWindow* win = c.win;
            // [M] s8: картинки 88 × 58 через 56, по центру группы; подпись 13 pt в 13 под картинкой, флажок под ней; строка 136
            auto cell = [win](RectF row, int i) {
                const float w = win->pt(88), h = win->pt(58), gap = win->pt(56);
                const float x0 = row.cx() - (w * 3 + gap * 2) / 2;
                return RectF{x0 + (w + gap) * (float)i, row.y + win->pt(16), w, h};
            };
            tiles.height = [win](float) { return win->pt(136); };
            tiles.draw = [places, cell, allowed](DrawCtx& d) {
                PrefsWindow& w = *d.win;
                RowPainter rp(w);
                const PrefsColors& C = w.C();
                const float a = allowed ? 1.0f : 0.45f;
                for (int i = 0; i < 3; ++i) {
                    const RectF r = cell(d.rect, i);
                    // Экран — лиловый градиент, как обои на картинках Apple
                    D2D1_GRADIENT_STOP stops[2] = {{0, D2D1::ColorF(0.45f, 0.62f, 0.86f, a)}, {1, D2D1::ColorF(0.55f, 0.42f, 0.72f, a)}};
                    ComPtr<ID2D1GradientStopCollection> coll;
                    ComPtr<ID2D1LinearGradientBrush> grad;
                    if (SUCCEEDED(d.d2d->CreateGradientStopCollection(stops, 2, &coll)) &&
                        SUCCEEDED(d.d2d->CreateLinearGradientBrush(D2D1::LinearGradientBrushProperties(D2D1::Point2F(0, r.y), D2D1::Point2F(0, r.bottom())),
                                                                   coll.Get(), &grad)))
                        d.d2d->FillRoundedRectangle(D2D1::RoundedRect(toD2D(r), w.pt(4), w.pt(4)), grad.Get());
                    ID2D1SolidColorBrush* white = w.brush(Color{1, 1, 1, 0.92f * a});
                    if (i == 0) {
                        d.d2d->FillRectangle(D2D1::RectF(r.x, r.y, r.right(), r.y + w.pt(2.5f)), w.brush(Color{1, 1, 1, 0.5f * a}));
                        w.fillRound(d.d2d, RectF{r.right() - w.pt(26), r.y + w.pt(5), w.pt(22), w.pt(7)}, w.pt(2), Color{1, 1, 1, 0.92f * a});
                        w.fillRound(d.d2d, RectF{r.cx() - w.pt(15), r.bottom() - w.pt(5), w.pt(30), w.pt(3)}, w.pt(1.5f), Color{1, 1, 1, 0.6f * a});
                    } else if (i == 1) {
                        d.d2d->FillRectangle(D2D1::RectF(r.x, r.y, r.right(), r.y + w.pt(2.5f)), w.brush(Color{1, 1, 1, 0.5f * a}));
                        for (int k = 0; k < 6; ++k)
                            w.fillRound(d.d2d, RectF{r.right() - w.pt(26), r.y + w.pt(5) + k * w.pt(7.5f), w.pt(22), w.pt(6)}, w.pt(2), Color{1, 1, 1, 0.92f * a});
                    } else {
                        design().drawText(d.d2d, w.font(8, DWRITE_FONT_WEIGHT_SEMI_BOLD, TextAlign::Center), L"9:41",
                                          D2D1::RectF(r.x, r.y + w.pt(5), r.right(), r.y + w.pt(16)), white);
                        w.fillRound(d.d2d, RectF{r.right() - w.pt(26), r.y + w.pt(5), w.pt(22), w.pt(7)}, w.pt(2), Color{1, 1, 1, 0.92f * a});
                        d.d2d->FillEllipse(D2D1::Ellipse(D2D1::Point2F(r.cx(), r.bottom() - w.pt(9)), w.pt(2.5f), w.pt(2.5f)), white);
                    }
                    design().drawText(d.d2d, w.font(13, DWRITE_FONT_WEIGHT_REGULAR, TextAlign::Center), (*places)[i].title,
                                      D2D1::RectF(r.x - w.pt(30), r.bottom() + w.pt(5), r.right() + w.pt(30), r.bottom() + w.pt(23)), w.brush(C.label, a));
                    const float cs = w.pt(16);
                    const bool on = (*places)[i].get();
                    rp.drawCheck(d.d2d, RectF{r.cx() - cs / 2, r.bottom() + w.pt(28), cs, cs}, on ? 1.0f : 0.0f, false, allowed);
                }
            };
            tiles.mouse = [places, cell, win, allowed](UINT msg, float x, float y) {
                if (msg != WM_LBUTTONUP || !allowed) return false;
                for (int i = 0; i < 3; ++i) {
                    const RectF r = cell(RectF{0, 0, win->T().windowWidth * win->scale() - win->pt(win->T().contentLeft + win->T().contentRight), 0}, i);
                    if (x >= r.x - win->pt(20) && x < r.right() + win->pt(20) && y >= r.y && y < r.bottom() + win->pt(46)) {
                        (*places)[i].set(!(*places)[i].get());
                        return true;
                    }
                }
                return false;
            };
            Row sound = toggle("napp.sound", L"Воспроизводить звук при получении уведомлений", soundGet, soundSet);
            sound.enabled = allowed;
            p.groups.push_back(group({tiles}));
            p.groups.push_back(group({sound}));
        }
        return p;
    }, "notifications");

    // ───────────── Фокусирование [M] s6 ─────────────
    r.page("focus", [](const Ctx& c) {
        Page p;
        p.title = L"Фокусирование";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:quiethours";
        // [M] s6, s8: список режимов — значок 30 в цветном квадрате, «›»
        const bool dndOn = focus::active(c.theme().island.focusUntil);
        Row dnd = nav("focus.dnd", L"Не беспокоить", apple("type:com.apple.graphic-icon.focus|FocusSettingsExtension.appex", icon("moon.fill", tint::indigo, 0.6f)),
                      "focus/dnd", dndOn ? L"Вкл." : L"");
        dnd.subtitle.clear();
        Row session = action("focus.session", L"Сеанс фокусировки", apple("type:com.apple.graphic-icon.timer", icon("timer", tint::orange, 0.58f)),
                             [c] { c.open(L"ms-clock:"); });
        // [M] s6 (кадр 330, по «чернилам»): значок 26 с центром в 26 от края группы, подпись с 52, строка 52
        for (Row* r : {&dnd, &session}) {
            r->iconSize = 26;
            r->iconX = 26;
            r->textX = 52;
        }
        Group modes = group({dnd, session});
        modes.rowHeight = 52;
        p.groups.push_back(std::move(modes));
        p.groups.push_back(group({text("focus.note",
                                       L"Свои режимы и расписания фокусирования Windows закрыты для других программ — их настраивают в «Параметрах Windows».",
                                       L"Открыть…", [c] { c.openWindows(L"ms-settings:quiethours"); })}));
        return p;
    });
    r.page("focus/dnd", [](const Ctx& c) {
        Page p;
        p.title = L"Не беспокоить";
        p.helpUri = L"ms-settings:quiethours";
        Row dnd = toggle("focus.dnd.on", L"Не беспокоить в острове", [c] { return focus::active(c.theme().island.focusUntil); },
                         [c](bool on) { c.setUser(focus::key, Json(on ? -1 : 0)); },
                         L"Сообщения остаются в истории. Системные баннеры и звуки Windows управляются отдельно.");
        dnd.icon = apple("type:com.apple.graphic-icon.focus|FocusSettingsExtension.appex", icon("moon.fill", tint::indigo, 0.6f));
        p.groups.push_back(group({dnd}));
        auto duration = [c](int minutes) { return [c, minutes] { c.setUser(focus::key, Json((double)focus::afterMinutes(minutes))); }; };
        p.groups.push_back(group({action("focus.halfHour", L"На 30 минут", icon("clock", tint::indigo), duration(30)),
                                  action("focus.hour", L"На 1 час", icon("clock", tint::indigo), duration(60)),
                                  action("focus.windows", L"Фокусирование Windows…", icon("moon.fill", tint::indigo),
                                         [c] { c.openWindows(L"ms-settings:quiethours"); })}));
        p.groups.push_back(group({nav("focus.dnd.apps", L"Уведомления от приложений",
                                      apple("NotificationsSettings.appex", icon("app.badge.fill", tint::red, 0.58f)), "notifications")},
                                 L"Разрешённые уведомления"));
        (void)c;
        return p;
    }, "focus");
}

} // namespace tahoe::prefs
