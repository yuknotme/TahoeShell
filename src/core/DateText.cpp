#include "core/DateText.h"
#include "core/Lang.h"

namespace tahoe {

std::wstring formatDate(const SYSTEMTIME& st, const std::wstring& format, const std::wstring& localeSetting) {
    const std::wstring locale = localeSetting == L"auto" ? std::wstring(lang::localeName()) : localeSetting;
    std::wstring fmt = format;
    // Русский сокращённый месяц (родительный падеж, как после числа) — по ICU, как у Mac: подставляем литералом
    if (locale.rfind(L"ru", 0) == 0 && st.wMonth >= 1 && st.wMonth <= 12) {
        static const wchar_t* kMonths[] = {L"янв.", L"февр.", L"мар.", L"апр.", L"мая", L"июн.",
                                           L"июл.", L"авг.", L"сент.", L"окт.", L"нояб.", L"дек."};
        for (size_t i = 0; (i = fmt.find(L"MMM", i)) != std::wstring::npos;) {
            if (fmt.compare(i, 4, L"MMMM") == 0) {
                i += 4;
                while (i < fmt.size() && fmt[i] == L'M') ++i;
                continue;
            }
            const std::wstring lit = std::wstring(L"'") + kMonths[st.wMonth - 1] + L"'";
            fmt.replace(i, 3, lit);
            i += lit.size();
        }
    }
    wchar_t out[128] = {};
    if (!GetDateFormatEx(locale.empty() ? LOCALE_NAME_USER_DEFAULT : locale.c_str(), 0, &st, fmt.c_str(), out, (int)std::size(out), nullptr))
        GetDateFormatEx(LOCALE_NAME_USER_DEFAULT, 0, &st, format.c_str(), out, (int)std::size(out), nullptr);
    return out;
}

std::wstring menuBarDateFormat(const std::wstring& format) {
    if (!lang::en()) return format;
    if (format == L"ddd, d MMM") return L"ddd MMM d";
    if (format == L"d MMM") return L"MMM d";
    return format;
}

} // namespace tahoe
