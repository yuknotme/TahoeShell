// Учётная запись (карточка вверху боковой панели), «Конфиденциальность и безопасность», «Пароль для входа»,
// «Пользователи и группы», «Учетные записи интернета», OneDrive (вместо iCloud) — [M] s2 (аккаунт), остальное [≈]
#include "core/Log.h"
#include "platform/AppIdentity.h"
#include "settings/PrefsBuild.h"
#include "settings/WinSettings.h"

#include <lm.h>
#include <wscapi.h>

namespace tahoe::prefs {

using namespace b;

namespace {

constexpr wchar_t kConsent[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\CapabilityAccessManager\\ConsentStore";

struct Capability {
    const char* id;
    const wchar_t* key;
    const wchar_t* title;
    const char* symbol;
    Color tint;
    const wchar_t* what;
};

const Capability kCaps[] = {
    {"location", L"location", L"Службы геолокации", "location.fill", {0.0f, 0.48f, 1.0f, 1}, L"определять ваше местоположение"},
    {"camera", L"webcam", L"Камера", "camera.fill", {0.56f, 0.56f, 0.58f, 1}, L"пользоваться камерой"},
    {"microphone", L"microphone", L"Микрофон", "mic.fill", {1.0f, 0.58f, 0.0f, 1}, L"пользоваться микрофоном"},
    {"contacts", L"contacts", L"Контакты", "person.crop.circle.fill", {0.56f, 0.56f, 0.58f, 1}, L"читать ваши контакты"},
    {"calendars", L"appointments", L"Календари", "calendar", {1.0f, 0.23f, 0.19f, 1}, L"читать ваш календарь"},
    {"pictures", L"picturesLibrary", L"Фото", "photo.fill", {0.2f, 0.68f, 0.9f, 1}, L"открывать папку «Изображения»"},
    {"documents", L"documentsLibrary", L"Документы", "doc.fill", {0.0f, 0.48f, 1.0f, 1}, L"открывать папку «Документы»"},
    {"files", L"broadFileSystemAccess", L"Файлы и папки", "folder.fill", {0.0f, 0.48f, 1.0f, 1}, L"открывать все файлы"},
    {"screenshots", L"graphicsCaptureProgrammatic", L"Запись экрана", "rectangle.dashed.badge.record", {1.0f, 0.23f, 0.19f, 1}, L"записывать экран"},
};

bool consentAllowed(const std::wstring& key) {
    return toLower(win::regString(HKEY_CURRENT_USER, key.c_str(), L"Value", L"Allow")) != L"deny";
}

void setConsent(const std::wstring& key, bool allow) { win::setRegString(HKEY_CURRENT_USER, key.c_str(), L"Value", allow ? L"Allow" : L"Deny"); }

// Состояние защиты из Центра безопасности Windows (WSC): антивирус и брандмауэр
std::wstring wscState(WSC_SECURITY_PROVIDER p) {
    WSC_SECURITY_PROVIDER_HEALTH h = WSC_SECURITY_PROVIDER_HEALTH_POOR;
    if (FAILED(WscGetSecurityProviderHealth(p, &h))) return L"Нет данных";
    switch (h) {
    case WSC_SECURITY_PROVIDER_HEALTH_GOOD: return L"Включено";
    case WSC_SECURITY_PROVIDER_HEALTH_NOTMONITORED: return L"Не отслеживается";
    case WSC_SECURITY_PROVIDER_HEALTH_SNOOZE: return L"Приостановлено";
    default: return L"Требует внимания";
    }
}

std::wstring bitlockerState() {
    // Свойство оболочки System.Volume.BitLockerProtection: читается без прав администратора
    ComPtr<IShellItem2> item;
    if (FAILED(SHCreateItemFromParsingName(L"C:\\", nullptr, IID_PPV_ARGS(&item)))) return L"Нет данных";
    PROPERTYKEY key;
    if (FAILED(PSGetPropertyKeyFromName(L"System.Volume.BitLockerProtection", &key))) return L"Нет данных";
    PROPVARIANT v;
    PropVariantInit(&v);
    std::wstring s = L"Выключено";
    if (SUCCEEDED(item->GetProperty(key, &v))) {
        const int n = v.vt == VT_I4 ? v.lVal : v.vt == VT_UI4 ? (int)v.ulVal : 0;
        // 1 — включено, 3 — шифруется, 2 — выключено, 5 — приостановлено, 6 — включено (не зашифровано)
        s = n == 1 || n == 6 ? L"Включено" : n == 3 ? L"Шифрование…" : n == 5 ? L"Приостановлено" : L"Выключено";
    }
    PropVariantClear(&v);
    return s;
}

struct User {
    std::wstring name, full;
    bool admin = false, disabled = false, current = false;
};

std::vector<User> localUsers() {
    std::vector<User> out;
    wchar_t me[256] = {};
    DWORD meLen = 256;
    GetUserNameW(me, &meLen);
    LPBYTE buf = nullptr;
    DWORD read = 0, total = 0;
    if (NetUserEnum(nullptr, 2, FILTER_NORMAL_ACCOUNT, &buf, MAX_PREFERRED_LENGTH, &read, &total, nullptr) == NERR_Success && buf) {
        auto* u = reinterpret_cast<USER_INFO_2*>(buf);
        for (DWORD i = 0; i < read; ++i) {
            User x;
            x.name = u[i].usri2_name;
            x.full = u[i].usri2_full_name ? u[i].usri2_full_name : L"";
            x.admin = u[i].usri2_priv == USER_PRIV_ADMIN;
            x.disabled = (u[i].usri2_flags & UF_ACCOUNTDISABLE) != 0;
            x.current = _wcsicmp(x.name.c_str(), me) == 0;
            out.push_back(x);
        }
        NetApiBufferFree(buf);
    }
    return out;
}

} // namespace

namespace {
// Инициалы для монограммы: первые буквы первого и последнего слова имени (как у Mac)
std::wstring initials(const std::wstring& name) {
    std::vector<std::wstring> words;
    std::wstring cur;
    for (wchar_t ch : name) {
        if (iswspace(ch) || ch == L'.' || ch == L'_') {
            if (!cur.empty()) words.push_back(cur), cur.clear();
        } else {
            cur += ch;
        }
    }
    if (!cur.empty()) words.push_back(cur);
    std::wstring out;
    if (!words.empty()) out += (wchar_t)towupper(words.front()[0]);
    if (words.size() > 1) out += (wchar_t)towupper(words.back()[0]);
    return out;
}
} // namespace

void registerPeoplePanes(Registry& r) {
    // ───────────── Учётная запись [M] s2 «Аккаунт Apple» ─────────────
    r.page("account", [](const Ctx& c) {
        Page p;
        const std::wstring name = win::userName();
        const std::wstring email = win::userEmail();
        // [M] s2: в панели инструментов — «Аккаунт Apple» (одной строкой, всегда); шапка — аватар 100, имя, почта
        p.title = email.empty() ? L"Локальная учётная запись" : L"Учётная запись Microsoft";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:yourinfo";
        Row hdr;
        hdr.kind = Kind::Profile;
        hdr.id = "acc.header";
        hdr.title = name.empty() ? L"Пользователь" : name;
        hdr.value = email.empty() ? (win::isAdmin() ? L"Администратор" : L"Стандартная учётная запись") : email;
        hdr.icon.type = Icon::Type::Avatar;
        hdr.icon.image = win::userPicture();
        hdr.icon.text = initials(name);
        hdr.keywords = {"учётная запись", "аккаунт", "пользователь"};
        p.groups.push_back(group({hdr}));
        p.groups.back().plain = true;
        // [M] s2: «Личная информация», «Вход и безопасность», «Оплата и доставка» | «iCloud», «Семья», «Контент и покупки»;
        // строки 42
        Group g1 = group({action("acc.info", L"Личная информация", icon("person.text.rectangle", tint::gray, 0.58f),
                                 [c] { c.openWindows(L"ms-settings:yourinfo"); }),
                          nav("acc.signin", L"Вход и безопасность", icon("lock.shield.fill", tint::gray, 0.6f), "password"),
                          action("acc.pay", L"Оплата и доставка", icon("creditcard", tint::gray, 0.56f),
                                 [c] { c.open(L"https://account.microsoft.com/billing/payments"); })});
        g1.rowHeight = 42;
        p.groups.push_back(std::move(g1));
        Group g2 = group({nav("acc.onedrive", L"OneDrive", Icon::sym("cloud.fill", tint::white, Color{0.0f, 0.47f, 0.84f, 1}, 0.6f), "onedrive"),
                          action("acc.family", L"Семья", icon("person.2.fill", tint::blue, 0.56f), [c] { c.openWindows(L"ms-settings:family-group"); }),
                          action("acc.store", L"Контент и покупки", icon("bag.fill", tint::blue, 0.6f),
                                 [c] { c.open(L"https://account.microsoft.com/services"); })});
        g2.rowHeight = 42;
        p.groups.push_back(std::move(g2));
        Row pc = nav("acc.device", win::computerName(), icon("desktopcomputer", tint::gray, 0.58f), "general/about");
        pc.subtitle = L"Этот компьютер — " + win::modelName();
        p.groups.push_back(group({pc}, L"Устройства"));
        p.buttons.push_back(footer(L"Выйти…", [c] {
            c.alert(L"Завершить сеанс?", L"Все программы будут закрыты. Несохранённые данные могут быть потеряны.",
                    {{L"Отменить", {}, false, true}, {L"Выйти", [] { ExitWindowsEx(EWX_LOGOFF, SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_FLAG_PLANNED); }, true}});
        }));
        return p;
    });

    // ───────────── Конфиденциальность и безопасность ─────────────
    r.page("privacy", [](const Ctx& c) {
        Page p;
        p.title = L"Конфиденциальность и безопасность";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:privacy";
        std::vector<Row> rows;
        for (const Capability& cap : kCaps) {
            const std::wstring key = std::wstring(kConsent) + L"\\" + cap.key;
            if (!win::regExists(HKEY_CURRENT_USER, key.c_str()) && !win::regExists(HKEY_LOCAL_MACHINE, key.c_str())) continue;
            Row row = nav(std::string("priv.") + cap.id, cap.title, icon(cap.symbol, cap.tint, 0.58f), std::string("privacy/cap:") + cap.id);
            row.value = consentAllowed(key) ? L"" : L"Выкл.";
            rows.push_back(row);
        }
        p.groups.push_back(group(rows, L"Конфиденциальность"));
        // Безопасность: Защитник, брандмауэр, BitLocker, безопасная загрузка, контроль учётных записей (как FileVault и Gatekeeper)
        const bool secureBoot =
            win::regDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\SecureBoot\\State", L"UEFISecureBootEnabled", 0) != 0;
        const DWORD uac = win::regDword(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System", L"ConsentPromptBehaviorAdmin", 5);
        const bool uacOn = win::regDword(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System", L"EnableLUA", 1) != 0;
        Row av = action("sec.av", L"Защита от вирусов и угроз", icon("checkmark.shield.fill", tint::green, 0.58f), [c] { c.open(L"windowsdefender://threat"); },
                        wscState(WSC_SECURITY_PROVIDER_ANTIVIRUS));
        Row fw = action("sec.fw", L"Брандмауэр", icon("flame.fill", tint::orange, 0.58f), [c] { c.navigate("network/firewall"); },
                        wscState(WSC_SECURITY_PROVIDER_FIREWALL));
        Row bl = action("sec.bitlocker", L"Шифрование диска BitLocker", icon("lock.fill", tint::gray, 0.58f),
                        [c] { c.open(L"control.exe", L"/name Microsoft.BitLockerDriveEncryption"); }, bitlockerState());
        Row sb = info("sec.secureboot", L"Безопасная загрузка", secureBoot ? L"Включена" : L"Выключена");
        Row ua = info("sec.uac", L"Контроль учётных записей", !uacOn ? L"Выключен" : uac == 0 ? L"Не уведомлять" : uac == 2 ? L"Всегда уведомлять" : L"Уведомлять");
        p.groups.push_back(group({av, fw, bl, sb, ua}, L"Безопасность"));
        p.buttons.push_back(footer(L"Безопасность Windows…", [c] { c.open(L"windowsdefender:"); }));
        return p;
    });
    r.page("privacy/cap", [](const Ctx& c) {
        const std::string id = c.param();
        const Capability* cap = nullptr;
        for (const Capability& k : kCaps)
            if (id == k.id) cap = &k;
        Page p;
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:privacy";
        if (!cap) return p;
        p.title = cap->title;
        const std::wstring key = std::wstring(kConsent) + L"\\" + cap->key;
        const bool deviceDenied = toLower(win::regString(HKEY_LOCAL_MACHINE, key.c_str(), L"Value", L"Allow")) == L"deny";
        Row master = toggle("cap.master", cap->title, [key] { return consentAllowed(key); }, [key](bool on) { setConsent(key, on); },
                            std::wstring(L"Разрешить приложениям ") + cap->what + L".");
        master.icon = icon(cap->symbol, cap->tint, 0.58f);
        if (deviceDenied) {
            master.enabled = false;
            master.desc = L"Доступ выключен для всего компьютера администратором.";
        }
        p.groups.push_back(group({master}));
        // Приложения: упакованные (подразделы) и классические (NonPackaged)
        std::vector<Row> apps;
        auto addApps = [&](const std::wstring& base, bool packaged) {
            for (const std::wstring& sub : win::regSubkeys(HKEY_CURRENT_USER, base.c_str())) {
                if (sub == L"NonPackaged") continue;
                const std::wstring k = base + L"\\" + sub;
                std::wstring title = packaged ? displayNameForAumid(sub.substr(0, sub.find(L'_')) + L"!App") : L"";
                if (title.empty()) {
                    std::wstring s = sub;
                    for (wchar_t& ch : s)
                        if (ch == L'#') ch = L'\\';
                    title = packaged ? sub.substr(0, sub.find(L'_')) : displayNameForExe(s);
                    if (title.empty()) title = s.substr(s.find_last_of(L'\\') + 1);
                }
                Row row = toggle("cap.app." + narrow(sub), title, [k] { return consentAllowed(k); }, [k](bool on) { setConsent(k, on); });
                if (!packaged) {
                    std::wstring exe = sub;
                    for (wchar_t& ch : exe)
                        if (ch == L'#') ch = L'\\';
                    row.icon = Icon::img(exe);
                    const ULONGLONG used = 0;
                    (void)used;
                }
                row.enabled = consentAllowed(key) && !deviceDenied;
                apps.push_back(row);
            }
        };
        addApps(key, true);
        addApps(key + L"\\NonPackaged", false);
        std::sort(apps.begin(), apps.end(), [](const Row& a, const Row& b) { return _wcsicmp(a.title.c_str(), b.title.c_str()) < 0; });
        if (!apps.empty()) p.groups.push_back(group(apps, L"Приложения", std::wstring(L"Приложения, которые запрашивали доступ: ") + cap->what + L"."));
        return p;
    }, "privacy");

    // ───────────── Пароль для входа ─────────────
    r.page("password", [](const Ctx& c) {
        Page p;
        p.title = L"Пароль для входа";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:signinoptions";
        p.groups.push_back(group({button("pw.change", L"Пароль для входа", L"Изменить…", [c] { c.openWindows(L"ms-settings:signinoptions"); },
                                         L"Пароль меняют в «Параметрах Windows» или сочетанием Ctrl+Alt+Del → «Изменить пароль».")}));
        p.groups.push_back(group({button("pw.hello", L"Windows Hello", L"Настроить…", [c] { c.openWindows(L"ms-settings:signinoptions"); },
                                         L"Вход по лицу, отпечатку пальца или ПИН-коду.")}));
        const wchar_t* desk = L"Control Panel\\Desktop";
        p.groups.push_back(group({popup("pw.away", L"Требовать вход, если вы отошли",
                                        {opt("0", L"Каждый раз"), opt("60", L"Через 1 мин"), opt("180", L"Через 3 мин"), opt("300", L"Через 5 мин"),
                                         opt("900", L"Через 15 мин"), opt("4294967295", L"Никогда")},
                                        [desk] { return std::to_string(win::regDword(HKEY_CURRENT_USER, desk, L"DelayLockInterval", 0)); },
                                        [desk](const std::string& v) { win::setRegDword(HKEY_CURRENT_USER, desk, L"DelayLockInterval", (DWORD)std::stoul(v)); }),
                                  toggle("pw.dynamic", L"Динамическая блокировка",
                                         [] { return win::regDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon", L"EnableGoodbye", 0) != 0; },
                                         [](bool on) { win::setRegDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon", L"EnableGoodbye", on ? 1 : 0); },
                                         L"Компьютер блокируется, когда сопряжённый по Bluetooth телефон уходит из зоны действия.")}));
        return p;
    });

    // ───────────── Пользователи и группы ─────────────
    r.page("users", [](const Ctx& c) {
        Page p;
        p.title = L"Пользователи и группы";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:otherusers";
        std::vector<Row> rows;
        for (const User& u : localUsers()) {
            if (u.disabled && !u.current) continue;
            Row row = info("user." + narrow(u.name), u.full.empty() ? u.name : u.full, u.admin ? L"Администратор" : L"Стандартная");
            row.icon = u.current ? Icon{Icon::Type::Avatar, "", {}, {}, win::userPicture(), initials(win::userName())}
                                 : icon("person.fill", tint::gray, 0.6f);
            if (u.current) row.subtitle = L"Вы";
            rows.push_back(row);
        }
        p.groups.push_back(group(rows));
        p.buttons.push_back(footer(L"Добавить пользователя…", [c] { c.openWindows(L"ms-settings:otherusers"); }));
        return p;
    });

    // ───────────── Учетные записи интернета ─────────────
    r.page("internet", [](const Ctx& c) {
        Page p;
        p.title = L"Учетные записи интернета";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:emailandaccounts";
        p.groups.push_back(group({text("inet.note",
                                       L"Учётные записи почты, календарей и контактов Windows хранит сама и не даёт другим программам их менять.",
                                       L"Открыть в Параметрах Windows…", [c] { c.openWindows(L"ms-settings:emailandaccounts"); })}));
        return p;
    });

    // ───────────── OneDrive (вместо iCloud) ─────────────
    r.page("onedrive", [](const Ctx& c) {
        Page p;
        p.title = L"OneDrive";
        p.toolbarTitleAlways = true;
        p.helpUri = L"https://support.microsoft.com/onedrive";
        const std::wstring email = win::regString(HKEY_CURRENT_USER, L"Software\\Microsoft\\OneDrive\\Accounts\\Personal", L"UserEmail");
        wchar_t folder[MAX_PATH] = {};
        GetEnvironmentVariableW(L"OneDrive", folder, MAX_PATH);
        Row hdr;
        hdr.kind = Kind::HeaderRow;
        hdr.id = "od.header";
        hdr.title = L"OneDrive";
        hdr.icon = Icon::sym("cloud.fill", tint::white, Color{0.0f, 0.47f, 0.84f, 1}, 0.6f);
        hdr.desc = email.empty() ? L"Вход в OneDrive не выполнен." : L"Файлы из папки OneDrive хранятся в облаке и доступны на всех ваших устройствах.";
        p.groups.push_back(group({hdr}));
        p.groups.push_back(group({info("od.account", L"Учётная запись", email.empty() ? L"—" : email), info("od.folder", L"Папка", folder[0] ? folder : L"—")}));
        p.groups.push_back(group({action("od.open", L"Открыть папку OneDrive", icon("folder.fill", tint::blue, 0.6f), [c, f = std::wstring(folder)] {
                                      if (!f.empty()) c.open(f);
                                  }),
                                  action("od.settings", L"Параметры OneDrive", icon("gearshape.fill", tint::gray, 0.6f),
                                         [c] { c.open(L"https://onedrive.live.com/"); })}));
        return p;
    });
}

} // namespace tahoe::prefs
