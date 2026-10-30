// Проверки страниц без мыши: --dump-pages <файл> — все страницы и строки с текущими значениями (что видит пользователь),
// --verify-writes <файл> — запись настроек Windows и TahoeShell «туда и обратно»: прочитать → записать другое →
// прочитать снова (должно совпасть с записанным) → вернуть как было → прочитать (должно совпасть с исходным).
// Проверяются только обратимые настройки; разрешение экрана, сеть, пароли, учётные записи и пары Bluetooth не трогаются
#include "settings/PrefsApp.h"
#include "core/Log.h"

namespace tahoe::prefs {

namespace {

const char* kindName(Kind k) {
    static const char* names[] = {"Nav",    "Switch",    "Popup",    "Slider", "SliderPair", "Segmented", "Check", "Checks",
                                  "Radio",  "Button",    "Info",     "Text",   "Header",     "HeaderRow", "Swatches", "Tiles",
                                  "List",   "Stepper",   "Field",    "Status", "Progress",   "Buttons",  "Profile", "Custom"};
    const size_t i = (size_t)k;
    return i < std::size(names) ? names[i] : "?";
}

std::string valueOf(const Row& r) {
    char buf[64];
    switch (r.kind) {
    case Kind::Switch:
    case Kind::HeaderRow:
    case Kind::Check:
        return r.get ? (r.get() ? "on" : "off") : "-";
    case Kind::Popup:
    case Kind::Segmented:
    case Kind::Radio:
    case Kind::Tiles:
    case Kind::Swatches:
    case Kind::List: {
        if (!r.choice) return "-";
        const std::string cur = r.choice();
        for (const Option& o : r.options)
            if (o.key == cur) return cur + " (" + narrow(o.title) + ")";
        return cur + " (нет в списке)";
    }
    case Kind::Slider:
    case Kind::Stepper:
        if (!r.number) return "-";
        snprintf(buf, sizeof(buf), "%.3f", r.number());
        return buf;
    case Kind::SliderPair:
        snprintf(buf, sizeof(buf), "%.3f / %.3f", r.number ? r.number() : 0.0, r.number2 ? r.number2() : 0.0);
        return buf;
    case Kind::Checks: {
        std::string s;
        for (size_t i = 0; i < r.checksGet.size(); ++i) s += (r.checksGet[i] && r.checksGet[i]() ? "1" : "0");
        return s;
    }
    case Kind::Field: return r.text ? narrow(r.text()) : "-";
    default: return narrow(r.value);
    }
}

bool settable(const Row& r) {
    switch (r.kind) {
    case Kind::Switch:
    case Kind::HeaderRow:
    case Kind::Check: return (bool)r.set;
    case Kind::Popup:
    case Kind::Segmented:
    case Kind::Radio:
    case Kind::Tiles:
    case Kind::Swatches:
    case Kind::List: return (bool)r.choose;
    case Kind::Slider:
    case Kind::Stepper:
    case Kind::SliderPair: return (bool)r.setNumber;
    case Kind::Checks: return !r.checksSet.empty();
    case Kind::Field: return (bool)r.setText;
    default: return false;
    }
}

} // namespace

void PrefsApp::dumpPages(const std::wstring& path) {
    std::string out;
    for (const auto& [id, fn] : reg_.pages) {
        Page p = build(id);
        out += "== " + id + " — " + narrow(p.title) + (p.subtitle.empty() ? "" : " / " + narrow(p.subtitle)) + "\n";
        for (const Group& g : p.groups) {
            if (!g.title.empty()) out += "  [" + narrow(g.title) + "]\n";
            for (const Row& r : g.rows) {
                out += "    " + std::string(kindName(r.kind)) + " " + r.id + " «" + narrow(r.title) + "»";
                const std::string v = valueOf(r);
                if (!v.empty()) out += " = " + v;
                if (settable(r)) out += " ✎";
                if (!r.enabled) out += " (недоступно)";
                if (r.kind == Kind::Nav && !r.target.empty()) out += " → " + r.target;
                // Заглушки: выглядит нажимаемым, но ничего не делает
                // (строка пользователя — кнопка «ⓘ»; «Часы» — без флажка, с кнопкой справа; заголовок без переключателя — подпись)
                const bool dead = (r.kind == Kind::Nav && r.target.empty() && !r.action && !r.infoAction) ||
                                  (r.kind == Kind::Button && !r.action) ||
                                  (r.kind == Kind::Status && !r.action && !r.value.empty()) || // без кнопки — просто состояние
                                  ((r.kind == Kind::Switch || (r.kind == Kind::Check && !r.checkHidden)) && !r.set) ||
                                  (r.kind == Kind::Check && r.checkHidden && !r.action) ||
                                  (r.kind == Kind::HeaderRow && r.get && !r.set) ||
                                  ((r.kind == Kind::Popup || r.kind == Kind::Segmented || r.kind == Kind::Radio || r.kind == Kind::Tiles ||
                                    r.kind == Kind::Buttons) && !r.choose) ||
                                  ((r.kind == Kind::Slider || r.kind == Kind::Stepper || r.kind == Kind::SliderPair) && !r.setNumber);
                if (dead && r.enabled) out += " ⚠ нет действия";
                if (!r.link.empty() && !r.linkAction) out += " ⚠ ссылка без действия";
                if ((r.info || !r.accessory.empty()) && !r.infoAction) out += " ⚠ ⓘ без действия";
                out += "\n";
            }
        }
        for (const FooterButton& b : p.buttons)
            out += "    [кнопка] «" + narrow(b.title) + "»" + (!b.action && b.menu.empty() ? " ⚠ нет действия" : "") + "\n";
    }
    writeFileUtf8(path, out);
    TLOG("settings: pages dumped to %s", narrow(path).c_str());
}

namespace {

// Сырая копия значений реестра — для строк, у которых «вернуть через ту же строку» не возвращает Windows как было:
// «Оформление» (Автоматически не трогает тему Windows), цвет акцента и выделения, звук предупреждения (путь пишется
// раскрытым), полосы прокрутки, переключение раскладки, заставка
struct RegValue {
    HKEY root;
    std::wstring key, name;
    bool existed = false;
    DWORD type = 0;
    std::vector<BYTE> data;
};

RegValue saveReg(HKEY root, const std::wstring& key, const std::wstring& name) {
    RegValue v{root, key, name};
    HKEY k = nullptr;
    if (RegOpenKeyExW(root, key.c_str(), 0, KEY_QUERY_VALUE, &k) != ERROR_SUCCESS) return v;
    DWORD size = 0;
    if (RegQueryValueExW(k, name.empty() ? nullptr : name.c_str(), nullptr, &v.type, nullptr, &size) == ERROR_SUCCESS) {
        v.data.resize(size);
        if (RegQueryValueExW(k, name.empty() ? nullptr : name.c_str(), nullptr, &v.type, v.data.data(), &size) == ERROR_SUCCESS) {
            v.existed = true;
            v.data.resize(size);
        }
    }
    RegCloseKey(k);
    return v;
}

void restoreReg(const RegValue& v) {
    HKEY k = nullptr;
    if (RegCreateKeyExW(v.root, v.key.c_str(), 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    const wchar_t* n = v.name.empty() ? nullptr : v.name.c_str();
    if (v.existed) RegSetValueExW(k, n, 0, v.type, v.data.data(), (DWORD)v.data.size());
    else RegDeleteValueW(k, n);
    RegCloseKey(k);
}

std::vector<RegValue> backupFor(const std::string& row) {
    const HKEY cu = HKEY_CURRENT_USER;
    const std::wstring pers = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";
    const std::wstring accent = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Accent";
    const std::wstring dwm = L"Software\\Microsoft\\Windows\\DWM";
    std::vector<RegValue> out;
    if (row == "appearance.mode")
        out = {saveReg(cu, pers, L"AppsUseLightTheme"), saveReg(cu, pers, L"SystemUsesLightTheme")};
    else if (row == "appearance.accent")
        out = {saveReg(cu, L"Control Panel\\Desktop", L"AutoColorization"), saveReg(cu, accent, L"AccentPalette"),
               saveReg(cu, accent, L"AccentColorMenu"), saveReg(cu, accent, L"StartColorMenu"), saveReg(cu, dwm, L"AccentColor"),
               saveReg(cu, dwm, L"ColorizationColor"), saveReg(cu, dwm, L"ColorizationAfterglow")};
    else if (row == "appearance.highlight")
        out = {saveReg(cu, L"Control Panel\\Colors", L"Hilight")};
    else if (row == "appearance.scrollbars")
        out = {saveReg(cu, L"Control Panel\\Accessibility", L"DynamicScrollbars")};
    else if (row == "sound.alert")
        out = {saveReg(cu, L"AppEvents\\Schemes\\Apps\\.Default\\.Default\\.Current", L"")};
    else if (row == "kb.switch")
        out = {saveReg(cu, L"Keyboard Layout\\Toggle", L"Hotkey"), saveReg(cu, L"Keyboard Layout\\Toggle", L"Language Hotkey"),
               saveReg(cu, L"Keyboard Layout\\Toggle", L"Layout Hotkey")};
    else if (row == "snap" || row == "snap.flyout" || row == "snap.bar" || row == "snap.assist")
        out = {saveReg(cu, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced", L"SnapAssist"),
               saveReg(cu, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced", L"EnableSnapAssistFlyout"),
               saveReg(cu, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced", L"EnableSnapBar"),
               saveReg(cu, L"Control Panel\\Desktop", L"WindowArrangementActive")};
    else if (row == "mc.switch")
        out = {saveReg(cu, L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced", L"VirtualDesktopAltTabFilter")};
    else if (row == "pw.away")
        out = {saveReg(cu, L"Control Panel\\Desktop", L"DelayLockInterval")};
    else if (row == "saver.list" || row == "lock.saver" || row == "lock.password")
        out = {saveReg(cu, L"Control Panel\\Desktop", L"SCRNSAVE.EXE"), saveReg(cu, L"Control Panel\\Desktop", L"ScreenSaveActive"),
               saveReg(cu, L"Control Panel\\Desktop", L"ScreenSaveTimeOut"), saveReg(cu, L"Control Panel\\Desktop", L"ScreenSaverIsSecure")};
    return out;
}

// Найти строку на странице (страница строится заново — значения читаются из системы)
bool findRow(const Page& p, const std::string& rowId, Row& out) {
    for (const Group& g : p.groups)
        for (const Row& r : g.rows)
            if (r.id == rowId) {
                out = r;
                return true;
            }
    return false;
}

} // namespace

void PrefsApp::verifyWrites(const std::wstring& path) {
    std::string log;
    int pass = 0, fail = 0, skipped = 0;
    auto note = [&](const std::string& s) {
        log += s + "\n";
        TLOG("verify: %s", s.c_str());
    };
    // Что проверяем: страница, строка. Значение для записи выбирается само — «соседнее» с текущим
    struct Item {
        const char* page;
        const char* row;
    };
    // Состав — из --dump-pages: только обратимые настройки, без сети, разрешения, паролей, учётных записей и Bluetooth
    static const Item items[] = {
#include "settings/PrefsVerifyList.inc"
    };
    // user.json целиком — как был: в конце возвращается байт в байт (настройки TahoeShell)
    bool hadUser = false;
    const std::string userJson = readFileUtf8(Config::userPath(), &hadUser);
    for (const Item& it : items) {
        Row r;
        if (!findRow(build(it.page), it.row, r)) {
            note(std::string("SKIP  ") + it.page + " / " + it.row + ": строки нет на этом компьютере");
            ++skipped;
            continue;
        }
        if (!r.enabled || !settable(r)) {
            note(std::string("SKIP  ") + it.page + " / " + it.row + ": недоступна или только для чтения");
            ++skipped;
            continue;
        }
        const std::string before = valueOf(r);
        const std::vector<RegValue> backup = backupFor(it.row);
        const COLORREF hilight = GetSysColor(COLOR_HIGHLIGHT);
        // Форматы региона (24 часа, первый день недели, система мер) — через API региона, как было до проверки
        std::vector<std::pair<LCTYPE, std::wstring>> locale;
        const std::string rowId = it.row;
        if (rowId == "time.24" || rowId == "weekstart" || rowId == "measure")
            for (LCTYPE t : {LOCALE_SSHORTTIME, LOCALE_STIMEFORMAT, LOCALE_IFIRSTDAYOFWEEK, LOCALE_IMEASURE}) {
                wchar_t buf[128] = {};
                if (GetLocaleInfoEx(LOCALE_NAME_USER_DEFAULT, t, buf, (int)std::size(buf)) > 0) locale.push_back({t, buf});
            }
        std::string wrote;
        std::function<void()> restore;
        // Записать «другое» значение
        switch (r.kind) {
        case Kind::Switch:
        case Kind::HeaderRow:
        case Kind::Check: {
            const bool v = r.get();
            r.set(!v);
            wrote = !v ? "on" : "off";
            restore = [r, v] { r.set(v); };
            break;
        }
        case Kind::Popup:
        case Kind::Segmented:
        case Kind::Radio:
        case Kind::Tiles:
        case Kind::Swatches:
        case Kind::List: {
            const std::string cur = r.choice();
            const Option* other = nullptr;
            for (const Option& o : r.options)
                if (o.key != cur && o.enabled && !o.key.empty()) {
                    other = &o;
                    break;
                }
            if (!other) {
                note(std::string("SKIP  ") + it.page + " / " + it.row + ": нет другого варианта");
                ++skipped;
                continue;
            }
            r.choose(other->key);
            wrote = other->key;
            restore = [r, cur] { r.choose(cur); };
            break;
        }
        case Kind::Slider:
        case Kind::Stepper: {
            const double v = r.number();
            double nv = v + (r.max - r.min) * 0.2;
            if (r.step > 0) nv = v + std::max(r.step, std::round((r.max - r.min) * 0.2 / r.step) * r.step);
            if (nv > r.max) nv = v - (nv - v);
            nv = std::clamp(nv, std::min(r.min, r.max), std::max(r.min, r.max));
            r.setNumber(nv, true);
            char buf[32];
            snprintf(buf, sizeof(buf), "%.3f", nv);
            wrote = buf;
            restore = [r, v] { r.setNumber(v, true); };
            break;
        }
        case Kind::SliderPair: {
            // Два ползунка рядом (частота и задержка автоповтора): оба сдвигаются на 20 % и оба возвращаются
            if (!r.number2 || !r.setNumber2) {
                note(std::string("SKIP  ") + it.page + " / " + it.row + ": такой элемент не проверяется");
                ++skipped;
                continue;
            }
            auto shift = [](double v, double mn, double mx) {
                double nv = v + (mx - mn) * 0.2;
                if (nv > std::max(mn, mx)) nv = v - (mx - mn) * 0.2;
                return std::clamp(nv, std::min(mn, mx), std::max(mn, mx));
            };
            const double v1 = r.number(), v2 = r.number2();
            const double n1 = shift(v1, r.min, r.max), n2 = shift(v2, r.min2, r.max2);
            r.setNumber(n1, true);
            r.setNumber2(n2, true);
            char buf[64];
            snprintf(buf, sizeof(buf), "%.3f / %.3f", n1, n2);
            wrote = buf;
            restore = [r, v1, v2] {
                r.setNumber(v1, true);
                r.setNumber2(v2, true);
            };
            break;
        }
        case Kind::Checks: {
            const bool v = r.checksGet[0]();
            r.checksSet[0](!v);
            wrote = "первый флажок " + std::string(!v ? "1" : "0");
            restore = [r, v] { r.checksSet[0](v); };
            break;
        }
        default:
            note(std::string("SKIP  ") + it.page + " / " + it.row + ": такой элемент не проверяется");
            ++skipped;
            continue;
        }
        Sleep(150); // система применяет (SPI рассылает WM_SETTINGCHANGE, Core Audio — асинхронно)
        Row r2;
        findRow(build(it.page), it.row, r2);
        const std::string after = valueOf(r2);
        restore();
        // То, что строка не возвращает сама, — байт в байт, как было, и сообщить программам
        for (const RegValue& v : backup) restoreReg(v);
        for (const auto& [t, v] : locale) SetLocaleInfoW(LOCALE_USER_DEFAULT, t, v.c_str());
        if (!locale.empty()) {
            DWORD_PTR res = 0;
            SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"intl", SMTO_ABORTIFHUNG, 1000, &res);
        }
        if (!backup.empty()) {
            if (std::string(it.row) == "appearance.highlight") {
                const int elem = COLOR_HIGHLIGHT;
                SetSysColors(1, &elem, &hilight);
            }
            DWORD_PTR res = 0;
            SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, (LPARAM)L"ImmersiveColorSet", SMTO_ABORTIFHUNG, 1000, &res);
            SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, 0, SMTO_ABORTIFHUNG, 1000, &res);
        }
        Sleep(150);
        Row r3;
        findRow(build(it.page), it.row, r3);
        const std::string back = valueOf(r3);
        const bool changed = after != before;
        const bool restored = back == before;
        const bool ok = changed && restored;
        (ok ? pass : fail)++;
        note(std::string(ok ? "PASS  " : "FAIL  ") + it.page + " / " + it.row + " «" + narrow(r.title) + "»: было " + before + ", записали " +
             wrote + ", прочитали " + after + ", вернули — " + back + (changed ? "" : "  [запись не изменила значение]") +
             (restored ? "" : "  [НЕ ВЕРНУЛОСЬ]"));
    }
    if (hadUser) writeFileUtf8(Config::userPath(), userJson);
    else DeleteFileW(Config::userPath().c_str());
    userChanged();
    char sum[128];
    snprintf(sum, sizeof(sum), "verify writes: %d passed, %d failed, %d skipped", pass, fail, skipped);
    note(sum);
    writeFileUtf8(path, log);
}

} // namespace tahoe::prefs
