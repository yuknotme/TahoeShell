#include "platform/AppIdentity.h"

#include <appmodel.h>
#include <tlhelp32.h>
#include <propvarutil.h>

namespace tahoe {

std::wstring exePathForPid(DWORD pid) {
    std::wstring path;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return path;
    wchar_t buf[MAX_PATH * 2];
    DWORD size = (DWORD)std::size(buf);
    if (QueryFullProcessImageNameW(proc, 0, buf, &size)) path.assign(buf, size);
    CloseHandle(proc);
    return toLower(path);
}

namespace {

// Имя exe процесса из снимка списка процессов — без OpenProcess: путь процесса SYSTEM (consent.exe — запрос UAC)
// оболочке без прав администратора не узнать (доступ запрещён)
std::wstring exeNameForPid(DWORD pid) {
    std::wstring name;
    HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
    if (snap == INVALID_HANDLE_VALUE) return name;
    PROCESSENTRY32W pe{sizeof(pe)};
    for (BOOL ok = Process32FirstW(snap, &pe); ok; ok = Process32NextW(snap, &pe))
        if (pe.th32ProcessID == pid) {
            name = pe.szExeFile;
            break;
        }
    CloseHandle(snap);
    return name;
}

std::wstring aumidForPid(DWORD pid) {
    std::wstring id;
    HANDLE proc = OpenProcess(PROCESS_QUERY_LIMITED_INFORMATION, FALSE, pid);
    if (!proc) return id;
    UINT32 len = 0;
    if (GetApplicationUserModelId(proc, &len, nullptr) == ERROR_INSUFFICIENT_BUFFER && len > 0) {
        std::wstring buf(len, L'\0');
        if (GetApplicationUserModelId(proc, &len, buf.data()) == ERROR_SUCCESS) {
            buf.resize(wcslen(buf.c_str()));
            id = buf;
        }
    }
    CloseHandle(proc);
    return id;
}

std::wstring aumidForWindow(HWND hwnd) {
    std::wstring id;
    ComPtr<IPropertyStore> store;
    if (FAILED(SHGetPropertyStoreForWindow(hwnd, IID_PPV_ARGS(&store)))) return id;
    PROPVARIANT pv;
    PropVariantInit(&pv);
    if (SUCCEEDED(store->GetValue(PKEY_AppUserModel_ID, &pv)) && pv.vt == VT_LPWSTR && pv.pwszVal)
        id = pv.pwszVal;
    PropVariantClear(&pv);
    return id;
}

// Окно UWP-приложения живёт в ApplicationFrameHost; настоящий процесс — у дочернего CoreWindow.
DWORD uwpChildPid(HWND frame, DWORD framePid) {
    struct Ctx { DWORD framePid; DWORD result; } ctx{framePid, 0};
    EnumChildWindows(frame, [](HWND child, LPARAM lp) -> BOOL {
        auto c = reinterpret_cast<Ctx*>(lp);
        DWORD pid = 0;
        GetWindowThreadProcessId(child, &pid);
        if (pid != c->framePid) {
            c->result = pid;
            return FALSE;
        }
        return TRUE;
    }, reinterpret_cast<LPARAM>(&ctx));
    return ctx.result;
}

} // namespace

AppIdentity identifyWindow(HWND hwnd) {
    AppIdentity id;
    GetWindowThreadProcessId(hwnd, &id.pid);
    id.aumid = aumidForWindow(hwnd);
    wchar_t cls[64] = {};
    GetClassNameW(hwnd, cls, (int)std::size(cls));
    if (wcscmp(cls, L"ApplicationFrameWindow") == 0) {
        DWORD child = uwpChildPid(hwnd, id.pid);
        if (!child) {
            // Свёрнутое/приостановленное UWP-приложение: его CoreWindow отсоединяется от рамки и живёт
            // отдельным окном верхнего уровня с тем же заголовком. Пустой заголовок ничего не говорит: поиск без него
            // находил любой CoreWindow — так служебная пустая рамка Проводника становилась «Параметрами» Windows в Dock
            wchar_t title[256] = {};
            GetWindowTextW(hwnd, title, (int)std::size(title));
            HWND core = nullptr;
            while (title[0] && (core = FindWindowExW(nullptr, core, L"Windows.UI.Core.CoreWindow", title)) != nullptr) {
                DWORD pid = 0;
                GetWindowThreadProcessId(core, &pid);
                if (pid && pid != id.pid) { child = pid; break; }
            }
        }
        if (!child) {
            // Приложение в рамку ещё не загрузилось, но рамка уже знает его AppUserModelID — узнаём по нему (exe — не
            // ApplicationFrameHost: так «Параметры» Windows попадали в Dock «Application Frame Host» с запуском рамки).
            // Пустая служебная рамка без AUMID — не окно приложения
            if (id.aumid.empty()) return {};
            return id;
        }
        id.pid = child;
        if (id.aumid.empty()) id.aumid = aumidForPid(child);
    }
    id.exePath = exePathForPid(id.pid);
    if (id.aumid.empty()) id.aumid = aumidForPid(id.pid);
    if (id.empty()) {
        // [≈] Процесс SYSTEM (оболочка — без прав администратора): у панели задач Windows его окно есть — запрос UAC,
        // отложенный, пока впереди другая программа (мигающая кнопка «Контроль учётных записей»). Без этого Dock его
        // не показывал вовсе. Путь — из папки System32, если там такой файл есть (другие — не угадать)
        const std::wstring name = exeNameForPid(id.pid);
        wchar_t sys[MAX_PATH] = L"";
        if (!name.empty() && GetSystemDirectoryW(sys, MAX_PATH)) {
            const std::wstring path = std::wstring(sys) + L"\\" + name;
            if (GetFileAttributesW(path.c_str()) != INVALID_FILE_ATTRIBUTES) id.exePath = toLower(path);
        }
    }
    return id;
}

std::wstring exeVersionField(const std::wstring& exePath, const wchar_t* field) {
    DWORD handle = 0;
    DWORD size = GetFileVersionInfoSizeW(exePath.c_str(), &handle);
    if (size > 0) {
        std::vector<BYTE> data(size);
        if (GetFileVersionInfoW(exePath.c_str(), 0, size, data.data())) {
            struct LangCp { WORD lang, cp; } *tr = nullptr;
            UINT trLen = 0;
            if (VerQueryValueW(data.data(), L"\\VarFileInfo\\Translation", (void**)&tr, &trLen) && trLen >= sizeof(LangCp)) {
                wchar_t key[128];
                swprintf_s(key, L"\\StringFileInfo\\%04x%04x\\%s", tr[0].lang, tr[0].cp, field);
                wchar_t* desc = nullptr;
                UINT descLen = 0;
                if (VerQueryValueW(data.data(), key, (void**)&desc, &descLen) && desc && descLen > 1) {
                    std::wstring s(desc);
                    while (!s.empty() && iswspace(s.back())) s.pop_back();
                    return s;
                }
            }
        }
    }
    return {};
}

std::wstring displayNameForExe(const std::wstring& exePath) {
    if (std::wstring s = exeVersionField(exePath, L"FileDescription"); !s.empty()) return s;
    size_t slash = exePath.find_last_of(L"\\/");
    std::wstring name = slash == std::wstring::npos ? exePath : exePath.substr(slash + 1);
    size_t dot = name.find_last_of(L'.');
    if (dot != std::wstring::npos) name.resize(dot);
    if (!name.empty()) name[0] = towupper(name[0]);
    return name;
}

std::wstring displayNameForAumid(const std::wstring& aumid) {
    std::wstring name;
    ComPtr<IShellItem> item;
    std::wstring parse = L"shell:AppsFolder\\" + aumid;
    if (SUCCEEDED(SHCreateItemFromParsingName(parse.c_str(), nullptr, IID_PPV_ARGS(&item)))) {
        PWSTR n = nullptr;
        if (SUCCEEDED(item->GetDisplayName(SIGDN_NORMALDISPLAY, &n)) && n) {
            name = n;
            CoTaskMemFree(n);
        }
    }
    return name;
}

} // namespace tahoe
