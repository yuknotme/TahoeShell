// Разделы боковой панели — порядок как на Mac пользователя [M] s1–s7 (docs/settings-app.md → каталог). Замены:
// Game Center → «Игры», iCloud → OneDrive, CD и DVD → «Автозапуск»; нет: Siri, Экранное время, Wallet (аналогов нет)
#include "platform/SystemControls.h"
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
    add("account", L"Учётная запись", Icon{}, 0, {L"аккаунт", L"пользователь", L"microsoft", L"account"});
    add("suggestion", L"Доступно обновление ПО", Icon{}, 0, {}, [] { return updatesAvailable(); });
    add("wifi", L"Wi-Fi", apple("Wi-Fi.appex", icon("wifi", tint::blue, 0.58f)), 1, {L"wifi", L"вайфай", L"беспроводная сеть", L"wlan"});
    {
        Icon bt;
        bt.type = Icon::Type::Bluetooth;
        bt.tint = tint::blue;
        add("bluetooth", L"Bluetooth", apple("Bluetooth.appex", bt), 1, {L"блютуз", L"наушники", L"мышь", L"устройства"});
    }
    add("network", L"Сеть", apple("Network.appex", icon("globe", tint::blue)), 1, {L"ethernet", L"интернет", L"vpn", L"прокси", L"брандмауэр", L"ip", L"dns"});
    add("energy", sys::powerState().hasBattery ? L"Аккумулятор" : L"Энергия",
        apple(sys::powerState().hasBattery ? "type:com.apple.graphic-icon.battery" : "type:com.apple.graphic-icon.energy",
              icon(sys::powerState().hasBattery ? "battery.100" : "bolt.fill", tint::green, 0.6f)),
        1,
        {L"питание", L"сон", L"батарея", L"электропитание", L"энергосбережение", L"power"});

    add("general", L"Основные", apple("type:com.apple.settings.section.icon.general|type:com.apple.graphic-icon.gear", icon("tahoe.gear", tint::gray)), 2, {L"обновление", L"хранилище", L"о компьютере", L"дата", L"язык"});
    add("displays", L"Дисплеи", apple("DisplaysExt.appex", icon("sun.max.fill", tint::blue, 0.66f)), 2, {L"монитор", L"экран", L"разрешение", L"яркость", L"частота", L"hdr"});
    add("wallpaper", L"Обои", apple("Wallpaper.appex", icon("tahoe.flower", tint::cyan, 0.62f)), 2, {L"фон", L"рабочий стол", L"заставка", L"wallpaper"});
    add("appearance", L"Оформление", apple("Appearance.appex", icon("circle.lefthalf.filled", tint::black, 0.62f)), 2,
        {L"тёмное", L"светлое", L"тема", L"акцент", L"цвет", L"прозрачность", L"dark", L"liquid glass"});
    add("dock", L"Рабочий стол и Dock", apple("DesktopSettings.appex", icon("menubar.dock.rectangle", tint::black, 0.58f)), 2,
        {L"dock", L"док", L"значки рабочего стола", L"браузер", L"плитки", L"snap", L"окна"});
    add("menubar", L"Строка меню", apple("ControlCenterSettings.appex", icon("switch.2", tint::gray, 0.6f)), 2, {L"пункт управления", L"трей", L"значки", L"часы", L"control center"});
    add("accessibility", L"Универсальный доступ", apple("AccessibilitySettingsExtension.appex", icon("tahoe.accessibility", tint::blue, 0.66f)), 2,
        {L"специальные возможности", L"лупа", L"диктор", L"контраст", L"движение", L"прозрачность", L"залипание"});
    add("spotlight", L"Spotlight", apple("SpotlightPreferenceExtension.appex", icon("magnifyingglass", tint::blue, 0.62f)), 2, {L"поиск", L"search", L"буфер обмена"});

    add("notifications", L"Уведомления", apple("NotificationsSettings.appex", icon("bell.badge.fill", tint::red, 0.6f)), 3, {L"уведомления", L"баннеры", L"notifications"});
    add("sound", L"Звук", apple("Sound.appex", icon("speaker.wave.3.fill", tint::pink, 0.56f)), 3, {L"громкость", L"динамики", L"микрофон", L"наушники", L"audio"});
    add("focus", L"Фокусирование", apple("FocusSettingsExtension.appex", icon("moon.fill", tint::indigo, 0.6f)), 3, {L"не беспокоить", L"фокус", L"focus"});

    add("lockscreen", L"Экран блокировки", apple("LockScreen.appex", icon("tahoe.lockscreen", tint::black, 0.58f)), 4, {L"заставка", L"блокировка", L"пароль после сна"});
    add("privacy", L"Конфиденциальность и безопасность", apple("SecurityPrivacyExtension.appex", icon("hand.raised.fill", tint::blue, 0.6f)), 4,
        {L"камера", L"микрофон", L"геопозиция", L"защитник", L"антивирус", L"брандмауэр", L"bitlocker", L"безопасность"});
    add("password", L"Пароль для входа",
        apple("type:com.apple.Touch-ID-Settings.Sidebar-password", icon("lock.fill", tint::gray, 0.58f)), 4, {L"windows hello", L"пин", L"вход", L"пароль"});
    add("users", L"Пользователи и группы", apple("UsersGroups.appex", icon("person.2.fill", tint::blue, 0.56f)), 4, {L"пользователи", L"учётные записи", L"гость"});

    add("internet", L"Учетные записи интернета", apple("InternetAccountsSettingsExtension.appex", icon("at", tint::blue, 0.62f)), 5, {L"почта", L"учётные записи", L"email"});
    add("games", L"Игры", apple("GameCenterMacOSSettingsExtension.appex", icon("gamecontroller.fill", tint::green, 0.56f)), 5, {L"игровой режим", L"game bar", L"xbox"});
    add("onedrive", L"OneDrive", Icon::sym("cloud.fill", tint::white, Color{0.0f, 0.47f, 0.84f, 1}, 0.6f), 5, {L"облако", L"onedrive", L"icloud"});

    add("keyboard", L"Клавиатура", apple("KeyboardSettings.appex", icon("keyboard.fill", tint::gray, 0.58f)), 6, {L"раскладка", L"язык ввода", L"повтор клавиш"});
    add("mouse", L"Мышь", apple("MouseExtension.appex", icon("computermouse.fill", tint::gray, 0.6f)), 6, {L"мышь", L"указатель", L"колёсико", L"двойной щелчок"});
    add("trackpad", L"Трекпад", apple("TrackpadExtension.appex", icon("rectangle.and.hand.point.up.left.fill", tint::gray, 0.56f)), 6, {L"тачпад", L"сенсорная панель"},
        [] { return win::regExists(HKEY_LOCAL_MACHINE, L"SOFTWARE\\Microsoft\\Windows\\CurrentVersion\\PrecisionTouchPad\\Status") ||
                    win::regDword(HKEY_CURRENT_USER, L"Software\\Microsoft\\Windows\\CurrentVersion\\PrecisionTouchPad\\Status", L"Enabled", 0) != 0; });
    add("autoplay", L"Автозапуск", apple("CDs & DVDs Settings Extension.appex", icon("opticaldisc.fill", tint::gray, 0.6f)), 6, {L"cd", L"dvd", L"флешка", L"съёмный носитель", L"autoplay"});
    add("printers", L"Принтеры и сканеры", apple("PrinterScannerSettings.appex", icon("printer.fill", tint::gray, 0.58f)), 6, {L"принтер", L"печать", L"сканер"});
    add("controllers", L"Игровые контроллеры", apple("GameControllerMacSettings.appex", icon("gamecontroller.fill", tint::gray, 0.56f)), 6, {L"геймпад", L"джойстик", L"xbox"});
}

} // namespace tahoe::prefs
