#pragma once
#include "common.h"

namespace tahoe {
// ConsentStore хранит последний старт между запусками. Если программа упала и открылась заново,
// отсутствие LastUsedTimeStop от первого запуска не доказывает, что новый процесс использует устройство.
struct PrivacyProcess {
    std::wstring exe, package;
    DWORD pid = 0;
    ULONGLONG created = 0; // абсолютный FILETIME, как LastUsedTimeStart

    bool matches(const std::wstring& name, bool packaged, ULONGLONG start) const {
        if (!start || !pid || !created || created > start) return false;
        const std::wstring& expected = packaged ? package : exe;
        return !expected.empty() && _wcsicmp(expected.c_str(), name.c_str()) == 0;
    }
    static bool outstanding(ULONGLONG start, ULONGLONG stop) { return start != 0 && start > stop; }
};
} // namespace tahoe
