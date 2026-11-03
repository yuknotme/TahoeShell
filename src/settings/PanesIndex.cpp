// Разделы боковой панели — порядок как на Mac пользователя [M] s1–s7 (docs/settings-app.md → каталог). Замены:
// Game Center → «Игры», iCloud → OneDrive, CD и DVD → «Автозапуск»; нет: Siri, Экранное время, Wallet (аналогов нет)
#include "platform/SystemControls.h"
#include "settings/PaneLinks.h"
#include "settings/PrefsBuild.h"
#include "settings/WinSettings.h"

namespace tahoe::prefs {

using namespace b;

void registerSidebar(Registry& r) {
    auto add = [&](std::string id, std::wstring title, Icon ic, int group, std::vector<std::wstring> keywords = {},
                   std::function<bool()> visible = {}) {
        PaneDef p;
        p.id = std::move(id);
        p.title = std::move(title);
        p.icon = std::move(ic);
        p.group = group;
        p.keywords = std::move(keywords);
        p.visible = std::move(visible);
        r.panes.push_back(std::move(p));
    };
    add("account", L"Учётная запись", Icon{}, 0,
        {L"аккаунт", L"пользователь", L"microsoft", L"account", L"учетная запись", L"профиль", L"profile", L"apple id"});
    add("suggestion", L"Доступно обновление ПО", Icon{}, 0, {}, [] { return updatesAvailable(); });
    add("wifi", L"Wi-Fi", apple("Wi-Fi.appex", icon("wifi", tint::blue, 0.58f)), 1,
        {L"wifi", L"вайфай", L"беспроводная сеть", L"wlan", L"wi-fi", L"wireless", L"сеть", L"интернет", L"network"});
    {
        Icon bt;
        bt.type = Icon::Type::Bluetooth;
        bt.tint = tint::blue;
        add("bluetooth", L"Bluetooth", apple("Bluetooth.appex", bt), 1,
            {L"блютуз", L"наушники", L"мышь", L"устройства", L"bt", L"wireless", L"headphones", L"airpods", L"колонка", L"devices"});
    }
    add("network", L"Сеть", apple("Network.appex", icon("globe", tint::blue)), 1,
        {L"ethernet", L"интернет", L"vpn", L"прокси", L"брандмауэр", L"ip", L"dns", L"network", L"internet", L"firewall", L"proxy",
         L"ip адрес"});
    add("energy", sys::powerState().hasBattery ? L"Аккумулятор" : L"Энергия",
        apple(sys::powerState().hasBattery ? "type:com.apple.graphic-icon.battery" : "type:com.apple.graphic-icon.energy",
              icon(sys::powerState().hasBattery ? "battery.100" : "bolt.fill", tint::green, 0.6f)),
        1,
        {L"питание", L"сон", L"батарея", L"электропитание", L"энергосбережение", L"power", L"battery", L"sleep", L"аккумулятор", L"режим сна"});

    add("general", L"Основные", apple("type:com.apple.settings.section.icon.general|type:com.apple.graphic-icon.gear", icon("tahoe.gear", tint::gray)), 2,
        {L"обновление", L"хранилище", L"о компьютере", L"дата", L"язык", L"general", L"about", L"update", L"storage", L"date", L"language",
         L"основные"});
    add("displays", L"Дисплеи", apple("DisplaysExt.appex", icon("sun.max.fill", tint::blue, 0.66f)), 2,
        {L"монитор", L"экран", L"разрешение", L"яркость", L"частота", L"hdr", L"display", L"monitor", L"screen", L"resolution",
         L"brightness", L"refresh rate", L"night light", L"night shift", L"ночной свет", L"ночной режим", L"масштаб", L"scale", L"hz",
         L"герц"});
    add("wallpaper", L"Обои", apple("Wallpaper.appex", icon("tahoe.flower", tint::cyan, 0.62f)), 2,
        {L"фон", L"рабочий стол", L"заставка", L"wallpaper", L"background", L"desktop picture", L"картинка", L"фото на рабочий стол"});
    add("appearance", L"Оформление", apple("Appearance.appex", icon("circle.lefthalf.filled", tint::black, 0.62f)), 2,
        {L"тёмное", L"светлое", L"тема", L"акцент", L"цвет", L"прозрачность", L"dark", L"liquid glass", L"appearance", L"dark mode", L"light mode", L"тёмная тема", L"светлая тема", L"тёмный режим", L"accent color", L"theme", L"акцентный цвет", L"цвет выделения", L"значки", L"icons"});
    add("dock", L"Рабочий стол и Dock", apple("DesktopSettings.appex", icon("menubar.dock.rectangle", tint::black, 0.58f)), 2,
        {L"dock", L"док", L"значки рабочего стола", L"браузер", L"плитки", L"snap", L"окна", L"desktop", L"windows", L"taskbar", L"панель задач", L"hot corners", L"активные углы", L"mission control", L"автоскрытие"});
    add("menubar", L"Строка меню", apple("ControlCenterSettings.appex", icon("switch.2", tint::gray, 0.6f)), 2,
        {L"пункт управления", L"трей", L"значки", L"часы", L"control center", L"menu bar", L"tray", L"clock", L"status bar",
         L"системный трей", L"значки трея"});
    add("island", L"Остров", icon("capsule.fill", tint::black, 0.58f), 2,
        {L"вырез", L"dynamic island", L"остров", L"полка", L"shelf", L"notch", L"live activities", L"уведомления", L"таймер", L"timer"});
    add("accessibility", L"Универсальный доступ", apple("AccessibilitySettingsExtension.appex", icon("tahoe.accessibility", tint::blue, 0.66f)), 2,
        {L"специальные возможности", L"лупа", L"диктор", L"контраст", L"движение", L"прозрачность", L"залипание", L"accessibility", L"zoom", L"magnifier", L"narrator", L"contrast", L"reduce motion", L"увеличение", L"экранная лупа"});
    add("spotlight", L"Spotlight", apple("SpotlightPreferenceExtension.appex", icon("magnifyingglass", tint::blue, 0.62f)), 2,
        {L"поиск", L"search", L"буфер обмена", L"spotlight", L"clipboard", L"поиск файлов"});

    add("notifications", L"Уведомления", apple("NotificationsSettings.appex", icon("bell.badge.fill", tint::red, 0.6f)), 3,
        {L"уведомления", L"баннеры", L"notifications", L"alerts", L"banners", L"do not disturb", L"оповещения"});
    add("sound", L"Звук", apple("Sound.appex", icon("speaker.wave.3.fill", tint::pink, 0.56f)), 3,
        {L"громкость", L"динамики", L"микрофон", L"наушники", L"audio", L"sound", L"volume", L"speakers", L"microphone", L"headphones",
         L"output", L"input", L"звук", L"колонки", L"вывод", L"ввод"});
    add("focus", L"Фокусирование", apple("FocusSettingsExtension.appex", icon("moon.fill", tint::indigo, 0.6f)), 3,
        {L"не беспокоить", L"фокус", L"focus", L"do not disturb", L"dnd", L"тихий режим"});

    add("lockscreen", L"Экран блокировки", apple("LockScreen.appex", icon("tahoe.lockscreen", tint::black, 0.58f)), 4,
        {L"заставка", L"блокировка", L"пароль после сна", L"lock screen", L"screen saver", L"screensaver", L"lock", L"экран блокировки"});
    add("privacy", L"Конфиденциальность и безопасность", apple("SecurityPrivacyExtension.appex", icon("hand.raised.fill", tint::blue, 0.6f)), 4,
        {L"камера", L"микрофон", L"геопозиция", L"защитник", L"антивирус", L"брандмауэр", L"bitlocker", L"безопасность", L"privacy", L"security", L"camera", L"microphone", L"location", L"firewall", L"antivirus", L"defender", L"конфиденциальность"});
    add("password", L"Пароль для входа",
        apple("type:com.apple.Touch-ID-Settings.Sidebar-password", icon("lock.fill", tint::gray, 0.58f)), 4, {L"windows hello", L"пин", L"вход", L"пароль", L"password", L"pin", L"login", L"sign in", L"отпечаток", L"fingerprint"});
    add("users", L"Пользователи и группы", apple("UsersGroups.appex", icon("person.2.fill", tint::blue, 0.56f)), 4,
        {L"пользователи", L"учётные записи", L"гость", L"users", L"accounts", L"guest", L"family", L"семья"});

    add("internet", L"Учетные записи интернета", apple("InternetAccountsSettingsExtension.appex", icon("at", tint::blue, 0.62f)), 5,
        {L"почта", L"учётные записи", L"email", L"internet accounts", L"mail", L"email accounts", L"аккаунты"});
    add("games", L"Игры", apple("GameCenterMacOSSettingsExtension.appex", icon("gamecontroller.fill", tint::green, 0.56f)), 5,
        {L"игровой режим", L"game bar", L"xbox", L"games", L"game mode", L"игровая панель"});
    add("onedrive", L"OneDrive", Icon::sym("cloud.fill", tint::white, Color{0.0f, 0.47f, 0.84f, 1}, 0.6f), 5,
        {L"облако", L"onedrive", L"icloud", L"cloud", L"sync", L"синхронизация"});

    add("keyboard", L"Клавиатура", apple("KeyboardSettings.appex", icon("keyboard.fill", tint::gray, 0.58f)), 6,
        {L"раскладка", L"язык ввода", L"повтор клавиш", L"keyboard", L"layout", L"input source", L"key repeat", L"язык", L"language",
         L"клавиши"});
    add("mouse", L"Мышь", apple("MouseExtension.appex", icon("computermouse.fill", tint::gray, 0.6f)), 6,
        {L"мышь", L"указатель", L"колёсико", L"двойной щелчок", L"mouse", L"pointer", L"cursor", L"scroll", L"double click", L"курсор",
         L"прокрутка"});
    add("trackpad", L"Трекпад", apple("TrackpadExtension.appex", icon("rectangle.and.hand.point.up.left.fill", tint::gray, 0.56f)), 6,
        {L"тачпад", L"сенсорная панель", L"trackpad", L"touchpad", L"gestures", L"жесты"},
        [] { return win::regExists(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\PrecisionTouchPad\\Status") ||
                    win::regDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\PrecisionTouchPad\\Status", L"Enabled", 0) != 0; });
    add("autoplay", L"Автозапуск", apple("CDs & DVDs Settings Extension.appex", icon("opticaldisc.fill", tint::gray, 0.6f)), 6,
        {L"cd", L"dvd", L"флешка", L"съёмный носитель", L"autoplay", L"usb", L"removable", L"flash drive"});
    add("printers", L"Принтеры и сканеры", apple("PrinterScannerSettings.appex", icon("printer.fill", tint::gray, 0.58f)), 6,
        {L"принтер", L"печать", L"сканер", L"printer", L"printers", L"scanner", L"print"});
    add("controllers", L"Игровые контроллеры", apple("GameControllerMacSettings.appex", icon("gamecontroller.fill", tint::gray, 0.56f)), 6,
        {L"геймпад", L"джойстик", L"xbox", L"gamepad", L"controller", L"joystick"});
}

std::vector<PaneLink> paneLinks() {
    Registry r;
    registerSidebar(r);
    std::vector<PaneLink> out;
    for (const PaneDef& p : r.panes) {
        if (p.id == "suggestion" || (p.visible && !p.visible())) continue;
        out.push_back(PaneLink{p.id, p.title, p.keywords, p.icon.apple, p.icon.symbol});
    }
    // Подстраницы «Основных», которые ищут чаще всего, — у Mac Spotlight находит и их (названия — как в строках «Основных»)
    struct Sub {
        const char* id;
        const wchar_t* title;
        std::vector<std::wstring> keywords;
        const wchar_t* apple;
        const char* symbol;
    };
    const Sub subs[] = {
        {"general/about", L"Описание", {L"об этом компьютере", L"о компьютере", L"about", L"процессор", L"память", L"серийный номер", L"имя компьютера"}, L"", "desktopcomputer"},
        {"general/update", L"Обновление ПО", {L"обновления", L"обновление windows", L"windows update", L"update"}, L"SoftwareUpdateSettingsExtension.appex",
         "gearshape.arrow.triangle.2.circlepath"},
        {"general/storage", L"Хранилище", {L"диск", L"место", L"память", L"storage", L"очистка"}, L"Storage.appex", "internaldrive.fill"},
        {"general/datetime", L"Дата и время", {L"часы", L"время", L"дата", L"часовой пояс", L"date", L"time"}, L"DateAndTime Extension.appex", "calendar.badge.clock"},
        {"general/language", L"Язык и регион", {L"язык", L"регион", L"формат", L"language", L"region"}, L"Localization.appex", "globe"},
        {"general/login", L"Объекты входа", {L"автозагрузка", L"автозапуск программ", L"startup", L"login items"}, L"LoginItems.appex", "list.bullet.rectangle"},
        {"general/apps", L"Приложения", {L"программы", L"удалить программу", L"установленные", L"apps", L"по умолчанию"},
         L"type:com.apple.graphic-icon.default-apps", "square.grid.2x2.fill"},
    };
    for (const Sub& s : subs) out.push_back(PaneLink{s.id, s.title, s.keywords, s.apple, s.symbol});
    return out;
}

} // namespace tahoe::prefs
