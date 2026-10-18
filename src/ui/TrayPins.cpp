#include "ui/TrayPins.h"
#include "core/Log.h"

#include <shlobj.h>

namespace tahoe {

namespace {
std::wstring lower(std::wstring s) {
    CharLowerBuffW(s.data(), (DWORD)s.size());
    return s;
}
} // namespace

void TrayPins::load(Config* cfg, bool persist) {
    cfg_ = cfg;
    persist_ = persist;
    keys_.clear();
    exes_.clear();
    if (persist_) {
        for (auto& j : cfg_->user("tray.pinned").items())
            if (j.isString()) keys_[widen(j.str())] = true;
        for (auto& j : cfg_->user("tray.hidden").items())
            if (j.isString()) keys_[widen(j.str())] = false;
        for (auto& [exe, v] : cfg_->user("tray.apps").fields()) exes_[widen(exe)] = v.boolean();
    }
    readWindowsChoices();
    TLOG("tray: %zu pinned/hidden icons, %zu apps, %zu windows choices", keys_.size(), exes_.size(), windows_.size());
}

bool TrayPins::decided(const TrayIcon& icon) const {
    return keys_.count(icon.key) || (!icon.exePath.empty() && exes_.count(icon.exePath));
}

bool TrayPins::isPinned(const TrayIcon& icon) const {
    if (auto it = keys_.find(icon.key); it != keys_.end()) return it->second;
    if (icon.exePath.empty()) return false;
    if (auto it = exes_.find(icon.exePath); it != exes_.end()) return it->second;
    if (auto it = windows_.find(icon.exePath); it != windows_.end()) return it->second;
    return false;
}

void TrayPins::setPinned(const TrayIcon& icon, bool pinned) {
    if (icon.key.empty()) return;
    keys_[icon.key] = pinned;
    if (!icon.exePath.empty()) exes_[icon.exePath] = pinned;
    TLOG("tray: %s %s", pinned ? "pin" : "hide", narrow(icon.key).c_str());
    save();
}

void TrayPins::save() {
    if (!persist_ || !cfg_) return;
    Json pinned = Json::array(), hidden = Json::array(), apps = Json::object();
    for (auto& [key, on] : keys_) (on ? pinned : hidden).push(Json(narrow(key)));
    for (auto& [exe, on] : exes_) apps.set(narrow(exe), Json(on));
    cfg_->setUser("tray.pinned", std::move(pinned));
    cfg_->setUser("tray.hidden", std::move(hidden));
    cfg_->setUser("tray.apps", std::move(apps));
}

// Windows 11 хранит выбор «показывать значок на панели задач» в HKCU\Control Panel\NotifyIconSettings\<id>:
// ExecutablePath (путь, начало которого может быть GUID известной папки) и IsPromoted = 1.
void TrayPins::readWindowsChoices() {
    windows_.clear();
    HKEY root;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, L"Control Panel\\NotifyIconSettings", 0, KEY_READ, &root) != ERROR_SUCCESS) return;
    wchar_t name[256];
    for (DWORD i = 0;; ++i) {
        DWORD len = 256;
        if (RegEnumKeyExW(root, i, name, &len, nullptr, nullptr, nullptr, nullptr) != ERROR_SUCCESS) break;
        wchar_t path[MAX_PATH * 2] = {};
        DWORD size = sizeof(path), promoted = 0, psize = sizeof(promoted);
        if (RegGetValueW(root, name, L"ExecutablePath", RRF_RT_REG_SZ, nullptr, path, &size) != ERROR_SUCCESS) continue;
        RegGetValueW(root, name, L"IsPromoted", RRF_RT_REG_DWORD, nullptr, &promoted, &psize);
        std::wstring exe = path;
        if (!exe.empty() && exe[0] == L'{') {
            size_t close = exe.find(L'}');
            GUID id;
            PWSTR folder = nullptr;
            if (close != std::wstring::npos && SUCCEEDED(CLSIDFromString(exe.substr(0, close + 1).c_str(), &id)) &&
                SUCCEEDED(SHGetKnownFolderPath(id, 0, nullptr, &folder)))
                exe = std::wstring(folder) + exe.substr(close + 1);
            CoTaskMemFree(folder);
        }
        exe = lower(exe);
        // У приложения бывает несколько записей (старые версии) — закреплён, если закреплён хоть где-то
        windows_[exe] = windows_[exe] || promoted != 0;
    }
    RegCloseKey(root);
}

} // namespace tahoe
