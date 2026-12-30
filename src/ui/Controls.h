#pragma once
#include "core/Config.h"

namespace tahoe {

class AudioService;
class BrightnessService;
class ConnectivityService;
class MediaService;
class DeviceLists;
class WindowTracker;
class SystemStats;

// Элементы управления Tahoe: всё, что можно положить в Пункт управления или в строку меню. Каталог (названия,
// разделы галереи, размеры, символы SF) и поведение — что включено, что написать на плитке, что сделать по клику.
// Где у Windows нет того же самого, — ближайшее честное действие Windows (docs/architecture.md → «Отличия от macOS»).
enum class ControlId {
    WiFi, Ethernet, NowPlaying, Bluetooth, Appearance, Overview, Project, Calculator, Screenshot, Focus, Display, Sound,
    Battery, LockScreen, ScreenSaver, DisplaySleep, UserSwitch, VoiceMemos, QuickNote, AutohideDock, ShowDesktop,
    TileLeftRight, TileQuarters, TileLeftQuarters, ScreenshotFull, SnippingTool, RecordScreen, PrintCenter, Alarm,
    Stopwatch, Timer, Accessibility, Magnifier, Narrator, ColorFilters, OnscreenKeyboard, StickyKeys, LiveCaptions,
    SystemStats, TrackpadBattery, Edit, None
};

// Размер в ячейках сетки Пункта управления: круг 1×1, плитка 2×1, квадрат 2×2, полоса 4×1
enum class ControlSize { Small, Medium, Large, Wide };
inline int sizeCols(ControlSize s) { return s == ControlSize::Small ? 1 : s == ControlSize::Wide ? 4 : 2; }
inline int sizeRows(ControlSize s) { return s == ControlSize::Large ? 2 : 1; }
const char* sizeKey(ControlSize s);
std::optional<ControlSize> sizeFromKey(std::string_view key);

// Как элемент себя ведёт и рисуется: кнопка (действие), переключатель (вкл./выкл.), ползунок, «Исполняется», батарея,
// показания «Системы» (кольца загрузки и температуры)
enum class ControlStyle { Button, Toggle, Slider, NowPlaying, Battery, Stats };

struct ControlInfo {
    ControlId id;
    const char* key;            // id в theme.controlCenter.modules и menuBar.controls
    const wchar_t* title;       // подпись в галерее
    const wchar_t* tileTitle;   // название на плитке 2×1 и квадрате 2×2 (короче подписи); nullptr — как title
    const char* category;       // раздел галереи
    const char* symbol;         // символ SF
    ControlStyle style;
    ControlSize size;           // размер по умолчанию (в Пункте управления)
    ControlSize gallerySize;    // в каком размере показан в разделе галереи
    unsigned sizes;             // допустимые размеры: биты 1 << ControlSize
    bool detail;                // клик по названию открывает подробную панель Пункта управления
};

// Раздел галереи: значок в боковой панели — цветной сквиркл с белым символом (как значки «Системных настроек»)
struct ControlCategory {
    const char* key;
    const wchar_t* title;
    const char* symbol;
    Color tint;
    Color glyph{1, 1, 1, 1};
    // Значок Mac [M] галерея (gallery-full.png): программа, пакет Настроек или системный тип (platform/AppleIcons);
    // нет в выгрузке — сквиркл цвета tint с символом
    const char* apple = nullptr;
};

const std::vector<ControlInfo>& controlCatalog();
const ControlInfo* controlInfo(ControlId id);
const ControlInfo* controlInfo(std::string_view key);
const std::vector<ControlCategory>& controlCategories();
// «Предложения» в начале галереи: элементы и размеры, в которых их предлагают
const std::vector<std::pair<ControlId, ControlSize>>& controlSuggestions();
inline bool sizeAllowed(const ControlInfo& c, ControlSize s) { return (c.sizes >> (int)s) & 1u; }

class Controls {
public:
    // Перехват действия элемента (true — сделано): «Таймер» и «Секундомер» открывают страницу таймера «Острова»
    std::function<bool(ControlId)> intercept;
    struct Services {
        AudioService* audio = nullptr;
        BrightnessService* brightness = nullptr;
        ConnectivityService* net = nullptr;
        MediaService* media = nullptr;
        DeviceLists* devices = nullptr;
        WindowTracker* tracker = nullptr;
        SystemStats* stats = nullptr;
        Config* cfg = nullptr;
        HWND appWindow = nullptr;
        // Запись в user.json (автоскрытие Dock); самопроверка подменяет на «только в памяти»
        std::function<void(const std::string& path, Json value)> setUser;
        // Заряд трекпада Apple (App: от помощника администратора): проценты (−1 — неизвестно) и заряжается ли (по кабелю)
        std::function<std::pair<int, bool>()> trackpadBattery;
    };
    void setServices(const Services& s) { svc_ = s; }
    const Services& services() const { return svc_; }

    bool isOn(ControlId id) const;
    bool doNotDisturbOn() const;
    void setFocusMinutes(int minutes); // -1 до отмены, 0 выключить
    // Элемент «используется» — для «Показывать во время использования» в строке меню [M] s8: Фокусирование включено, что-то
    // играет (Исполняется, Звук), подключён второй экран (Дисплей, Повтор экрана); у остальных — всегда
    bool inUse(ControlId id) const;
    static bool hasActiveMode(ControlId id); // есть ли у элемента выбор «во время использования»
    bool available(ControlId id) const;          // элемент работает на этом компьютере (Wi-Fi-модуль, Bluetooth)
    std::wstring tileTitle(ControlId id) const;  // заголовок плитки 2×1 («Wi-Fi», «Не беспокоить»)
    std::wstring subtitle(ControlId id) const;   // вторая строка плитки («Вкл.», имя сети); пусто — без неё
    std::string symbol(ControlId id) const;      // символ с учётом состояния (wifi.slash, battery.25 …)
    // Основное действие (клик по кругу, по значку плитки, по элементу в строке меню). Окна, которые нужно убрать
    // перед действием (Пункт управления), закрывает вызывающий; true — состояние могло измениться
    bool perform(ControlId id);
    // Действие уводит фокус в другое окно или программу (Пункт управления перед ним закрывается)
    bool leavesPanel(ControlId id) const;
    // Сбросить запомненное состояние (процессы лупы, экранного диктора…): после действия или при открытии панели
    void refresh() const { stamp_ = 0; }

private:
    void refreshStates() const;
    Services svc_;
    // Состояние, которое дорого узнавать (список процессов), — не чаще раза в секунду
    mutable ULONGLONG stamp_ = 0;
    mutable bool magnifier_ = false, narrator_ = false, osk_ = false, captions_ = false, colorFilters_ = false, sticky_ = false;
};

std::wstring ethernetSpeed(uint64_t bps); // «1 Гбит/с» — подпись плитки и панели Ethernet
// «45°» (температура, ° без C — как в строке меню и плитках macOS), «12 %»; неизвестно — «—»
std::wstring statsTemp(float celsius);
std::wstring statsLoad(float load);

// Тёмное оформление Windows для Пункта управления и строки меню
bool systemDarkMode();
void setSystemDarkMode(bool dark);

} // namespace tahoe
