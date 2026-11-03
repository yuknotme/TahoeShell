#include "platform/SystemOverrides.h"
#include "core/Config.h"
#include "core/Json.h"
#include "core/Log.h"
#include "core/Paths.h"

#include <vector>

namespace tahoe::sysover {

namespace {

constexpr wchar_t kSettings[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Notifications\\Settings";

std::wstring backupPath() { return appDataDir() + L"\\windows-overrides.json"; }

// Системные уведомления Windows — со своими баннерами: им бывают нужны кнопки (сопряжение Bluetooth, «Перезагрузить»,
// Защитник), а остров кнопок уведомлений не показывает
bool systemApp(const std::wstring& id) {
    static const wchar_t* prefixes[] = {L"Windows.SystemToast.", L"Windows.Defender", L"Windows.ActionCenter", L"Windows.System.",
                                        L"Microsoft.Windows.", L"windows.immersivecontrolpanel"};
    for (const wchar_t* p : prefixes)
        if (_wcsnicmp(id.c_str(), p, wcslen(p)) == 0) return true;
    return false;
}

// Ключи программ: AUMID с «\» — вложенные ключи; программа — лист (ключ без подключей)
void collect(HKEY root, const std::wstring& path, std::vector<std::wstring>& out, int depth) {
    if (depth > 6) return;
    HKEY k = nullptr;
    if (RegOpenKeyExW(root, path.c_str(), 0, KEY_READ, &k) != ERROR_SUCCESS) return;
    DWORD subkeys = 0;
    RegQueryInfoKeyW(k, nullptr, nullptr, nullptr, &subkeys, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr, nullptr);
    if (subkeys == 0 && path.size() > wcslen(kSettings)) out.push_back(path.substr(wcslen(kSettings) + 1));
    for (DWORD i = 0; i < subkeys; ++i) {
        wchar_t name[512];
        DWORD n = (DWORD)std::size(name);
        if (RegEnumKeyExW(k, i, name, &n, nullptr, nullptr, nullptr, nullptr) == ERROR_SUCCESS) collect(root, path + L"\\" + name, out, depth + 1);
    }
    RegCloseKey(k);
}

Json loadBackup() {
    Json root = Json::parse(readFileUtf8(backupPath()));
    if (!root.isObject()) root = Json::object();
    if (!root["banners"].isObject()) root.set("banners", Json::object());
    return root;
}

void saveBackup(const Json& root) {
    if (root["banners"].size() == 0) {
        DeleteFileW(backupPath().c_str());
        return;
    }
    writeFileUtf8(backupPath(), root.dump());
}

// Программе — без баннеров Windows; прежнее значение — в запись (если его там ещё нет: после падения там уже «как было»)
bool suppress(Json& banners, const std::wstring& app) {
    if (app.empty() || systemApp(app)) return false;
    const std::wstring path = std::wstring(kSettings) + L"\\" + app;
    HKEY k = nullptr;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) return false;
    DWORD value = 0, size = sizeof(value), type = 0;
    const bool had = RegQueryValueExW(k, L"ShowBanner", nullptr, &type, (BYTE*)&value, &size) == ERROR_SUCCESS && type == REG_DWORD;
    DWORD enabled = 1;
    size = sizeof(enabled);
    RegQueryValueExW(k, L"Enabled", nullptr, nullptr, (BYTE*)&enabled, &size);
    bool changed = false;
    // Уведомления программы выключены совсем или баннеры уже выключены пользователем — не наше дело
    if (enabled != 0 && !(had && value == 0)) {
        const std::string key = narrow(app);
        if (banners[key].isNull()) banners.set(key, Json(had ? (int)value : -1));
        const DWORD zero = 0;
        changed = RegSetValueExW(k, L"ShowBanner", 0, REG_DWORD, (const BYTE*)&zero, sizeof(zero)) == ERROR_SUCCESS;
    }
    RegCloseKey(k);
    return changed;
}

} // namespace

void applyBanners() {
    std::vector<std::wstring> apps;
    collect(HKEY_CURRENT_USER, kSettings, apps, 0);
    Json root = loadBackup();
    Json banners = root["banners"];
    int n = 0;
    for (const std::wstring& app : apps) n += suppress(banners, app);
    root.set("banners", banners);
    saveBackup(root);
    if (n) TLOG("sysover: Windows banners off for %d apps", n);
}

void suppressBannerFor(const std::wstring& aumid) {
    Json root = loadBackup();
    Json banners = root["banners"];
    if (suppress(banners, aumid)) {
        root.set("banners", banners);
        saveBackup(root);
        TLOG("sysover: Windows banners off for %s", narrow(aumid).c_str());
    }
}

void restoreBanners() {
    const Json root = Json::parse(readFileUtf8(backupPath()));
    if (!root.isObject()) return;
    int n = 0;
    for (const auto& [key, was] : root["banners"].fields()) {
        const std::wstring path = std::wstring(kSettings) + L"\\" + widen(key);
        HKEY k = nullptr;
        if (RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_READ | KEY_WRITE, &k) != ERROR_SUCCESS) continue;
        // Пользователь сам успел поменять (не наш 0) — его выбор не трогаем
        DWORD value = 1, size = sizeof(value);
        const bool ours = RegQueryValueExW(k, L"ShowBanner", nullptr, nullptr, (BYTE*)&value, &size) == ERROR_SUCCESS && value == 0;
        if (ours) {
            const int old = (int)was.num(-1);
            if (old < 0) RegDeleteValueW(k, L"ShowBanner");
            else {
                const DWORD v = (DWORD)old;
                RegSetValueExW(k, L"ShowBanner", 0, REG_DWORD, (const BYTE*)&v, sizeof(v));
            }
            ++n;
        }
        RegCloseKey(k);
    }
    DeleteFileW(backupPath().c_str());
    TLOG("sysover: Windows banners restored for %d apps", n);
}

bool bannersOverridden() { return GetFileAttributesW(backupPath().c_str()) != INVALID_FILE_ATTRIBUTES; }

int overriddenCount() {
    const Json root = Json::parse(readFileUtf8(backupPath()));
    return root.isObject() ? (int)root["banners"].size() : 0;
}

void restoreAll() { restoreBanners(); }

} // namespace tahoe::sysover
