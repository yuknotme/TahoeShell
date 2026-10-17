#include "platform/Autostart.h"
#include "core/Log.h"

namespace tahoe {

namespace {
constexpr wchar_t kRunKey[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Run";
constexpr wchar_t kValue[] = L"TahoeShell";
}

bool autostartEnabled() {
    DWORD size = 0;
    return RegGetValueW(HKEY_CURRENT_USER, kRunKey, kValue, RRF_RT_REG_SZ, nullptr, nullptr, &size) == ERROR_SUCCESS;
}

bool setAutostart(bool enabled, const std::wstring& commandLine) {
    HKEY key;
    if (RegOpenKeyExW(HKEY_CURRENT_USER, kRunKey, 0, KEY_SET_VALUE, &key) != ERROR_SUCCESS) return false;
    LSTATUS r;
    if (enabled)
        r = RegSetValueExW(key, kValue, 0, REG_SZ, reinterpret_cast<const BYTE*>(commandLine.c_str()),
                           (DWORD)((commandLine.size() + 1) * sizeof(wchar_t)));
    else
        r = RegDeleteValueW(key, kValue);
    RegCloseKey(key);
    TLOG("autostart: %s -> %ld", enabled ? "on" : "off", r);
    return r == ERROR_SUCCESS || (!enabled && r == ERROR_FILE_NOT_FOUND);
}

} // namespace tahoe
