// Учётная запись (карточка вверху боковой панели), «Конфиденциальность и безопасность», «Пароль для входа»,
// «Пользователи и группы», «Учетные записи интернета», OneDrive (вместо iCloud) — [M] s2 (аккаунт), остальное [≈]
#include "core/Log.h"
#include "platform/AppIdentity.h"
#include "settings/PrefsBuild.h"
#include "core/Lang.h"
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
    int kind;
    const char* apple = nullptr; // значок Mac (platform/AppleIcons: программа или системный тип)
};

const Capability kCaps[] = {
    {"location", L"location", L"Службы геолокации", "location.fill", {0.0f, 0.48f, 1.0f, 1}, L"определять вашу геопозицию", 0,
     "type:com.apple.graphic-icon.location"},
    {"contacts", L"contacts", L"Контакты", "person.crop.circle.fill", {0.56f, 0.56f, 0.58f, 1}, L"читать ваши контакты", 1, "app:Contacts"},
    {"calendars", L"appointments", L"Календари", "calendar", {1.0f, 0.23f, 0.19f, 1}, L"читать ваш календарь", 1, "app:Calendar"},
    {"email", L"email", L"Электронная почта", "envelope.fill", {0.0f, 0.48f, 1.0f, 1}, L"читать и отправлять почту", 1, "app:Mail"},
    {"tasks", L"userDataTasks", L"Задачи", "checklist", {1.0f, 0.58f, 0.0f, 1}, L"читать ваши задачи", 1, "app:Reminders"},
    {"calls", L"phoneCallHistory", L"Журнал вызовов", "phone.fill", {0.2f, 0.78f, 0.35f, 1}, L"читать журнал вызовов", 1, "app:Phone"},
    {"messages", L"chat", L"Сообщения", "message.fill", {0.2f, 0.78f, 0.35f, 1}, L"читать и отправлять сообщения", 1, "app:Messages"},
    {"documents", L"documentsLibrary", L"Документы", "doc.fill", {0.0f, 0.48f, 1.0f, 1}, L"открывать папку «Документы»", 1,
     "type:com.apple.settings.PrivacySecurity.extension.privacy-filesandfolders|type:com.apple.graphic-icon.file-sharing"},
    {"files", L"broadFileSystemAccess", L"Файлы и папки", "folder.fill", {0.0f, 0.48f, 1.0f, 1}, L"открывать все файлы", 1,
     "type:com.apple.settings.PrivacySecurity.extension.privacy-allfiles|type:com.apple.graphic-icon.internal-drive"},
    {"music", L"musicLibrary", L"Музыка", "music.note", {0.98f, 0.24f, 0.33f, 1}, L"открывать папку «Музыка»", 1, "app:Music"},
    {"pictures", L"picturesLibrary", L"Фото", "photo.fill", {0.2f, 0.68f, 0.9f, 1}, L"открывать папку «Изображения»", 1, "app:Photos"},
    {"videos", L"videosLibrary", L"Видео", "film.fill", {0.37f, 0.36f, 0.9f, 1}, L"открывать папку «Видео»", 1},
    {"camera", L"webcam", L"Камера", "camera.fill", {0.56f, 0.56f, 0.58f, 1}, L"пользоваться камерой", 2, "type:com.apple.graphic-icon.video-camera"},
    {"microphone", L"microphone", L"Микрофон", "mic.fill", {1.0f, 0.58f, 0.0f, 1}, L"пользоваться микрофоном", 2,
     "type:com.apple.graphic-icon.microphone"},
    {"screenshots", L"graphicsCaptureProgrammatic", L"Запись экрана", "record.circle", {1.0f, 0.23f, 0.19f, 1}, L"записывать экран", 2,
     "type:com.apple.graphic-icon.screen-recording"},
    {"notifications", L"userNotificationListener", L"Уведомления", "bell.badge.fill", {1.0f, 0.23f, 0.19f, 1}, L"читать ваши уведомления", 2,
     "NotificationsSettings.appex"},
    {"account", L"userAccountInformation", L"Сведения об учётной записи", "person.text.rectangle", {0.56f, 0.56f, 0.58f, 1},
     L"читать имя и фото учётной записи", 2, "type:com.apple.graphic-icon.account.info"},
    {"radios", L"radios", L"Радиомодули", "antenna.radiowaves.left.and.right", {0.56f, 0.56f, 0.58f, 1}, L"включать Bluetooth и Wi‑Fi", 2},
    {"bluetooth", L"bluetoothSync", L"Bluetooth", "dot.radiowaves.left.and.right", {0.0f, 0.48f, 1.0f, 1}, L"связываться с устройствами Bluetooth", 2,
     "Bluetooth.appex"},
};

