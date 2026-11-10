#include "settings/WinSettings.h"
#include "core/Lang.h"
#include "core/Log.h"

#include <sddl.h>
#include <shobjidl_core.h>
#define SECURITY_WIN32
#include <security.h>

namespace tahoe::win {

namespace {
std::function<void(const std::wstring&)> g_sandbox;
} // namespace

void setSandbox(std::function<void(const std::wstring&)> log) { g_sandbox = std::move(log); }

// Для журнала песочницы: имя значения может быть nullptr — значение «по умолчанию» (так пишет «Звук предупреждения»)
static std::wstring regWhat(const wchar_t* path, const wchar_t* name) {
    return std::wstring(L"реестр: ") + (path ? path : L"") + L"\\" + (name && *name ? name : L"(по умолчанию)");
}

bool sandboxBlocks(const std::wstring& what) {
    if (!g_sandbox) return false;
    g_sandbox(what);
    return true;
}

DWORD regDword(HKEY root, const wchar_t* path, const wchar_t* name, DWORD def) {
    DWORD v = 0, size = sizeof(v);
    if (RegGetValueW(root, path, name, RRF_RT_REG_DWORD, nullptr, &v, &size) == ERROR_SUCCESS) return v;
    return def;
}

bool setRegDword(HKEY root, const wchar_t* path, const wchar_t* name, DWORD value) {
    if (g_sandbox && sandboxBlocks(regWhat(path, name) + L" = " + std::to_wstring(value))) return true;
    HKEY k = nullptr;
    if (RegCreateKeyExW(root, path, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
    const bool ok = RegSetValueExW(k, name, 0, REG_DWORD, (const BYTE*)&value, sizeof(value)) == ERROR_SUCCESS;
    RegCloseKey(k);
    return ok;
}

std::wstring regString(HKEY root, const wchar_t* path, const wchar_t* name, const std::wstring& def) {
    DWORD size = 0;
    if (RegGetValueW(root, path, name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, nullptr, &size) != ERROR_SUCCESS || size == 0) return def;
    std::wstring s(size / sizeof(wchar_t), L'\0');
    if (RegGetValueW(root, path, name, RRF_RT_REG_SZ | RRF_RT_REG_EXPAND_SZ, nullptr, s.data(), &size) != ERROR_SUCCESS) return def;
    while (!s.empty() && s.back() == 0) s.pop_back();
    return s;
}

bool setRegString(HKEY root, const wchar_t* path, const wchar_t* name, const std::wstring& value) {
    if (g_sandbox && sandboxBlocks(regWhat(path, name) + L" = " + value)) return true;
    HKEY k = nullptr;
    if (RegCreateKeyExW(root, path, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
    const bool ok = RegSetValueExW(k, name, 0, REG_SZ, (const BYTE*)value.c_str(), (DWORD)((value.size() + 1) * sizeof(wchar_t))) == ERROR_SUCCESS;
    RegCloseKey(k);
    return ok;
}

bool regExists(HKEY root, const wchar_t* path) {
    HKEY k = nullptr;
    if (RegOpenKeyExW(root, path, 0, KEY_READ, &k) != ERROR_SUCCESS) return false;
    RegCloseKey(k);
    return true;
}

std::vector<std::wstring> regSubkeys(HKEY root, const wchar_t* path) {
    std::vector<std::wstring> out;
    HKEY k = nullptr;
    if (RegOpenKeyExW(root, path, 0, KEY_READ, &k) != ERROR_SUCCESS) return out;
    wchar_t name[512];
    for (DWORD i = 0;; ++i) {
        DWORD len = (DWORD)std::size(name);
        if (RegEnumKeyExW(k, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        out.emplace_back(name, len);
    }
    RegCloseKey(k);
    return out;
}

std::vector<uint8_t> regBinary(HKEY root, const wchar_t* path, const wchar_t* name) {
    DWORD size = 0;
    std::vector<uint8_t> out;
    if (RegGetValueW(root, path, name, RRF_RT_REG_BINARY, nullptr, nullptr, &size) != ERROR_SUCCESS) return out;
    out.resize(size);
    if (RegGetValueW(root, path, name, RRF_RT_REG_BINARY, nullptr, out.data(), &size) != ERROR_SUCCESS) out.clear();
    return out;
}

void broadcastSetting(const wchar_t* area, UINT spi) {
    DWORD_PTR res = 0;
    SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, spi, (LPARAM)area, SMTO_ABORTIFHUNG | SMTO_NOTIMEOUTIFNOTHUNG, 200, &res);
}

UINT spiUint(UINT action, UINT def) {
    UINT v = def;
    SystemParametersInfoW(action, 0, &v, 0);
    return v;
}

bool spiBool(UINT action) {
    BOOL v = FALSE;
    SystemParametersInfoW(action, 0, &v, 0);
    return v != FALSE;
}

bool setSpi(UINT action, UINT uiParam, void* pv) {
    if (g_sandbox && sandboxBlocks(L"SystemParametersInfo " + std::to_wstring(action))) return true;
    return SystemParametersInfoW(action, uiParam, pv, SPIF_UPDATEINIFILE | SPIF_SENDCHANGE) != FALSE;
}

namespace {
constexpr wchar_t kPersonalize[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
constexpr wchar_t kDesktop[] = L"Control Panel\\Desktop";
}

std::wstring intlValue(LCTYPE type, const wchar_t* regName) {
    std::wstring v = regString(HKEY_CURRENT_USER, L"Control Panel\\International", regName);
    if (!v.empty()) return v;
    wchar_t buf[128] = {};
    GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, type, buf, (int)std::size(buf));
    return buf;
}

bool screenSaverActive() {
    if (spiBool(SPI_GETSCREENSAVEACTIVE)) return true;
    // Вызов отклонён или заставки нет: смотрим, что записано (и что заставка вообще выбрана)
    return !regString(HKEY_CURRENT_USER, kDesktop, L"SCRNSAVE.EXE").empty() && regString(HKEY_CURRENT_USER, kDesktop, L"ScreenSaveActive") == L"1" &&
           screenSaverTimeout() > 0;
}

UINT screenSaverTimeout() {
    if (const UINT t = spiUint(SPI_GETSCREENSAVETIMEOUT); t > 0) return t;
    const std::wstring s = regString(HKEY_CURRENT_USER, kDesktop, L"ScreenSaveTimeOut");
    return s.empty() ? 0 : (UINT)wcstoul(s.c_str(), nullptr, 10);
}

void setScreenSaver(UINT seconds) {
    // Заставка не выбрана — как на Mac, без неё «запускать заставку» не бывает: берём «Пустой экран» Windows
    if (seconds && regString(HKEY_CURRENT_USER, kDesktop, L"SCRNSAVE.EXE").empty()) {
        wchar_t sys[MAX_PATH] = {};
        GetSystemDirectoryW(sys, MAX_PATH);
        const std::wstring blank = std::wstring(sys) + L"\\scrnsave.scr";
        if (GetFileAttributesW(blank.c_str()) != INVALID_FILE_ATTRIBUTES) setRegString(HKEY_CURRENT_USER, kDesktop, L"SCRNSAVE.EXE", blank);
    }
    const bool ok = setSpi(SPI_SETSCREENSAVEACTIVE, seconds ? TRUE : FALSE) && (!seconds || setSpi(SPI_SETSCREENSAVETIMEOUT, seconds));
    if (!ok) {
        setRegString(HKEY_CURRENT_USER, kDesktop, L"ScreenSaveActive", seconds ? L"1" : L"0");
        if (seconds) setRegString(HKEY_CURRENT_USER, kDesktop, L"ScreenSaveTimeOut", std::to_wstring(seconds));
        broadcastSetting(nullptr);
    }
}

bool screenSaverSecure() {
    if (spiBool(SPI_GETSCREENSAVESECURE)) return true;
    return regString(HKEY_CURRENT_USER, kDesktop, L"ScreenSaverIsSecure") == L"1";
}

void setScreenSaverSecure(bool on) {
    if (!setSpi(SPI_SETSCREENSAVESECURE, on ? TRUE : FALSE)) {
        setRegString(HKEY_CURRENT_USER, kDesktop, L"ScreenSaverIsSecure", on ? L"1" : L"0");
        broadcastSetting(nullptr);
    }
}

bool windowsDark() { return regDword(HKEY_CURRENT_USER, kPersonalize, L"AppsUseLightTheme", 1) == 0; }

void setWindowsDark(bool dark) {
    setRegDword(HKEY_CURRENT_USER, kPersonalize, L"AppsUseLightTheme", dark ? 0 : 1);
    setRegDword(HKEY_CURRENT_USER, kPersonalize, L"SystemUsesLightTheme", dark ? 0 : 1);
    broadcastSetting(L"ImmersiveColorSet");
}

bool transparencyOn() { return regDword(HKEY_CURRENT_USER, kPersonalize, L"EnableTransparency", 1) != 0; }

void setTransparency(bool on) {
    setRegDword(HKEY_CURRENT_USER, kPersonalize, L"EnableTransparency", on ? 1 : 0);
    broadcastSetting(L"ImmersiveColorSet");
}

std::wstring computerName() {
    wchar_t buf[256];
    DWORD n = (DWORD)std::size(buf);
    if (GetComputerNameExW(ComputerNamePhysicalDnsHostname, buf, &n)) return std::wstring(buf, n);
    return L"";
}

std::wstring windowsVersion() {
    const wchar_t* key = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion";
    std::wstring name = regString(HKEY_LOCAL_MACHINE, key, L"ProductName", L"Windows");
    const std::wstring build = regString(HKEY_LOCAL_MACHINE, key, L"CurrentBuild");
    const DWORD ubr = regDword(HKEY_LOCAL_MACHINE, key, L"UBR", 0);
    // В реестре Windows 11 по-прежнему называется «Windows 10» — по номеру сборки
    if (_wtoi(build.c_str()) >= 22000)
        if (size_t p = name.find(L"Windows 10"); p != std::wstring::npos) name.replace(p, 10, L"Windows 11");
    const std::wstring display = regString(HKEY_LOCAL_MACHINE, key, L"DisplayVersion");
    std::wstring s = name;
    if (!display.empty()) s += L" " + display;
    if (!build.empty()) s += L" (" + build + (ubr ? L"." + std::to_wstring(ubr) : L"") + L")";
    return s;
}

std::wstring cpuName() {
    std::wstring s = regString(HKEY_LOCAL_MACHINE, L"HARDWARE\\DESCRIPTION\\System\\CentralProcessor\\0", L"ProcessorNameString");
    while (!s.empty() && s.back() == L' ') s.pop_back();
    while (!s.empty() && s.front() == L' ') s.erase(s.begin());
    return s;
}

std::wstring gpuName() {
    ComPtr<IDXGIFactory1> f;
    if (FAILED(CreateDXGIFactory1(IID_PPV_ARGS(&f)))) return L"";
    ComPtr<IDXGIAdapter1> a;
    std::wstring best;
    SIZE_T bestMem = 0;
    for (UINT i = 0; f->EnumAdapters1(i, &a) != DXGI_ERROR_NOT_FOUND; ++i) {
        DXGI_ADAPTER_DESC1 d{};
        a->GetDesc1(&d);
        a.Reset();
        if (d.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) continue;
        if (d.DedicatedVideoMemory >= bestMem) {
            bestMem = d.DedicatedVideoMemory;
            best = std::wstring(d.Description) + (bestMem ? L" " + formatBytes(bestMem) : L"");
        }
    }
    return best;
}

uint64_t memoryBytes() {
    ULONGLONG kb = 0;
    if (GetPhysicallyInstalledSystemMemory(&kb)) return kb * 1024ull;
    MEMORYSTATUSEX m{sizeof(m)};
    GlobalMemoryStatusEx(&m);
    return m.ullTotalPhys;
}

std::wstring formatBytes(uint64_t b) {
    // Как в macOS: десятичные гигабайты с двумя знаками («186,82 ГБ»), целые — без дробной части
    const double gb = b / 1e9;
    // Число — с разделителем языка («186,82 ГБ» / «186.82 GB»), единицы — на языке интерфейса
    if (b >= 1000000000000ull) return lang::number(b / 1e12, 2) + L" " + lang::tr(L"ТБ");
    if (b >= 1000000000ull) {
        if (std::abs(gb - std::round(gb)) < 0.005 || b % (1ull << 30) == 0)
            return lang::number(b % (1ull << 30) == 0 ? b / double(1ull << 30) : gb, 0) + L" " + lang::tr(L"ГБ");
        return lang::number(gb, 2) + L" " + lang::tr(L"ГБ");
    }
    if (b >= 1000000ull) return lang::number(b / 1e6, 1) + L" " + lang::tr(L"МБ");
    return lang::number(b / 1e3, 0) + L" " + lang::tr(L"КБ");
}

std::wstring memoryDescription() {
    // SMBIOS, структуры 17 (Memory Device): тип памяти — смещение 0x12, частота — 0x15, настроенная частота — 0x20
    std::wstring total = formatBytes(memoryBytes());
    const UINT size = GetSystemFirmwareTable('RSMB', 0, nullptr, 0);
    if (!size) return total;
    std::vector<uint8_t> buf(size);
    if (GetSystemFirmwareTable('RSMB', 0, buf.data(), size) != size || size < 8) return total;
    const uint32_t len = *reinterpret_cast<const uint32_t*>(buf.data() + 4);
    const uint8_t* p = buf.data() + 8;
    const uint8_t* end = p + std::min<uint32_t>(len, size - 8);
    unsigned speed = 0;
    uint8_t type = 0;
    while (p + 4 <= end) {
        const uint8_t t = p[0], hl = p[1];
        if (t == 17 && hl >= 0x17 && p + hl <= end) {
            const uint16_t sz = *reinterpret_cast<const uint16_t*>(p + 0x0C);
            if (sz != 0 && sz != 0xFFFF) { // модуль установлен
                const unsigned s = *reinterpret_cast<const uint16_t*>(p + 0x15);
                const unsigned cs = hl >= 0x22 ? *reinterpret_cast<const uint16_t*>(p + 0x20) : 0;
                speed = std::max(speed, cs ? cs : s);
                if (!type) type = p[0x12];
            }
        }
        const uint8_t* q = p + hl;
        while (q + 1 < end && !(q[0] == 0 && q[1] == 0)) ++q;
        p = q + 2;
        if (t == 127) break;
    }
    const wchar_t* kind = type == 0x18 ? L"DDR3" : type == 0x1A ? L"DDR4" : type == 0x1B ? L"LPDDR" : type == 0x1C ? L"LPDDR2"
                        : type == 0x1D ? L"LPDDR3" : type == 0x1E ? L"LPDDR4" : type == 0x22 ? L"DDR5" : type == 0x23 ? L"LPDDR5" : nullptr;
    if (speed) total += L" " + std::to_wstring(speed) + L" MHz";
    if (kind) total += std::wstring(L" ") + kind;
    return total;
}

std::wstring biosSerial() {
    // SMBIOS, структура 1 (System Information): серийный номер — строка по номеру в смещении 7
    const UINT size = GetSystemFirmwareTable('RSMB', 0, nullptr, 0);
    if (!size) return L"";
    std::vector<uint8_t> buf(size);
    if (GetSystemFirmwareTable('RSMB', 0, buf.data(), size) != size || size < 8) return L"";
    const uint32_t len = *reinterpret_cast<const uint32_t*>(buf.data() + 4);
    const uint8_t* p = buf.data() + 8;
    const uint8_t* end = p + std::min<uint32_t>(len, size - 8);
    while (p + 4 <= end) {
        const uint8_t type = p[0], hl = p[1];
        const uint8_t* strings = p + hl;
        auto str = [&](uint8_t index) -> std::string {
            if (!index) return {};
            const char* s = (const char*)strings;
            for (uint8_t i = 1; i < index && (const uint8_t*)s < end; ++i) s += strlen(s) + 1;
            return (const uint8_t*)s < end ? std::string(s) : std::string{};
        };
        if (type == 1 && hl >= 8) {
            std::string s = str(p[7]);
            if (s.find("O.E.M") != std::string::npos || s.find("Default") != std::string::npos || s.find("To be filled") != std::string::npos) s.clear();
            return widen(s);
        }
        // Следующая структура: после строк — двойной ноль
        const uint8_t* q = strings;
        while (q + 1 < end && !(q[0] == 0 && q[1] == 0)) ++q;
        p = q + 2;
        if (type == 127) break;
    }
    return L"";
}

// Картинка на рабочем столе; пусто — сплошной цвет. Значение WallPaper в реестре после выбора «Сплошной цвет» остаётся
// прежним — ему не верим (как и Backdrop): только IDesktopWallpaper и SPI_GETDESKWALLPAPER
std::wstring currentWallpaper() {
    ComPtr<IDesktopWallpaper> dw;
    if (SUCCEEDED(CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dw)))) {
        LPWSTR path = nullptr;
        if (SUCCEEDED(dw->GetWallpaper(nullptr, &path)) && path) {
            std::wstring s = path;
            CoTaskMemFree(path);
            if (!s.empty()) return s;
        }
    }
    wchar_t buf[MAX_PATH * 2] = {};
    SystemParametersInfoW(SPI_GETDESKWALLPAPER, (UINT)std::size(buf), buf, 0);
    return buf;
}

// Обои этого монитора. [M] 27.10.2026: у пользователя на мониторах разные обои — общий путь (GetWallpaper без монитора)
// тогда пуст, и на картинке устройства был сплошной цвет; поэтому — по монитору (его прямоугольник), иначе общий
std::wstring monitorWallpaper(const RECT& monitor) {
    ComPtr<IDesktopWallpaper> dw;
    if (SUCCEEDED(CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dw)))) {
        UINT n = 0;
        dw->GetMonitorDevicePathCount(&n);
        for (UINT i = 0; i < n; ++i) {
            LPWSTR id = nullptr;
            RECT r{};
            if (FAILED(dw->GetMonitorDevicePathAt(i, &id)) || !id) continue;
            std::wstring path;
            if (SUCCEEDED(dw->GetMonitorRECT(id, &r)) && EqualRect(&r, &monitor)) {
                LPWSTR p = nullptr;
                if (SUCCEEDED(dw->GetWallpaper(id, &p)) && p) {
                    path = p;
                    CoTaskMemFree(p);
                }
            }
            CoTaskMemFree(id);
            if (!path.empty()) return path;
        }
    }
    return currentWallpaper();
}

COLORREF desktopColor() {
    ComPtr<IDesktopWallpaper> dw;
    COLORREF c = GetSysColor(COLOR_DESKTOP);
    if (SUCCEEDED(CoCreateInstance(CLSID_DesktopWallpaper, nullptr, CLSCTX_ALL, IID_PPV_ARGS(&dw)))) dw->GetBackgroundColor(&c);
    return c;
}

namespace {
// Производитель так, как его называют люди: в SMBIOS — юридическое имя («Gigabyte Technology Co., Ltd.»,
// «Micro-Star International Co., Ltd.»), и модель с ним не помещалась в «Об этом компьютере» (снимок второго ПК
// 29.10.2026). Известные — коротким именем, остальные — без «Co., Ltd.», «Inc.», «Corporation»…
std::wstring shortMaker(std::wstring m) {
    while (!m.empty() && iswspace(m.back())) m.pop_back();
    std::wstring low = m;
    for (auto& ch : low) ch = (wchar_t)towlower(ch);
    static const std::pair<const wchar_t*, const wchar_t*> known[] = {
        {L"gigabyte", L"Gigabyte"}, {L"asustek", L"ASUS"},  {L"asus", L"ASUS"},       {L"micro-star", L"MSI"},
        {L"msi", L"MSI"},           {L"asrock", L"ASRock"}, {L"hewlett", L"HP"},      {L"hp", L"HP"},
        {L"dell", L"Dell"},         {L"lenovo", L"Lenovo"}, {L"acer", L"Acer"},       {L"microsoft", L"Microsoft"},
        {L"samsung", L"Samsung"},   {L"huawei", L"Huawei"}, {L"xiaomi", L"Xiaomi"},   {L"razer", L"Razer"},
        {L"apple", L"Apple"},       {L"intel", L"Intel"},   {L"biostar", L"Biostar"}, {L"supermicro", L"Supermicro"},
        {L"toshiba", L"Toshiba"},   {L"fujitsu", L"Fujitsu"}, {L"sony", L"Sony"},     {L"lg electronics", L"LG"},
        {L"medion", L"Medion"}};
    // Имя целиком или первое слово: «asus» — да, «asusxyz» — нет
    for (const auto& [prefix, name] : known) {
        const size_t n = wcslen(prefix);
        if (low.compare(0, n, prefix) == 0 && (low.size() == n || !iswalpha(low[n]))) return name;
    }
    for (const wchar_t* tail : {L" co., ltd.", L" co.,ltd.", L" co., ltd", L" co.,ltd", L" corporation", L" corp.", L" inc.", L" inc",
                                L" ltd.", L" ltd", L" limited", L" gmbh", L" technology", L" computer", L" international", L","}) {
        const size_t n = wcslen(tail);
        if (low.size() > n && low.compare(low.size() - n, n, tail) == 0) {
            m.resize(m.size() - n), low.resize(low.size() - n);
            while (!m.empty() && (iswspace(m.back()) || m.back() == L',')) m.pop_back(), low.pop_back();
        }
    }
    return m;
}

bool junkSmbios(const std::wstring& s) {
    return s.empty() || s.find(L"To be filled") != std::wstring::npos || s.find(L"System Product") != std::wstring::npos ||
           s.find(L"O.E.M") != std::wstring::npos || s.find(L"Default") != std::wstring::npos;
}

bool startsWithNoCase(const std::wstring& s, const std::wstring& prefix) {
    return !prefix.empty() && s.size() >= prefix.size() && _wcsnicmp(s.c_str(), prefix.c_str(), prefix.size()) == 0;
}
} // namespace

std::wstring productName() {
    const wchar_t* key = L"HARDWARE\\DESCRIPTION\\System\\BIOS";
    return productNameFrom(regString(HKEY_LOCAL_MACHINE, key, L"SystemManufacturer"), regString(HKEY_LOCAL_MACHINE, key, L"SystemProductName"),
                           regString(HKEY_LOCAL_MACHINE, key, L"BaseBoardProduct"));
}

std::wstring boardName() {
    const wchar_t* key = L"HARDWARE\\DESCRIPTION\\System\\BIOS";
    return boardNameFrom(regString(HKEY_LOCAL_MACHINE, key, L"BaseBoardManufacturer"), regString(HKEY_LOCAL_MACHINE, key, L"BaseBoardProduct"));
}

std::wstring productNameFrom(const std::wstring& rawMaker, const std::wstring& model, const std::wstring& board) {
    const std::wstring maker = shortMaker(rawMaker);
    if (junkSmbios(model)) return L"Настольный компьютер";
    // Самосборный ПК: модель системы — это модель платы (Gigabyte: «Z390 AORUS ULTRA» при плате «Z390 AORUS ULTRA-CF»);
    // как у остальных самосборных — «Настольный компьютер», а плата — строкой ниже
    if (startsWithNoCase(board, model) || startsWithNoCase(model, board)) return L"Настольный компьютер";
    if (junkSmbios(maker) || startsWithNoCase(model, maker)) return model;
    return maker + L" " + model;
}

std::wstring boardNameFrom(const std::wstring& rawMaker, const std::wstring& model) {
    const std::wstring maker = shortMaker(rawMaker);
    if (model.empty()) return maker;
    return maker.empty() || startsWithNoCase(model, maker) ? model : maker + L" " + model;
}

std::wstring modelName() {
    const wchar_t* key = L"HARDWARE\\DESCRIPTION\\System\\BIOS";
    std::wstring maker = regString(HKEY_LOCAL_MACHINE, key, L"SystemManufacturer");
    std::wstring model = regString(HKEY_LOCAL_MACHINE, key, L"SystemProductName");
    auto junk = [](const std::wstring& s) {
        return s.empty() || s.find(L"To be filled") != std::wstring::npos || s.find(L"System Product") != std::wstring::npos ||
               s.find(L"O.E.M") != std::wstring::npos || s.find(L"Default") != std::wstring::npos;
    };
    if (junk(model)) {
        // Самосборный ПК: модель системной платы
        maker = regString(HKEY_LOCAL_MACHINE, key, L"BaseBoardManufacturer");
        model = regString(HKEY_LOCAL_MACHINE, key, L"BaseBoardProduct");
    }
    if (junk(maker)) maker.clear();
    if (!maker.empty() && model.find(maker) == 0) maker.clear();
    return maker.empty() ? model : maker + L" " + model;
}

std::wstring userName() {
    // Как в «Параметрах» Windows: имя из учётной записи Microsoft или «Полное имя», иначе — имя входа
    if (std::wstring d = userDisplayName(); !d.empty()) return d;
    wchar_t buf[256];
    ULONG n = (ULONG)std::size(buf);
    if (GetUserNameExW(NameDisplay, buf, &n) && n > 1) return std::wstring(buf);
    DWORD m = (DWORD)std::size(buf);
    if (GetUserNameW(buf, &m)) return std::wstring(buf);
    return L"";
}

std::wstring userEmail() {
    for (const std::wstring& k : regSubkeys(HKEY_CURRENT_USER, L"Software\\Microsoft\\IdentityCRL\\UserExtendedProperties"))
        if (k.find(L'@') != std::wstring::npos) return k;
    std::wstring s = regString(HKEY_CURRENT_USER, L"Software\\Microsoft\\OneDrive\\Accounts\\Personal", L"UserEmail");
    return s;
}

namespace {
std::wstring currentSid() {
    HANDLE tok = nullptr;
    std::wstring out;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return out;
    DWORD size = 0;
    GetTokenInformation(tok, TokenUser, nullptr, 0, &size);
    std::vector<uint8_t> buf(size);
    if (size && GetTokenInformation(tok, TokenUser, buf.data(), size, &size)) {
        LPWSTR s = nullptr;
        if (ConvertSidToStringSidW(reinterpret_cast<TOKEN_USER*>(buf.data())->User.Sid, &s)) {
            out = s;
            LocalFree(s);
        }
    }
    CloseHandle(tok);
    return out;
}
} // namespace

std::wstring userPicture() {
    const std::wstring sid = currentSid();
    if (sid.empty()) return L"";
    const std::wstring key = L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\AccountPicture\\Users\\" + sid;
    for (const wchar_t* n : {L"Image448", L"Image240", L"Image192", L"Image96"}) {
        std::wstring p = regString(HKEY_LOCAL_MACHINE, key.c_str(), n);
        if (!p.empty() && GetFileAttributesW(p.c_str()) != INVALID_FILE_ATTRIBUTES) return p;
    }
    return L"";
}

bool isAdmin() {
    HANDLE tok = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &tok)) return false;
    TOKEN_ELEVATION_TYPE type{};
    DWORD size = 0;
    bool admin = false;
    if (GetTokenInformation(tok, TokenElevationType, &type, sizeof(type), &size)) {
        if (type == TokenElevationTypeLimited || type == TokenElevationTypeFull) admin = true;
    }
    if (!admin) {
        SID_IDENTIFIER_AUTHORITY nt = SECURITY_NT_AUTHORITY;
        PSID group = nullptr;
        if (AllocateAndInitializeSid(&nt, 2, SECURITY_BUILTIN_DOMAIN_RID, DOMAIN_ALIAS_RID_ADMINS, 0, 0, 0, 0, 0, 0, &group)) {
            BOOL member = FALSE;
            CheckTokenMembership(nullptr, group, &member);
            admin = member != FALSE;
            FreeSid(group);
        }
    }
    CloseHandle(tok);
    return admin;
}

