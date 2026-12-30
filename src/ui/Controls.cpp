#include "ui/Controls.h"
#include "core/Lang.h"
#include "core/Focus.h"
#include "platform/AudioService.h"
#include "platform/BrightnessService.h"
#include "platform/ConnectivityService.h"
#include "platform/Launcher.h"
#include "platform/MediaService.h"
#include "platform/SystemControls.h"
#include "platform/SystemStats.h"
#include "ui/MenuActions.h"

#include <thread>

namespace tahoe {

namespace {

constexpr unsigned S = 1u << (int)ControlSize::Small, M = 1u << (int)ControlSize::Medium, L = 1u << (int)ControlSize::Large,
                   W = 1u << (int)ControlSize::Wide;
using CS = ControlSize;
using St = ControlStyle;

// Порядок — как в галерее Tahoe: разделы по алфавиту, внутри раздела — как на Mac (rec13).
// Размеры [≈] (rec16 + логика Tahoe): у системных модулей с подробной панелью или состоянием (Wi-Fi, Bluetooth,
// «Фокусирование», «Тёмный режим», «Аккумулятор», пользователи) — только 1×1 и 2×1: на 2×2 им нечего добавить;
// ползунки — 2×1 и во всю ширину; «Исполняется» — только 2×2 (обложка, название и три кнопки меньше не помещаются);
// кнопки-действия и простые переключатели — все три: 1×1, 2×1 и 2×2 (как «Заблокировать экран» на Mac)
const std::vector<ControlInfo> kCatalog = {
    {ControlId::Battery, "battery", L"Аккумулятор", nullptr, "battery", "battery.100", St::Battery, CS::Medium, CS::Medium, S | M, true},
    // Не из macOS как элемент (у Mac заряд трекпада — в меню Bluetooth и в виджете «Аккумуляторы»), просьба пользователя:
    // трекпад Apple с драйвером MagicTrackpad2ForWindows, заряд — от помощника администратора
    {ControlId::TrackpadBattery, "trackpadBattery", L"Аккумулятор трекпада", L"Трекпад", "battery", "rectangle.and.hand.point.up.left.fill",
     St::Toggle, CS::Medium, CS::Medium, M | L, false},
    {ControlId::LockScreen, "lockScreen", L"Заблокировать экран", nullptr, "lock", "lock.display", St::Button, CS::Small, CS::Small, S | M | L, false},
    {ControlId::ScreenSaver, "screenSaver", L"Запустить заставку", nullptr, "lock", "sparkles.tv", St::Button, CS::Small, CS::Small, S | M | L, false},
    {ControlId::DisplaySleep, "displaySleep", L"Перевести дисплей в режим сна", L"Сон дисплея", "lock", "powersleep", St::Button, CS::Small,
     CS::Small, S | M | L, false},
    {ControlId::UserSwitch, "userSwitch", L"Быстрое переключение пользователей", L"Пользователи", "users", "person.crop.circle", St::Button,
     CS::Small, CS::Small, S | M, true},
    {ControlId::VoiceMemos, "voiceMemos", L"Диктофон", nullptr, "voiceMemos", "waveform", St::Button, CS::Small, CS::Small, S | M | L, false},
    {ControlId::QuickNote, "quickNote", L"Короткая заметка", nullptr, "notes", "note.text", St::Button, CS::Small, CS::Small, S | M | L, false},
    {ControlId::Sound, "sound", L"Звук", nullptr, "sound", "speaker.wave.2.fill", St::Slider, CS::Wide, CS::Medium, M | W, true},
    {ControlId::NowPlaying, "nowPlaying", L"Исполняется", nullptr, "nowPlaying", "play.fill", St::NowPlaying, CS::Large, CS::Large, L, false},
    {ControlId::Overview, "overview", L"Mission Control", nullptr, "desktop", "rectangle.3.group", St::Button, CS::Small, CS::Small, S | M | L, false},
    {ControlId::AutohideDock, "autohideDock", L"Автоматически скрывать Dock", L"Скрывать Dock", "desktop", "dock.arrow.down.rectangle",
     St::Toggle, CS::Small, CS::Small, S | M | L, false},
    {ControlId::ShowDesktop, "showDesktop", L"Показать рабочий стол", nullptr, "desktop", "dock.rectangle", St::Button, CS::Small, CS::Small,
     S | M | L, false},
    {ControlId::TileQuarters, "tileQuarters", L"Окна-плитки по углам", L"По углам", "desktop", "rectangle.split.2x2", St::Button, CS::Small,
     CS::Small, S | M | L, false},
    {ControlId::TileLeftQuarters, "tileLeftQuarters", L"Окна-плитки слева и по углам", L"Слева и по углам", "desktop",
     "rectangle.leadingthird.inset.filled", St::Button, CS::Small, CS::Small, S | M | L, false},
    {ControlId::TileLeftRight, "tileLeftRight", L"Окна-плитки слева и справа", L"Слева и справа", "desktop", "rectangle.split.2x1",
     St::Button, CS::Small, CS::Small, S | M | L, false},
    {ControlId::WiFi, "wifi", L"Wi-Fi", nullptr, "connectivity", "wifi", St::Toggle, CS::Medium, CS::Medium, S | M, true},
    {ControlId::Bluetooth, "bluetooth", L"Bluetooth", nullptr, "connectivity", "bluetooth", St::Toggle, CS::Medium, CS::Medium, S | M, true},
    // Не из macOS: проводная сеть (у Mac — в Wi-Fi и «Системных настройках»), просьба пользователя
    {ControlId::Ethernet, "ethernet", L"Ethernet", nullptr, "connectivity", "cable.connector.horizontal", St::Toggle, CS::Medium, CS::Medium,
     S | M, true},
    {ControlId::Screenshot, "screenshot", L"Снимок экрана", nullptr, "screenshot", "camera.viewfinder", St::Button, CS::Small, CS::Small,
     S | M | L, false},
    {ControlId::ScreenshotFull, "screenshotFull", L"Снимок всего экрана", nullptr, "screenshot", "display", St::Button, CS::Small, CS::Small,
     S | M | L, false},
    {ControlId::SnippingTool, "snippingTool", L"Снимок с параметрами", nullptr, "screenshot", "camera.badge.ellipsis", St::Button, CS::Small,
     CS::Small, S | M | L, false},
    {ControlId::RecordScreen, "recordScreen", L"Записать экран", nullptr, "screenshot", "record.circle", St::Button, CS::Small, CS::Small,
     S | M | L, false},
    {ControlId::Calculator, "calculator", L"Калькулятор", nullptr, "utilities", "plus.forwardslash.minus", St::Button, CS::Small, CS::Small,
     S | M | L, false},
    {ControlId::PrintCenter, "printCenter", L"Центр печати", nullptr, "utilities", "printer", St::Button, CS::Small, CS::Small, S | M | L, false},
    // Не из macOS (там — сторонние iStat Menus и т. п.): загрузка и температура процессора и видеокарты, просьба пользователя
    {ControlId::SystemStats, "systemStats", L"Мониторинг системы", L"Система", "utilities", "cpu", St::Stats, CS::Medium, CS::Medium,
     M | L, true},
    {ControlId::Focus, "focus", L"Фокусирование", nullptr, "focus", "moon.fill", St::Toggle, CS::Medium, CS::Medium, S | M, true},
    {ControlId::Alarm, "alarm", L"Будильник", nullptr, "clock", "alarm", St::Button, CS::Small, CS::Small, S | M | L, false},
    {ControlId::Stopwatch, "stopwatch", L"Секундомер", nullptr, "clock", "stopwatch", St::Button, CS::Small, CS::Small, S | M | L, false},
    {ControlId::Timer, "timer", L"Таймер", nullptr, "clock", "timer", St::Button, CS::Small, CS::Small, S | M | L, false},
    {ControlId::Display, "display", L"Дисплей", nullptr, "display", "sun.max.fill", St::Slider, CS::Wide, CS::Medium, M | W, true},
    {ControlId::Appearance, "appearance", L"Тёмный режим", nullptr, "display", "circle.lefthalf.filled", St::Toggle, CS::Medium, CS::Small,
     S | M, false},
    {ControlId::Project, "project", L"Повтор экрана", nullptr, "display", "rectangle.on.rectangle", St::Button, CS::Small, CS::Small,
     S | M | L, false},
    {ControlId::Accessibility, "accessibility", L"Универсальный доступ", nullptr, "accessibility", "figure.arms.open", St::Button, CS::Small,
     CS::Small, S | M | L, false},
    {ControlId::Magnifier, "magnifier", L"Увеличение", nullptr, "vision", "plus.magnifyingglass", St::Toggle, CS::Small, CS::Small, S | M | L,
     false},
    {ControlId::Narrator, "narrator", L"Экранный диктор", nullptr, "vision", "speaker.wave.2.bubble.left", St::Toggle, CS::Small, CS::Small,
     S | M | L, false},
    {ControlId::ColorFilters, "colorFilters", L"Фильтры цвета", nullptr, "vision", "camera.filters", St::Toggle, CS::Small, CS::Small,
     S | M | L, false},
    {ControlId::OnscreenKeyboard, "onscreenKeyboard", L"Экранная клавиатура", nullptr, "motor", "keyboard", St::Toggle, CS::Small, CS::Small,
     S | M | L, false},
    {ControlId::StickyKeys, "stickyKeys", L"Залипание клавиш", nullptr, "motor", "keyboard.badge.ellipsis", St::Toggle, CS::Small, CS::Small,
     S | M | L, false},
    {ControlId::LiveCaptions, "liveCaptions", L"Живые субтитры", nullptr, "hearing", "captions.bubble", St::Toggle, CS::Small, CS::Small,
     S | M | L, false},
};

// Разделы — в порядке боковой панели Tahoe (rec13): по алфавиту, «Универсальный доступ» — в конце
// [M] gallery-full.png: у Mac значки разделов галереи — значки программ («Диктофон», «Заметки», «Часы», «Снимок экрана»),
// пакетов Настроек («Блокировка экрана», «Звуки», «Связь», «Фокусирование»…) и системные типы («Аккумулятор»,
// «Быстрое переключение пользователей»)
const std::vector<ControlCategory> kCategories = {
    {"battery", L"Аккумулятор", "battery.100", {0.204f, 0.78f, 0.349f, 1}, {1, 1, 1, 1}, "type:com.apple.graphic-icon.battery"},
    {"lock", L"Блокировка экрана", "lock.fill", {0.11f, 0.11f, 0.12f, 1}, {1, 1, 1, 1}, "LockScreen.appex"},
    {"users", L"Быстрое переключение пользователей", "person.crop.circle.fill", {0.557f, 0.557f, 0.576f, 1}, {1, 1, 1, 1}, "type:com.apple.graphic-icon.account"},
    {"voiceMemos", L"Диктофон", "waveform", {0.11f, 0.11f, 0.12f, 1}, {1.0f, 0.231f, 0.188f, 1}, "app:VoiceMemos"},
    {"notes", L"Заметки", "note.text", {1.0f, 0.8f, 0.0f, 1}, {1, 1, 1, 1}, "app:Notes"},
    {"sound", L"Звуки", "speaker.wave.2.fill", {1.0f, 0.231f, 0.188f, 1}, {1, 1, 1, 1}, "Sound.appex"},
    {"nowPlaying", L"Исполняется", "music.note", {1.0f, 0.176f, 0.333f, 1}, {1, 1, 1, 1}, "type:com.apple.controlcenter.nowplaying"},
    {"desktop", L"Рабочий стол и Dock", "menubar.dock.rectangle", {0.11f, 0.11f, 0.12f, 1}, {1, 1, 1, 1}, "DesktopSettings.appex"},
    {"connectivity", L"Связь", "wifi", {0.0f, 0.478f, 1.0f, 1}, {1, 1, 1, 1}, "Wi-Fi.appex"},
    {"screenshot", L"Снимок экрана", "camera.viewfinder", {0.557f, 0.557f, 0.576f, 1}, {1, 1, 1, 1}, "app:Screenshot"},
    {"utilities", L"Утилиты", "wrench.and.screwdriver.fill", {0.557f, 0.557f, 0.576f, 1}, {1, 1, 1, 1}, "type:com.apple.controlcenter.utilities"},
    {"focus", L"Фокусирование", "moon.fill", {0.38f, 0.333f, 0.961f, 1}, {1, 1, 1, 1}, "FocusSettingsExtension.appex"},
    {"clock", L"Часы", "clock.fill", {0.11f, 0.11f, 0.12f, 1}, {1, 1, 1, 1}, "app:Clock"},
    {"display", L"Экран и яркость", "sun.max.fill", {0.0f, 0.478f, 1.0f, 1}, {1, 1, 1, 1}, "DisplaysExt.appex"},
    {"accessibility", L"Универсальный доступ", "figure.arms.open", {0.0f, 0.478f, 1.0f, 1}, {1, 1, 1, 1}, "AccessibilitySettingsExtension.appex"},
    {"vision", L"Универсальный доступ: зрение", "eye.fill", {0.0f, 0.478f, 1.0f, 1}, {1, 1, 1, 1}, "type:com.apple.controlcenter.visionaccessibility"},
    {"motor", L"Универсальный доступ: моторика", "hand.point.up.left.fill", {0.0f, 0.478f, 1.0f, 1}, {1, 1, 1, 1}, "type:com.apple.controlcenter.motoraccessibility"},
    {"hearing", L"Универсальный доступ: слух", "ear.fill", {0.0f, 0.478f, 1.0f, 1}, {1, 1, 1, 1}, "type:com.apple.controlcenter.hearingaccessibility"},
};

// «Предложения» — как в Tahoe: разные размеры вперемешку (то, чего ещё нет в Пункте управления, — первым)
const std::vector<std::pair<ControlId, ControlSize>> kSuggestions = {
    {ControlId::ScreenSaver, CS::Large},   {ControlId::Alarm, CS::Small},     {ControlId::Stopwatch, CS::Small},
    {ControlId::TileLeftRight, CS::Medium}, {ControlId::VoiceMemos, CS::Small}, {ControlId::QuickNote, CS::Small},
    {ControlId::LiveCaptions, CS::Medium}, {ControlId::LockScreen, CS::Small},  {ControlId::RecordScreen, CS::Small},
};

const wchar_t kPersonalize[] = L"Software\\Microsoft\\Windows\\CurrentVersion\\Themes\\Personalize";

DWORD regDword(const wchar_t* key, const wchar_t* name, DWORD def) {
    DWORD v = def, size = sizeof(v);
    if (RegGetValueW(HKEY_CURRENT_USER, key, name, RRF_RT_REG_DWORD, nullptr, &v, &size) != ERROR_SUCCESS) return def;
    return v;
}

void setRegDword(const wchar_t* key, const wchar_t* name, DWORD v) {
    HKEY k;
    if (RegCreateKeyExW(HKEY_CURRENT_USER, key, 0, nullptr, 0, KEY_SET_VALUE, nullptr, &k, nullptr) != ERROR_SUCCESS) return;
    RegSetValueExW(k, name, 0, REG_DWORD, reinterpret_cast<const BYTE*>(&v), sizeof(v));
    RegCloseKey(k);
}

// Рассылка WM_SETTINGCHANGE ждёт каждое окно системы — не в потоке интерфейса
void broadcastSettingChange(const wchar_t* area) {
    std::wstring a = area;
    std::thread([a] {
        SendMessageTimeoutW(HWND_BROADCAST, WM_SETTINGCHANGE, 0, reinterpret_cast<LPARAM>(a.c_str()), SMTO_ABORTIFHUNG, 200, nullptr);
    }).detach();
}

// Приложение из Microsoft Store (диктофон, записки, ножницы); нет — запасное действие
void launchPackaged(const wchar_t* aumid, const std::wstring& fallback) {
    if (sys::packagedAppInstalled(aumid)) launchApp(std::wstring(L"aumid:") + aumid);
    else if (!fallback.empty()) launchApp(fallback);
}

} // namespace

const char* sizeKey(ControlSize s) {
    switch (s) {
    case ControlSize::Small: return "small";
    case ControlSize::Medium: return "medium";
    case ControlSize::Large: return "large";
    default: return "wide";
    }
}

std::optional<ControlSize> sizeFromKey(std::string_view key) {
    if (key == "small") return ControlSize::Small;
    if (key == "medium") return ControlSize::Medium;
    if (key == "large") return ControlSize::Large;
    if (key == "wide") return ControlSize::Wide;
    return std::nullopt;
}

const std::vector<ControlInfo>& controlCatalog() { return kCatalog; }

const ControlInfo* controlInfo(ControlId id) {
    for (const ControlInfo& c : kCatalog)
        if (c.id == id) return &c;
    return nullptr;
}

const ControlInfo* controlInfo(std::string_view key) {
    for (const ControlInfo& c : kCatalog)
        if (key == c.key) return &c;
    return nullptr;
}

const std::vector<ControlCategory>& controlCategories() { return kCategories; }
const std::vector<std::pair<ControlId, ControlSize>>& controlSuggestions() { return kSuggestions; }

bool systemDarkMode() { return regDword(kPersonalize, L"SystemUsesLightTheme", 1) == 0; }

void setSystemDarkMode(bool dark) {
    setRegDword(kPersonalize, L"SystemUsesLightTheme", dark ? 0 : 1);
    setRegDword(kPersonalize, L"AppsUseLightTheme", dark ? 0 : 1);
    broadcastSettingChange(L"ImmersiveColorSet");
}

// Фокусирование приглушает баннеры острова, история остаётся доступной.
bool Controls::doNotDisturbOn() const {
    return svc_.cfg && focus::active(svc_.cfg->theme().island.focusUntil);
}
void Controls::setFocusMinutes(int minutes) {
    if (svc_.setUser && svc_.cfg) svc_.setUser(focus::key, Json((double)focus::afterMinutes(minutes)));
}

// ───────────────────────────── состояние ─────────────────────────────

void Controls::refreshStates() const {
    const ULONGLONG now = GetTickCount64();
    if (stamp_ && now - stamp_ < 1000) return;
    stamp_ = now;
    magnifier_ = sys::magnifierOn();
    narrator_ = sys::narratorOn();
    osk_ = sys::onscreenKeyboardOn();
    captions_ = sys::liveCaptionsOn();
    colorFilters_ = sys::colorFiltersOn();
    sticky_ = sys::stickyKeysOn();
}

// «1 Гбит/с», «100 Мбит/с», «2,5 Гбит/с»; без скорости — «Подключено»
std::wstring ethernetSpeed(uint64_t bps) {
    if (bps >= 1000000000ull) return lang::trf(L"{0} Гбит/с", {lang::number(bps / 1e9, -1)});
    if (bps >= 1000000ull) return lang::trf(L"{0} Мбит/с", {lang::number(bps / 1e6, 0)});
    return L"Подключено";
}

std::wstring statsTemp(float celsius) { return celsius < 0 ? L"—" : lang::number(celsius, 0) + L"°"; }
std::wstring statsLoad(float load) { return load < 0 ? L"—" : lang::percent((int)std::lround(load * 100)); }

bool Controls::isOn(ControlId id) const {
    const ConnectivityState net = svc_.net ? svc_.net->state() : ConnectivityState{};
    switch (id) {
    case ControlId::WiFi: return net.hasWifi ? net.wifiOn : net.online; // без Wi-Fi-модуля плитка «Сеть» горит при наличии интернета
    case ControlId::Bluetooth: return net.bluetoothOn;
    case ControlId::Ethernet: return net.ethernetUp();
    case ControlId::Appearance: return svc_.cfg ? svc_.cfg->isDark() : systemDarkMode(); // как выглядит оболочка
    case ControlId::Focus: return doNotDisturbOn();
    case ControlId::AutohideDock: return svc_.cfg && svc_.cfg->motion().dock.autohide;
    case ControlId::Magnifier: refreshStates(); return magnifier_;
    case ControlId::Narrator: refreshStates(); return narrator_;
    case ControlId::OnscreenKeyboard: refreshStates(); return osk_;
    case ControlId::LiveCaptions: refreshStates(); return captions_;
    case ControlId::ColorFilters: refreshStates(); return colorFilters_;
    case ControlId::StickyKeys: refreshStates(); return sticky_;
    default: return false;
    }
}

bool Controls::hasActiveMode(ControlId id) {
    switch (id) {
    case ControlId::Focus:
    case ControlId::Project:
    case ControlId::Display:
    case ControlId::Sound:
    case ControlId::NowPlaying: return true;
    default: return false;
    }
}

bool Controls::inUse(ControlId id) const {
    switch (id) {
    case ControlId::Focus: return doNotDisturbOn();
    case ControlId::NowPlaying:
    case ControlId::Sound: {
        // У Windows нет дешёвого события «программа заиграла» без подписки на каждый звуковой сеанс — берём «что сейчас
        // играет» системного управления медиа (музыка, видео, браузеры)
        if (!svc_.media) return false;
        const MediaState m = svc_.media->state();
        return m.has && m.playing;
    }
    case ControlId::Display:
    case ControlId::Project: return GetSystemMetrics(SM_CMONITORS) > 1;
    default: return true;
    }
}

bool Controls::available(ControlId id) const {
    switch (id) {
    case ControlId::Bluetooth: return svc_.net && svc_.net->state().hasBluetooth;
    case ControlId::Ethernet: return svc_.net && !svc_.net->state().ethernet.empty();
    case ControlId::Display: return svc_.brightness && svc_.brightness->supported();
    case ControlId::Sound: return svc_.audio != nullptr;
    case ControlId::TrackpadBattery: return svc_.trackpadBattery && svc_.trackpadBattery().first >= 0;
    default: return true;
    }
}

std::wstring Controls::tileTitle(ControlId id) const {
    const ConnectivityState net = svc_.net ? svc_.net->state() : ConnectivityState{};
    switch (id) {
    case ControlId::WiFi: return net.hasWifi ? L"Wi-Fi" : L"Сеть";
    // [M] rec16: без режима — «Фокусирование» (на плитке 2×1 с переносом «Фокусиро-вание»), с режимом — его название
    case ControlId::Focus: return doNotDisturbOn() ? L"Не беспокоить" : L"Фокусирование";
    default: break;
    }
    const ControlInfo* c = controlInfo(id);
    return c ? (c->tileTitle ? c->tileTitle : c->title) : L"";
}

std::wstring Controls::subtitle(ControlId id) const {
    const ConnectivityState net = svc_.net ? svc_.net->state() : ConnectivityState{};
    switch (id) {
    case ControlId::WiFi:
        if (!net.hasWifi) return net.online ? L"Подключено" : L"Нет подключения";
        return !net.wifiOn ? L"Выкл." : !net.ssid.empty() ? net.ssid : L"Нет сети";
    case ControlId::Bluetooth: return !net.hasBluetooth ? L"Недоступно" : net.bluetoothOn ? L"Вкл." : L"Выкл.";
    case ControlId::Ethernet: {
        if (net.ethernet.empty()) return L"Недоступно";
        for (const EthernetAdapter& a : net.ethernet)
            if (a.up) return net.online ? ethernetSpeed(a.speed) : L"Нет интернета";
        for (const EthernetAdapter& a : net.ethernet)
            if (a.enabled) return L"Кабель не подключён";
        return L"Выкл.";
    }
    case ControlId::Focus: return doNotDisturbOn() ? L"Вкл." : L"";
    case ControlId::SystemStats: {
        if (!svc_.stats) return L"";
        const SystemStatsSample s = svc_.stats->sample();
        return lang::tr(L"ЦП") + L" " + statsLoad(s.cpuLoad) + L" · " + lang::tr(L"ГП") + L" " + statsLoad(s.gpuLoad);
    }
    case ControlId::Battery: {
        const sys::PowerState p = sys::powerState();
        if (!p.hasBattery) return L"От сети";
        return lang::percent(p.percent);
    }
    case ControlId::TrackpadBattery: {
        // Ответа ещё нет или трекпада нет (выключен, другой драйвер, помощник администратора не создан) — «Нет данных»
        const auto [level, charging] = svc_.trackpadBattery ? svc_.trackpadBattery() : std::pair{-1, false};
        if (level < 0) return L"Нет данных";
        return charging ? lang::percent(level) + L" · " + lang::tr(L"Заряжается") : lang::percent(level);
    }
    default: break;
    }
    const ControlInfo* c = controlInfo(id);
    if (c && c->style == ControlStyle::Toggle) return isOn(id) ? L"Вкл." : L"Выкл.";
    return L"";
}

std::string Controls::symbol(ControlId id) const {
    switch (id) {
    case ControlId::WiFi: {
        const ConnectivityState net = svc_.net ? svc_.net->state() : ConnectivityState{};
        if (!net.hasWifi) return net.online ? "network" : "wifi.slash";
        return net.wifiOn ? "wifi" : "wifi.slash";
    }
    case ControlId::Battery: {
        const sys::PowerState p = sys::powerState();
        if (!p.hasBattery) return "powerplug.fill";
        if (p.charging) return "battery.100.bolt";
        return p.percent >= 88 ? "battery.100" : p.percent >= 63 ? "battery.75" : p.percent >= 38 ? "battery.50" : p.percent >= 13 ? "battery.25" : "battery.0";
    }
    case ControlId::Sound: {
        if (!svc_.audio || svc_.audio->muted()) return "speaker.slash.fill";
        const float v = svc_.audio->volume();
        return v < 0.01f ? "speaker.fill" : v < 0.34f ? "speaker.wave.1.fill" : v < 0.67f ? "speaker.wave.2.fill" : "speaker.wave.3.fill";
    }
    default: break;
    }
    const ControlInfo* c = controlInfo(id);
    return c ? c->symbol : "";
}

bool Controls::leavesPanel(ControlId id) const {
    switch (id) {
    case ControlId::Overview: case ControlId::Project: case ControlId::Calculator: case ControlId::Screenshot:
    case ControlId::ScreenshotFull: case ControlId::SnippingTool: case ControlId::RecordScreen: case ControlId::LockScreen:
    case ControlId::ScreenSaver: case ControlId::DisplaySleep: case ControlId::UserSwitch: case ControlId::VoiceMemos:
    case ControlId::QuickNote: case ControlId::ShowDesktop: case ControlId::TileLeftRight: case ControlId::TileQuarters:
    case ControlId::TileLeftQuarters: case ControlId::PrintCenter: case ControlId::Alarm: case ControlId::Stopwatch:
    case ControlId::Timer: case ControlId::Accessibility: case ControlId::Battery: case ControlId::SystemStats:
    case ControlId::TrackpadBattery:
        return true;
    default: return false;
    }
}

// ───────────────────────────── действия ─────────────────────────────

bool Controls::perform(ControlId id) {
    if (intercept && intercept(id)) return true;
    const ConnectivityState net = svc_.net ? svc_.net->state() : ConnectivityState{};
    switch (id) {
    case ControlId::WiFi:
        if (!net.hasWifi) openShellPath(L"ms-settings:network");
        else if (svc_.net) svc_.net->setWifi(!net.wifiOn);
        return true;
    case ControlId::Bluetooth:
        if (!net.hasBluetooth) openShellPath(L"ms-settings:bluetooth");
        else if (svc_.net) svc_.net->setBluetooth(!net.bluetoothOn);
        return true;
    case ControlId::Ethernet: {
        // Как Wi-Fi: выключить включённые адаптеры или включить выключенные (Windows спросит права администратора)
        if (net.ethernet.empty() || !svc_.net) {
            openShellPath(L"ms-settings:network-ethernet");
            return true;
        }
        const bool anyOn = std::any_of(net.ethernet.begin(), net.ethernet.end(), [](const EthernetAdapter& a) { return a.enabled; });
        for (const EthernetAdapter& a : net.ethernet)
            if (a.enabled == anyOn) svc_.net->setEthernet(a.alias, !anyOn);
        return true;
    }
    case ControlId::Appearance: {
        // [M] «Тёмный режим» — та же настройка, что «Оформление» в Системных настройках: тема Windows (за ней идёт вся
        // оболочка); выбранная там плитка «Светлое»/«Тёмное» меняется вместе с ним, «Автоматически» остаётся
        const bool dark = !isOn(ControlId::Appearance);
        setSystemDarkMode(dark);
        if (svc_.setUser && svc_.cfg && svc_.cfg->theme().appearance != "auto") svc_.setUser("theme.appearance", Json(dark ? "dark" : "light"));
        return true;
    }
    case ControlId::Focus: setFocusMinutes(doNotDisturbOn() ? 0 : -1); return true;
    case ControlId::AutohideDock:
        if (svc_.setUser && svc_.cfg) svc_.setUser("motion.dock.autohide.enabled", Json(!svc_.cfg->motion().dock.autohide));
        return true;
    case ControlId::Overview: sendKeys(parseKeys(L"Win+Tab")); break;
    case ControlId::Project: sendKeys(parseKeys(L"Win+P")); break;
    case ControlId::Calculator: launchApp(L"calc.exe"); break;
    case ControlId::Screenshot: sendKeys(parseKeys(L"Win+Shift+S")); break;
    // Win+PrtSc: снимок всего экрана сразу в «Изображения\Снимки экрана», экран на миг гаснет — как на Mac
    case ControlId::ScreenshotFull: sendKeys(parseKeys(L"Win+PrintScreen")); break;
    case ControlId::SnippingTool: launchPackaged(L"Microsoft.ScreenSketch_8wekyb3d8bbwe!App", L"ms-screenclip:"); break;
    // Запись экрана — «Ножницы» Windows 11 (Win+Shift+R): выбрать область или весь экран и записать
    case ControlId::RecordScreen: sendKeys(parseKeys(L"Win+Shift+R")); break;
    case ControlId::LockScreen: sys::lockScreen(); break;
    case ControlId::ScreenSaver: sys::startScreenSaver(); break;
    case ControlId::DisplaySleep: sys::displaySleep(svc_.appWindow); break;
    case ControlId::UserSwitch: sys::switchUser(); break;
    // Нет приложения (его можно удалить) — его страница в Microsoft Store, а не что-то другое
    case ControlId::VoiceMemos:
        launchPackaged(L"Microsoft.WindowsSoundRecorder_8wekyb3d8bbwe!App", L"ms-windows-store://pdp/?ProductId=9WZDNCRFHWKN");
        break;
    case ControlId::QuickNote: launchPackaged(L"Microsoft.MicrosoftStickyNotes_8wekyb3d8bbwe!App", L"notepad.exe"); break;
    case ControlId::ShowDesktop: sendKeys(parseKeys(L"Win+D")); break;
    case ControlId::TileLeftRight: sys::tileWindows(sys::TileLayout::LeftRight); break;
    case ControlId::TileQuarters: sys::tileWindows(sys::TileLayout::Quarters); break;
    case ControlId::TileLeftQuarters: sys::tileWindows(sys::TileLayout::LeftQuarters); break;
    case ControlId::PrintCenter: sys::openPrintQueue(); break;
    // «Часы» Windows открываются целиком: отдельных ссылок на будильник, таймер и секундомер у них нет
    case ControlId::Alarm: case ControlId::Stopwatch: case ControlId::Timer:
        launchPackaged(L"Microsoft.WindowsAlarms_8wekyb3d8bbwe!App", L"ms-windows-store://pdp/?ProductId=9WZDNCRFJ3PR");
        break;
    case ControlId::Accessibility: openShellPath(L"ms-settings:easeofaccess"); break;
    // «Мониторинг системы» у Mac — программа; у Windows — Диспетчер задач
    case ControlId::SystemStats: launchApp(L"taskmgr.exe"); break;
    case ControlId::TrackpadBattery: openShellPath(L"ms-settings:devices-touchpad"); break;
    case ControlId::Battery: openShellPath(sys::powerState().hasBattery ? L"ms-settings:batterysaver" : L"ms-settings:powersleep"); break;
    case ControlId::Magnifier: sys::setMagnifier(!isOn(id)); refresh(); return true;
    case ControlId::Narrator: sys::toggleNarrator(); refresh(); return true;
    case ControlId::OnscreenKeyboard: sys::setOnscreenKeyboard(!isOn(id)); refresh(); return true;
    case ControlId::LiveCaptions: sys::toggleLiveCaptions(); refresh(); return true;
    case ControlId::ColorFilters:
        if (!sys::toggleColorFilters()) openShellPath(L"ms-settings:easeofaccess-colorfilter");
        refresh();
        return true;
    case ControlId::StickyKeys: sys::setStickyKeys(!isOn(id)); refresh(); return true;
    default: break;
    }
    return false;
}

} // namespace tahoe
