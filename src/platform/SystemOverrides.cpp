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

// Снимок сохраняем одним файлом ДО первого изменения. Иначе сбой записи или закрытие
// процесса оставляли Windows с выключенными баннерами, но без сведений о том, как их вернуть.
struct Change {
    std::wstring path;
    std::string name;
    int prior = -1; // отсутствовавший параметр при восстановлении удаляется
};

bool snapshot(HKEY key, int& prior) {
    DWORD value = 0, size = sizeof(value), type = 0;
    const LONG rc = RegQueryValueExW(key, L"ShowBanner", nullptr, &type, (BYTE*)&value, &size);
    if (rc == ERROR_FILE_NOT_FOUND) {
        prior = -1;
        return true;
    }
    if (rc != ERROR_SUCCESS || type != REG_DWORD || size != sizeof(value) || value > 1) return false;
    prior = (int)value;
    return true;
}

bool enabled(HKEY key) {
    DWORD value = 0, size = sizeof(value), type = 0;
    const LONG rc = RegQueryValueExW(key, L"Enabled", nullptr, &type, (BYTE*)&value, &size);
    return rc == ERROR_FILE_NOT_FOUND ||
           (rc == ERROR_SUCCESS && type == REG_DWORD && size == sizeof(value) && value != 0);
}

void suppress(const std::vector<std::wstring>& apps) {
    Json root = Json::object(), banners = Json::object();
    if (bannersOverridden()) {
        root = Json::parse(readFileUtf8(backupPath()));
        // Не затираем уцелевший файл при ошибке чтения или разбора.
        if (!root["banners"].isObject()) return;
        banners = root["banners"];
    }
    Json committed = banners;
    std::vector<Change> plan;
    for (const auto& app : apps) {
        if (app.empty() || systemApp(app)) continue;
        Change c{std::wstring(kSettings) + L"\\" + app, narrow(app)};
        HKEY k = nullptr;
        const LONG rc = RegOpenKeyExW(HKEY_CURRENT_USER, c.path.c_str(), 0, KEY_READ, &k);
        if (rc == ERROR_SUCCESS) {
            const bool eligible = enabled(k) && snapshot(k, c.prior) && c.prior != 0;
            RegCloseKey(k);
            if (!eligible) continue;
        } else if (rc != ERROR_FILE_NOT_FOUND) continue;
        if (c.name.empty()) continue;
        banners.set(c.name, Json(c.prior));
        plan.push_back(std::move(c));
    }
    if (plan.empty()) return;
    root.set("banners", std::move(banners));
    if (!writeFileUtf8(backupPath(), root.dump())) {
        TLOG("sysover: unable to save backup, keeping Windows banners");
        return;
    }
    int n = 0;
    for (const auto& c : plan) {
        HKEY k = nullptr;
        if (RegCreateKeyExW(HKEY_CURRENT_USER, c.path.c_str(), 0, nullptr, 0, KEY_READ | KEY_WRITE, nullptr, &k, nullptr) != ERROR_SUCCESS) continue;
        // Если выбор уже изменился, не заменяем новую настройку по старому снимку.
        int current = -1;
        const DWORD zero = 0;
        if (enabled(k) && snapshot(k, current) && current == c.prior &&
            RegSetValueExW(k, L"ShowBanner", 0, REG_DWORD, (const BYTE*)&zero, sizeof(zero)) == ERROR_SUCCESS) {
            committed.set(c.name, Json(c.prior));
            ++n;
        }
        RegCloseKey(k);
    }
    if ((size_t)n != plan.size()) {
        if (!committed.size()) DeleteFileW(backupPath().c_str());
        else {
            root.set("banners", std::move(committed));
            if (!writeFileUtf8(backupPath(), root.dump())) TLOG("sysover: could not prune skipped banners");
        }
    }
    if (n) TLOG("sysover: Windows banners off for %d apps", n);
}

} // namespace

void applyBanners() {
    std::vector<std::wstring> apps;
    collect(HKEY_CURRENT_USER, kSettings, apps, 0);
    suppress(apps);
}

void suppressBannerFor(const std::wstring& aumid) { suppress({aumid}); }

void restoreBanners() {
    Json root = Json::parse(readFileUtf8(backupPath()));
    if (!root["banners"].isObject()) return;
    Json retry = Json::object();
    int n = 0;
    for (const auto& [key, was] : root["banners"].fields()) {
        if (key.empty() || !was.isNumber() || (was.num() != -1 && was.num() != 1)) {
            retry.set(key, was);
            continue;
        }
        const std::wstring name = widen(key);
        if (name.empty() || systemApp(name)) continue;
        const std::wstring path = std::wstring(kSettings) + L"\\" + name;
        HKEY k = nullptr;
        const LONG rc = RegOpenKeyExW(HKEY_CURRENT_USER, path.c_str(), 0, KEY_READ | KEY_WRITE, &k);
        if (rc == ERROR_FILE_NOT_FOUND || rc == ERROR_PATH_NOT_FOUND) continue;
        if (rc != ERROR_SUCCESS) {
            retry.set(key, was);
            continue;
        }
        int current = -1;
        if (!snapshot(k, current)) retry.set(key, was);
        else if (current == 0) { // настройка, которую пользователь уже поменял, остаётся как есть
            const DWORD one = 1;
            const LONG result = was.num() < 0 ? RegDeleteValueW(k, L"ShowBanner")
                : RegSetValueExW(k, L"ShowBanner", 0, REG_DWORD, (const BYTE*)&one, sizeof(one));
            if (result == ERROR_SUCCESS || result == ERROR_FILE_NOT_FOUND) ++n;
            else retry.set(key, was);
        }
        RegCloseKey(k);
    }
    if (!retry.size()) DeleteFileW(backupPath().c_str());
    else {
        root.set("banners", std::move(retry));
        if (!writeFileUtf8(backupPath(), root.dump())) TLOG("sysover: keep previous backup for retry");
    }
    TLOG("sysover: Windows banners restored for %d apps", n);
}

bool bannersOverridden() { return GetFileAttributesW(backupPath().c_str()) != INVALID_FILE_ATTRIBUTES; }

int overriddenCount() {
    const Json root = Json::parse(readFileUtf8(backupPath()));
    return root.isObject() ? (int)root["banners"].size() : 0;
}

void restoreAll() { restoreBanners(); }

} // namespace tahoe::sysover