// Сколько приложений получили доступ (значение «Allow» у упакованных и у классических программ)
int consentCount(const std::wstring& key) {
    int n = 0;
    auto allowed = [](const std::wstring& k) { return toLower(win::regString(HKEY_CURRENT_USER, k.c_str(), L"Value", L"")) == L"allow"; };
    for (const std::wstring& sub : win::regSubkeys(HKEY_CURRENT_USER, key.c_str()))
        if (sub != L"NonPackaged" && allowed(key + L"\\" + sub)) ++n;
    const std::wstring np = key + L"\\NonPackaged";
    for (const std::wstring& sub : win::regSubkeys(HKEY_CURRENT_USER, np.c_str()))
        if (allowed(np + L"\\" + sub)) ++n;
    return n;
}

// Порядок как у Mac: сначала по алфавиту языка интерфейса (по-русски — кириллица, латиница после; по-английски — наоборот)
bool ruFirstLess(const std::wstring& a, const std::wstring& b) {
    const bool la = !a.empty() && a[0] < 0x400, lb = !b.empty() && b[0] < 0x400;
    if (la != lb) return lang::en() ? la : lb;
    return CompareStringEx(lang::localeName(), NORM_IGNORECASE, a.c_str(), -1, b.c_str(), -1, nullptr, nullptr, 0) == CSTR_LESS_THAN;
}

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
    bool admin = false, disabled = false, current = false, guest = false;
};

