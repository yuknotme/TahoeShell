#include "ui/TrayPins.h"
#include "core/Log.h"
#include "platform/NotifyIconSettings.h"

namespace tahoe {

bool TrayPins::multiIconHost(const std::wstring& exePath) {
    size_t s = exePath.find_last_of(L'\\');
    const std::wstring name = s == std::wstring::npos ? exePath : exePath.substr(s + 1);
    return name == L"explorer.exe" || name == L"rundll32.exe" || name == L"svchost.exe" || name == L"dllhost.exe";
}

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
    TLOG("tray: %zu pinned/hidden icons, %zu apps, %zu windows choices", keys_.size(), exes_.size(), windowsIcons_.size());
}

bool TrayPins::decided(const TrayIcon& icon) const {
    return keys_.count(icon.key) || (!icon.exePath.empty() && !multiIconHost(icon.exePath) && exes_.count(icon.exePath));
}

bool TrayPins::isPinned(const TrayIcon& icon) const {
    if (auto it = keys_.find(icon.key); it != keys_.end()) return it->second;
    if (icon.exePath.empty()) return false;
    const bool byExe = !multiIconHost(icon.exePath);
    if (byExe)
        if (auto it = exes_.find(icon.exePath); it != exes_.end()) return it->second;
    if (auto it = windowsIcons_.find(icon.key); it != windowsIcons_.end()) return it->second;
    if (byExe)
        if (auto it = windowsExes_.find(icon.exePath); it != windowsExes_.end()) return it->second;
    return false;
}

void TrayPins::setPinned(const TrayIcon& icon, bool pinned) {
    if (icon.key.empty()) return;
    keys_[icon.key] = pinned;
    if (!icon.exePath.empty() && !multiIconHost(icon.exePath)) exes_[icon.exePath] = pinned;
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

// Windows 11 хранит выбор «показывать значок на панели задач» отдельно для каждого значка (NotifyIconSettings)
void TrayPins::readWindowsChoices() {
    windowsIcons_.clear();
    windowsExes_.clear();
    for (auto& [key, e] : readWindowsTrayIcons()) {
        windowsIcons_[key] = e.promoted;
        bool& exe = windowsExes_[trayKeyExe(key)];
        exe = exe || e.promoted;
    }
}

} // namespace tahoe