bool runElevated(const std::wstring& args) {
    if (sandboxBlocks(L"права администратора: " + args)) return false;
    wchar_t exe[MAX_PATH * 2];
    GetModuleFileNameW(nullptr, exe, (DWORD)std::size(exe));
    SHELLEXECUTEINFOW sei{sizeof(sei)};
    sei.fMask = SEE_MASK_NOCLOSEPROCESS | SEE_MASK_FLAG_NO_UI;
    sei.lpVerb = L"runas";
    sei.lpFile = exe;
    const std::wstring a = L"--elevated " + args;
    sei.lpParameters = a.c_str();
    sei.nShow = SW_HIDE;
    // Повторный вход (ниже очередь прокачивается — пункт меню, будильник самопроверки могут позвать нас ещё раз): второе
    // действие не запускаем, пока ждём первое. «Нужны права» на него не показываем — страница перестроится и покажет, как есть
    static thread_local bool busy = false;
    if (busy) {
        TLOG("settings: elevated action busy, skipped");
        return true;
    }
    if (!ShellExecuteExW(&sei) || !sei.hProcess) return false;
    // Ждём действие, прокачивая очередь: раньше WaitForSingleObject до 30 с держал поток окна — окно не отвечало, оболочка и
    // повторный запуск, которые шлют нам сообщения, ждали. Ввод (мышь, клавиши) не берём — он дождётся конца в очереди, так
    // щелчки не входят в страницу посреди её же кнопки. WM_QUIT — обратно в очередь главному циклу
    busy = true;
    constexpr DWORD kWaitMs = 30000;
    constexpr DWORD kWake = QS_POSTMESSAGE | QS_SENDMESSAGE | QS_PAINT | QS_TIMER;
    const ULONGLONG until = GetTickCount64() + kWaitMs;
    bool done = false;
    for (;;) {
        MSG msg;
        bool quit = false;
        while (PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE | PM_QS_POSTMESSAGE | PM_QS_SENDMESSAGE | PM_QS_PAINT)) {
            if (msg.message == WM_QUIT) {
                PostQuitMessage((int)msg.wParam);
                quit = true;
                break;
            }
            TranslateMessage(&msg);
            DispatchMessageW(&msg);
        }
        if (quit) break;
        const ULONGLONG now = GetTickCount64();
        if (now >= until) break;
        const DWORD r = MsgWaitForMultipleObjects(1, &sei.hProcess, FALSE, (DWORD)(until - now), kWake);
        if (r == WAIT_OBJECT_0) {
            done = true;
            break;
        }
        if (r != WAIT_OBJECT_0 + 1) break; // время вышло или ошибка
    }
    busy = false;
    DWORD code = 1;
    GetExitCodeProcess(sei.hProcess, &code);
    CloseHandle(sei.hProcess);
    // Действие ещё идёт (долгое, или приложение закрывается) — это не отказ в правах: раньше код STILL_ACTIVE принимался за
    // отказ и показывалось ложное «Для этого нужны права администратора». Страница перестроится по тому, что уже сделано
    if (!done && code == STILL_ACTIVE) {
        TLOG("settings: elevated action still running");
        return true;
    }
    return code == 0;
}

} // namespace tahoe::win