// Встроенная учётная запись «Гость» — RID 501 (имя у неё на языке Windows)
bool isGuest(const std::wstring& name) {
    BYTE sid[SECURITY_MAX_SID_SIZE];
    DWORD sidLen = sizeof(sid), domLen = 256;
    wchar_t dom[256];
    SID_NAME_USE use;
    if (!LookupAccountNameW(nullptr, name.c_str(), sid, &sidLen, dom, &domLen, &use)) return false;
    const UCHAR n = *GetSidSubAuthorityCount(sid);
    return n > 0 && *GetSidSubAuthority(sid, n - 1) == DOMAIN_USER_RID_GUEST;
}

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
            x.guest = isGuest(x.name);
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
        Group g1 = group({action("acc.info", L"Личная информация", apple("type:com.apple.graphic-icon.account.info", icon("person.text.rectangle", tint::gray, 0.58f)),
                                 [c] { c.openWindows(L"ms-settings:yourinfo"); }),
                          nav("acc.signin", L"Вход и безопасность", apple("type:com.apple.graphic-icon.account.security", icon("lock.shield.fill", tint::gray, 0.6f)),
                              "password"),
                          action("acc.pay", L"Оплата и доставка", apple("type:com.apple.graphic-icon.account.payment", icon("creditcard", tint::gray, 0.56f)),
                                 [c] { c.open(L"https://account.microsoft.com/billing/payments"); })});
        g1.rowHeight = 42;
        p.groups.push_back(std::move(g1));
        Group g2 = group({nav("acc.onedrive", L"OneDrive", Icon::sym("cloud.fill", tint::white, Color{0.0f, 0.47f, 0.84f, 1}, 0.6f), "onedrive"),
                          action("acc.family", L"Семья", apple("FamilySettings.appex", icon("person.2.fill", tint::blue, 0.56f)),
                                 [c] { c.openWindows(L"ms-settings:family-group"); }),
                          action("acc.store", L"Контент и покупки", apple("type:com.apple.graphic-icon.account.subscriptions", icon("bag.fill", tint::blue, 0.6f)),
                                 [c] { c.open(L"https://account.microsoft.com/services"); })});
        g2.rowHeight = 42;
        p.groups.push_back(std::move(g2));
        Row pc = nav("acc.device", win::computerName(), icon("desktopcomputer", tint::gray, 0.58f), "general/about");
        pc.subtitle = lang::trf(L"Этот компьютер — {0}", {win::modelName()});
        p.groups.push_back(group({pc}, L"Устройства"));
        p.buttons.push_back(footer(lang::trc(L"сеанс", L"Выйти…"), [c] {
            c.alert(L"Завершить сеанс?", L"Все программы будут закрыты. Несохранённые данные могут быть потеряны.",
                    {{L"Отменить", {}, false, true}, {lang::trc(L"сеанс", L"Выйти"), [] { ExitWindowsEx(EWX_LOGOFF, SHTDN_REASON_MAJOR_OTHER | SHTDN_REASON_FLAG_PLANNED); }, true}});
        }));
        return p;
    });

    // ───────────── Конфиденциальность и безопасность ─────────────
    r.page("privacy", [](const Ctx& c) {
        Page p;
        p.title = L"Конфиденциальность и безопасность";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:privacy";
        p.groups.push_back(group({headerCard("priv.header", L"Конфиденциальность", apple("SecurityPrivacyExtension.appex", icon("hand.raised.fill", tint::blue, 0.6f)),
                                             L"Вы можете управлять доступом приложений к данным, геопозиции, камере, микрофону и настройкам "
                                             L"безопасности.",
                                             L"Подробнее…", [c] { c.open(L"https://support.microsoft.com/windows/windows-privacy-faq"); })}));
        std::vector<Row> loc, data, devices;
        for (const Capability& cap : kCaps) {
            const std::wstring key = std::wstring(kConsent) + L"\\" + cap.key;
            if (!win::regExists(HKEY_CURRENT_USER, key.c_str()) && !win::regExists(HKEY_LOCAL_MACHINE, key.c_str())) continue;
            const bool on = consentAllowed(key);
            const int n = consentCount(key);
            Row row = nav(std::string("priv.") + cap.id, cap.title,
                          cap.apple ? apple(cap.apple, icon(cap.symbol, cap.tint, 0.58f)) : icon(cap.symbol, cap.tint, 0.58f), std::string("privacy/cap:") + cap.id);
            if (cap.kind == 1) row.subtitle = !on ? lang::tr(L"Выкл.") : n ? lang::plural(n, L"приложен.", L"приложен.", L"приложен.", L"app", L"apps") : lang::tr(L"Нет");
            else row.value = on ? std::to_wstring(n) : L"Выкл.";
            row.iconSize = 22; // [M] s8: значок 22 и у строки с подзаголовком
            row.keywords = {"доступ", "разрешения", narrow(cap.what)};
            (cap.kind == 0 ? loc : cap.kind == 1 ? data : devices).push_back(row);
        }
        auto byTitle = [](const Row& a, const Row& b) { return ruFirstLess(a.title, b.title); };
        std::sort(data.begin(), data.end(), byTitle);
        std::sort(devices.begin(), devices.end(), byTitle);
        if (!loc.empty()) p.groups.push_back(group(loc));
        if (!data.empty()) p.groups.push_back(group(data));
        if (!devices.empty()) p.groups.push_back(group(devices));
        // [M] s8: «Аналитика и улучшения», «Реклама от Apple» — диагностика и реклама Windows
        p.groups.push_back(group({action("priv.diag", L"Диагностика и отзывы",
                                         apple("type:com.apple.graphic-icon.analytics-and-improvements", icon("chart.bar.fill", tint::blue, 0.56f)),
                                         [c] { c.openWindows(L"ms-settings:privacy-feedback"); }),
                                  nav("priv.ads", L"Реклама и рекомендации",
                                      apple("type:com.apple.graphic-icon.apple-advertising", icon("megaphone.fill", tint::blue, 0.56f)), "privacy/ads")}));
        // Безопасность [M] s8: «Разрешить использование приложений из:», FileVault (у нас BitLocker), прочее Windows
        const bool secureBoot =
            win::regDword(HKEY_LOCAL_MACHINE, L"SYSTEM\\CurrentControlSet\\Control\\SecureBoot\\State", L"UEFISecureBootEnabled", 0) != 0;
        const DWORD uac = win::regDword(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System", L"ConsentPromptBehaviorAdmin", 5);
        const bool uacOn = win::regDword(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Policies\\System", L"EnableLUA", 1) != 0;
        const std::wstring aic = toLower(win::regString(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\Explorer", L"AicEnabled", L"Anywhere"));
        Row from = info("sec.from", L"Разрешить использование приложений из:",
                        aic == L"storeonly" ? L"Только Microsoft Store" : aic == L"recommendations" || aic == L"prefersstore" ? L"Microsoft Store и предупреждать о других"
                                                                                                                                : L"Из любого места");
        from.info = true;
        from.infoAction = [c] { c.openWindows(L"ms-settings:appsfeatures-app"); };
        Row bl = nav("sec.bitlocker", L"Шифрование диска BitLocker",
                     apple("type:com.apple.settings.PrivacySecurity.extension.FileVault", icon("lock.fill", tint::gray, 0.58f)), {}, bitlockerState());
        bl.action = [c] { c.open(L"control.exe", L"/name Microsoft.BitLockerDriveEncryption"); };
        Row av = action("sec.av", L"Защита от вирусов и угроз", icon("checkmark.shield.fill", tint::green, 0.58f), [c] { c.open(L"windowsdefender://threat"); },
                        wscState(WSC_SECURITY_PROVIDER_ANTIVIRUS));
        Row fw = action("sec.fw", L"Брандмауэр", apple("type:com.apple.graphic-icon.network.firewall", icon("firewall.fill", tint::orange, 0.6f)),
                        [c] { c.navigate("network/firewall"); },
                        wscState(WSC_SECURITY_PROVIDER_FIREWALL));
        Row sb = info("sec.secureboot", L"Безопасная загрузка", secureBoot ? L"Включена" : L"Выключена");
        Row ua = info("sec.uac", L"Контроль учётных записей", !uacOn ? L"Выключен" : uac == 0 ? L"Не уведомлять" : uac == 2 ? L"Всегда уведомлять" : L"Уведомлять");
        p.groups.push_back(group({from, bl, av, fw, sb, ua}, L"Безопасность"));
        p.buttons.push_back(footer(L"Безопасность Windows…", [c] { c.open(L"windowsdefender:"); }));
        return p;
    });
    // Реклама и рекомендации — на месте «Рекламы от Apple» [M] s8
    r.page("privacy/ads", [](const Ctx& c) {
        Page p;
        p.title = L"Реклама и рекомендации";
        p.helpUri = L"ms-settings:privacy-general";
        (void)c;
        const wchar_t* adv = L"Software\\Microsoft\\Windows\\CurrentVersion\\AdvertisingInfo";
        const wchar_t* exp = L"Software\\Microsoft\\Windows\\CurrentVersion\\Explorer\\Advanced";
        const wchar_t* intl = L"Control Panel\\International\\User Profile";
        p.groups.push_back(group(
            {toggle("ads.id", L"Персонализированная реклама", [adv] { return win::regDword(HKEY_CURRENT_USER, adv, L"Enabled", 1) != 0; },
                    [adv](bool on) { win::setRegDword(HKEY_CURRENT_USER, adv, L"Enabled", on ? 1 : 0); },
                    L"Приложения могут показывать рекламу с учётом ваших интересов по рекламному идентификатору."),
             toggle("ads.lang", L"Учитывать мой список языков на сайтах", [intl] { return win::regDword(HKEY_CURRENT_USER, intl, L"HttpAcceptLanguageOptOut", 0) == 0; },
                    [intl](bool on) { win::setRegDword(HKEY_CURRENT_USER, intl, L"HttpAcceptLanguageOptOut", on ? 0 : 1); }),
             toggle("ads.track", L"Учитывать запуски приложений в «Пуске» и поиске", [exp] { return win::regDword(HKEY_CURRENT_USER, exp, L"Start_TrackProgs", 1) != 0; },
                    [exp](bool on) { win::setRegDword(HKEY_CURRENT_USER, exp, L"Start_TrackProgs", on ? 1 : 0); })}));
        return p;
    }, "privacy");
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
        // [M] s8: «Службы геолокации» — переключатель с описанием «Разрешить этим приложениям и службам …»
        Row master = toggle("cap.master", cap->title, [key] { return consentAllowed(key); }, [key](bool on) { setConsent(key, on); },
                            lang::trf(L"Разрешить этим приложениям {0}.", {lang::tr(cap->what)}));
        if (deviceDenied) {
            master.enabled = false;
            master.desc = L"Доступ выключен для всего компьютера администратором.";
        }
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
                    row.icon = appIcon(exe, title, exe);
                } else {
                    row.icon = appIcon(L"shell:AppsFolder\\" + sub + L"!App", title, {}, sub + L"!App");
                }
                row.enabled = consentAllowed(key) && !deviceDenied;
                apps.push_back(row);
            }
        };
        addApps(key, true);
        addApps(key + L"\\NonPackaged", false);
        std::sort(apps.begin(), apps.end(), [](const Row& a, const Row& b) { return ruFirstLess(a.title, b.title); });
        std::vector<Row> rows{master};
        for (Row& a : apps) rows.push_back(std::move(a));
        p.groups.push_back(group(rows));
        return p;
    }, "privacy");

    // ───────────── Пароль для входа ─────────────
    r.page("password", [](const Ctx& c) {
        Page p;
        p.title = L"Пароль для входа";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:signinoptions";
        // [M] s8: одна строка «Для этого пользователя задан пароль входа.  Изменить…»
        p.groups.push_back(group({button("pw.change", L"Для этого пользователя задан пароль входа.", L"Изменить…",
                                         [c] { c.openWindows(L"ms-settings:signinoptions"); })}));
        p.groups.push_back(group({button("pw.hello", L"Windows Hello", L"Настроить…", [c] { c.openWindows(L"ms-settings:signinoptions"); },
                                         L"Вход по лицу, отпечатку пальца или ПИН-коду."),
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
        // [M] s8: аватар, имя, под ним — тип; «ⓘ» справа. Сначала вы, потом администраторы, потом остальные, «Гость» — последним
        std::vector<User> users = localUsers();
        std::stable_sort(users.begin(), users.end(), [](const User& a, const User& b) {
            if (a.current != b.current) return a.current;
            if (a.guest != b.guest) return !a.guest;
            return a.admin && !b.admin;
        });
        std::vector<Row> rows;
        for (const User& u : users) {
            if (u.disabled && !u.current && !u.guest) continue;
            const std::wstring shown = u.guest ? L"Гость" : u.current ? win::userName() : (u.full.empty() ? u.name : u.full);
            Row row = nav("user." + narrow(u.name), shown, Icon{}, {});
            row.icon.type = Icon::Type::Avatar;
            if (!u.guest) row.icon.text = initials(shown); // у «Гостя» — серый силуэт [M] s8
            if (u.current) row.icon.image = win::userPicture();
            row.subtitle = u.guest ? (u.disabled ? L"Выкл." : L"Вкл.") : u.admin ? L"Администратор" : L"Стандартная";
            row.chevron = false;
            row.info = true;
            row.infoAction = [c, u, shown] {
                Sheet s;
                s.title = shown;
                std::vector<Row> rows2{info("u.name", L"Имя учётной записи", u.name),
                                       info("u.type", L"Тип", u.guest ? L"Гость" : u.admin ? L"Администратор" : L"Стандартная")};
                if (!u.full.empty() && u.full != shown) rows2.insert(rows2.begin(), info("u.full", L"Полное имя", u.full));
                s.groups.push_back(group(rows2));
                if (u.current) s.groups.push_back(group({button("u.photo", L"Фото", L"Изменить…", [c] { c.openWindows(L"ms-settings:yourinfo"); })}));
                else s.groups.push_back(group({button("u.change", L"Тип и удаление", L"Изменить…", [c] { c.openWindows(L"ms-settings:otherusers"); })}));
                s.buttons.push_back({L"Готово", {}, true, true});
                c.sheet(std::move(s));
            };
            rows.push_back(row);
        }
        p.groups.push_back(group(rows));
        Row add;
        add.kind = Kind::Buttons;
        add.id = "users.add";
        add.options = {opt("group", L"Добавить группу…"), opt("user", L"Добавить пользователя…")};
        add.choose = [c](const std::string& k) {
            if (k == "group") c.open(L"lusrmgr.msc");
            else c.openWindows(L"ms-settings:otherusers");
        };
        Group ag = group({add});
        ag.plain = true;
        p.groups.push_back(ag);
        const wchar_t* wl = L"SOFTWARE\\Microsoft\\Windows NT\\CurrentVersion\\Winlogon";
        const bool autoLogon = win::regString(HKEY_LOCAL_MACHINE, wl, L"AutoAdminLogon", L"0") == L"1";
        Row al = info("users.autologin", L"Автоматически входить как", autoLogon ? win::regString(HKEY_LOCAL_MACHINE, wl, L"DefaultUserName") : L"Выкл.");
        al.info = true;
        al.infoAction = [c] { c.open(L"netplwiz.exe"); };
        p.groups.push_back(group({al, button("users.server", L"Сервер сетевых учетных записей", L"Изменить…",
                                             [c] { c.openWindows(L"ms-settings:workplace"); })}));
        return p;
    });

    // ───────────── Учетные записи интернета ─────────────
    r.page("internet", [](const Ctx& c) {
        Page p;
        p.title = L"Учетные записи интернета";
        p.toolbarTitleAlways = true;
        p.helpUri = L"ms-settings:emailandaccounts";
        // [M] s8: список учётных записей — значок 30, название, под ним — что с ней связано; «Добавить учетную запись…»
        std::vector<Row> rows;
        for (const std::wstring& mail : win::regSubkeys(HKEY_CURRENT_USER, L"Software\\Microsoft\\IdentityCRL\\UserExtendedProperties")) {
            Row row = action("inet." + narrow(mail), mail, Icon::sym("tahoe.mslogo", tint::white, Color{1, 1, 1, 1}, 0.6f),
                             [c] { c.openWindows(L"ms-settings:emailandaccounts"); });
            row.subtitle = mail == win::userEmail() ? L"Вход в Windows, OneDrive, Microsoft Store" : L"Учётная запись Microsoft";
            rows.push_back(row);
        }
        if (rows.empty())
            rows.push_back(text("inet.none", L"Учётные записи почты, календарей и контактов Windows хранит сама.",
                                L"Открыть в Параметрах Windows…", [c] { c.openWindows(L"ms-settings:emailandaccounts"); }));
        p.groups.push_back(group(rows));
        p.buttons.push_back(footer(L"Добавить учетную запись…", [c] { c.openWindows(L"ms-settings:emailandaccounts"); }));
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
