#include "platform/InputLanguage.h"

namespace tahoe::inputlang {
namespace {
std::wstring info(HKL layout, LCTYPE field) {
    const LANGID language = LOWORD((UINT_PTR)layout);
    wchar_t locale[LOCALE_NAME_MAX_LENGTH]{}, out[128]{};
    if (!language || !LCIDToLocaleName(MAKELCID(language, SORT_DEFAULT), locale, LOCALE_NAME_MAX_LENGTH, 0) ||
        !GetLocaleInfoEx(locale, field, out, (int)std::size(out))) return {};
    return out;
}
}

Target foreground() {
    HWND h = GetForegroundWindow();
    GUITHREADINFO g{sizeof(g)};
    if (h && GetGUIThreadInfo(0, &g) && g.hwndActive == h && g.hwndFocus) h = g.hwndFocus;
    const DWORD tid = h ? GetWindowThreadProcessId(h, nullptr) : 0;
    return {h, tid, tid ? GetKeyboardLayout(tid) : nullptr};
}

std::wstring languageCode(HKL layout) {
    std::wstring s = info(layout, LOCALE_SISO639LANGNAME);
    if (s.empty()) s = info(layout, LOCALE_SABBREVLANGNAME);
    if (s.empty()) return L"—";
    for (auto& ch : s)
        if (ch >= L'a' && ch <= L'z') ch -= L'a' - L'A';
    return s;
}

std::vector<Choice> installed() {
    const int n = GetKeyboardLayoutList(0, nullptr);
    if (n <= 0) return {};
    std::vector<HKL> ids(n);
    const int count = GetKeyboardLayoutList(n, ids.data());
    std::vector<Choice> out;
    for (int i = 0; i < count; ++i) {
        const HKL id = ids[i];
        std::wstring name = info(id, LOCALE_SNATIVEDISPLAYNAME);
        if (!name.empty()) CharUpperBuffW(name.data(), 1);
        out.push_back({id, languageCode(id), std::move(name)});
    }
    // Два английских ввода — US и GB. Варианты одного региона помечаем по порядку.
    const auto original = out;
    for (auto& choice : out) {
        auto same = [&](const Choice& x) { return x.label == choice.label; };
        if (std::count_if(original.begin(), original.end(), same) < 2) continue;
        const auto region = info(choice.layout, LOCALE_SISO3166CTRYNAME);
        int index = 0, total = 0;
        for (const auto& x : original)
            if (same(x) && info(x.layout, LOCALE_SISO3166CTRYNAME) == region) {
                ++total;
                if (x.layout == choice.layout) index = total;
            }
        if (!region.empty()) choice.label += L"·" + region;
        if (total > 1) choice.label += std::to_wstring(index);
    }
    return out;
}

std::wstring labelFor(HKL layout) {
    for (const auto& c : installed())
        if (c.layout == layout) return c.label;
    return languageCode(layout);
}

bool select(const Target& target, HKL layout) {
    // Только по выбору в меню. Не переносим фокус и не имитируем клавиатуру.
    if (!target.window || !target.thread || !layout ||
        GetWindowThreadProcessId(target.window, nullptr) != target.thread) return false;
    return PostMessageW(target.window, WM_INPUTLANGCHANGEREQUEST, 0, (LPARAM)layout) != FALSE;
}

} // namespace tahoe::inputlang
