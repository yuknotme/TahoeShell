#include "ui/TrayPins.h"
#include "core/Log.h"
#include "platform/AppIdentity.h"
#include "platform/NotifyIconSettings.h"

namespace tahoe {

namespace {
// [≈] Ключ значка — «exe|номер»; у программ на Squirrel (Discord) в пути папка версии, и после каждого обновления значок
// считался новым: выбор «в строке меню / скрыт» терялся, а в user.json копились записи 9266, 9267… Ключи — без версии
std::wstring stableTrayKey(const std::wstring& key) {
    const size_t bar = key.rfind(L'|');
    if (bar == std::wstring::npos) return key;
    return stableExeKey(key.substr(0, bar)) + key.substr(bar);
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
        // Записи прежних версий (с папкой версии в пути) — к ключу без версии; при расхождении — последняя по алфавиту
        // запись (у Squirrel это новая версия)
        bool moved = false;
        std::map<std::wstring, bool> keys, exes;
        for (auto& [k, on] : keys_) {
            const std::wstring s = stableTrayKey(k);
            moved |= s != k;
            keys[s] = on;
        }
        for (auto& [e, on] : exes_) {
            const std::wstring s = stableExeKey(e);
            moved |= s != e;
            exes[s] = on;
        }
        keys_.swap(keys);
        exes_.swap(exes);
        if (moved) save();
    }
    readWindowsChoices();
    TLOG("tray: %zu pinned/hidden icons, %zu apps, %zu windows choices", keys_.size(), exes_.size(), windowsIcons_.size());
}

bool TrayPins::decided(const TrayIcon& icon) const {
    return keys_.count(icon.key) || (!icon.exePath.empty() && !TrayHost::shellHost(icon.exePath) && exes_.count(stableExeKey(icon.exePath)));
}

bool TrayPins::isPinned(const TrayIcon& icon) const {
    if (auto it = keys_.find(icon.key); it != keys_.end()) return it->second;
    if (icon.exePath.empty()) return false;
    const bool byExe = !TrayHost::shellHost(icon.exePath);
    if (byExe)
        if (auto it = exes_.find(stableExeKey(icon.exePath)); it != exes_.end()) return it->second;
    if (auto it = windowsIcons_.find(icon.key); it != windowsIcons_.end()) return it->second;
    if (byExe)
        if (auto it = windowsExes_.find(stableExeKey(icon.exePath)); it != windowsExes_.end()) return it->second;
    return false;
}

void TrayPins::setPinned(const TrayIcon& icon, bool pinned) {
    if (icon.key.empty()) return;
    keys_[icon.key] = pinned;
    if (!icon.exePath.empty() && !TrayHost::shellHost(icon.exePath)) exes_[stableExeKey(icon.exePath)] = pinned;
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
        windowsIcons_[stableTrayKey(key)] = e.promoted;
        bool& exe = windowsExes_[stableExeKey(trayKeyExe(key))];
        exe = exe || e.promoted;
    }
}

} // namespace tahoe
