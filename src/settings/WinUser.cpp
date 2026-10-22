#include "settings/WinSettings.h"
#include "core/Log.h"

#include <lm.h>
#include <mutex>
#include <thread>

#include <winrt/Windows.Foundation.h>
#include <winrt/Windows.Foundation.Collections.h>
#include <winrt/Windows.System.h>

namespace tahoe::win {

namespace {

// Имя, как его показывают «Параметры» Windows (у учётной записи Microsoft — имя из неё): WinRT Windows.System.User.
// Вызовы ждут ответа системы, поэтому — в отдельном потоке MTA (в потоке окон STA ждать нельзя — см. CLAUDE.md)
std::wstring winrtDisplayName() {
    std::wstring out;
    std::thread([&out] {
        try {
            winrt::init_apartment(winrt::apartment_type::multi_threaded);
            using namespace winrt::Windows::System;
            const auto users = User::FindAllAsync().get();
            for (const User& u : users) {
                std::wstring name = winrt::unbox_value_or<winrt::hstring>(u.GetPropertyAsync(KnownUserProperties::DisplayName()).get(), L"").c_str();
                if (name.empty()) {
                    const std::wstring first =
                        winrt::unbox_value_or<winrt::hstring>(u.GetPropertyAsync(KnownUserProperties::FirstName()).get(), L"").c_str();
                    const std::wstring last =
                        winrt::unbox_value_or<winrt::hstring>(u.GetPropertyAsync(KnownUserProperties::LastName()).get(), L"").c_str();
                    name = first + (first.empty() || last.empty() ? L"" : L" ") + last;
                }
                if (!name.empty()) {
                    out = name;
                    break;
                }
            }
        } catch (const winrt::hresult_error& e) {
            logLine("settings: user name (WinRT) failed 0x%08X", (unsigned)e.code());
        } catch (...) {
        }
        winrt::uninit_apartment();
    }).join();
    return out;
}

// Полное имя локальной учётной записи (lusrmgr → «Полное имя»)
std::wstring fullName() {
    wchar_t user[256];
    DWORD n = (DWORD)std::size(user);
    if (!GetUserNameW(user, &n)) return L"";
    USER_INFO_2* info = nullptr;
    std::wstring out;
    if (NetUserGetInfo(nullptr, user, 2, (LPBYTE*)&info) == NERR_Success && info) {
        if (info->usri2_full_name) out = info->usri2_full_name;
        NetApiBufferFree(info);
    }
    return out;
}

} // namespace

std::wstring userDisplayName() {
    static std::once_flag once;
    static std::wstring cached;
    std::call_once(once, [] {
        cached = winrtDisplayName();
        if (cached.empty()) cached = fullName();
        logLine("settings: user display name %s", cached.empty() ? "(none)" : "found");
    });
    return cached;
}

} // namespace tahoe::win
