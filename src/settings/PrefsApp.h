#pragma once
#include "core/Config.h"
#include "platform/AudioService.h"
#include "platform/BrightnessService.h"
#include "platform/ConnectivityService.h"
#include "platform/DeviceLists.h"
#include "platform/WindowCapture.h"
#include "render/Device.h"
#include "render/FrameClock.h"
#include "render/GlassRenderer.h"
#include "settings/PrefsWindow.h"
#include "ui/MenuController.h"

namespace tahoe::prefs {

// Запуск: TahoeShell.exe --app settings [--pane <id>] [--config …] [--shaders …]
//   снимок: … --snapshot out.png [--backdrop обои.png] [--appearance light|dark] --exit-after
//   самопроверка: … --self-test <папка>
struct LaunchOptions {
    std::wstring configDir, shaderDir;
    std::wstring pane;          // страница: wifi, general/about, … (или ms-settings:… — переводится)
    std::wstring row;           // строка на странице (подсветить)
    std::wstring snapshot;
    int snapshotDelay = 1500;   // мс до снимка
    std::wstring backdrop;
    std::wstring appearance;
    std::wstring lang;          // --lang ru|en (снимки и проверки без него — по-русски, как записи Mac)
    std::wstring accent;        // --accent: цвет акцента поверх настроек (только в памяти)
    std::wstring iconStyle;     // --icon-style: стиль значков Apple поверх настроек (только в памяти)
    std::wstring selfTest;
    std::wstring at;            // --at x,y[,высота]: левый верхний угол окна и высота (снимки для сравнения с кадрами Mac)
    float scroll = 0;           // --scroll pt: прокрутка содержимого (снимки)
    float sideScroll = 0;       // --side-scroll pt: прокрутка списка боковой панели (снимки)
    std::wstring hold;          // --hold x,y: нажать и держать кнопку мыши в этой точке окна, pt (снимок зажатой ручки)
    std::wstring click;         // --click x,y или row:<строка>: нажать и отпустить (лист или меню, которые открывает кнопка)
    bool inactive = false;      // --inactive: снимок окна не в фокусе
    std::wstring dumpPages;     // --dump-pages <файл>: все страницы и строки с текущими значениями
    float uiScale = 0;          // --ui-scale 1.25: масштаб поверх настроек (проверка 125/150 %)
    std::wstring verifyWrites;  // --verify-writes <файл>: запись настроек «туда и обратно» (PrefsVerify.cpp)
    std::wstring clickAll;      // --click-all <файл>: нажать все кнопки всех страниц в «песочнице» (PrefsClickAll.cpp)
    std::wstring bench;         // --bench <файл>: замер плавности — прокрутка и изменение высоты окна (PrefsWindow::bench)
    bool exitAfter = false;
};

int runSettingsApp(const LaunchOptions& opts);
// ms-settings:… или наш id → id страницы (пусто — такой страницы нет)
std::string pageForUri(const std::wstring& uri);

class PrefsApp;

// Всё, что нужно описаниям панелей: настройки TahoeShell, службы Windows, окно (листы, переходы, обновление)
struct Ctx {
    PrefsApp* app = nullptr;
    Config* cfg = nullptr;
    PrefsWindow* win = nullptr;
    mutable std::string pageId;       // страница, которую строят (у «notifications/app:<id>» — с параметром)
    std::string param() const {       // часть id после «:»
        const size_t p = pageId.find(':');
        return p == std::string::npos ? std::string{} : pageId.substr(p + 1);
    }
    // Настройка TahoeShell (user.json) + оболочка перечитывает
    void setUser(const std::string& path, Json value) const;
    // Несколько ключей разом — одно обновление страницы и оболочки (каждое перестраивает страницу)
    void setUsers(std::vector<std::pair<std::string, Json>> values) const;
    const Theme& theme() const { return cfg->theme(); }
    const Motion& motion() const { return cfg->motion(); }
    // Команда основной оболочке (WM_COPYDATA окну TahoeShell.App): reload, editControls, quit, trayPin …
    bool shell(const std::string& json) const;
    bool shellRunning() const;
    void refresh() const;
    void navigate(const std::string& page) const;
    void sheet(Sheet s) const;
    void alert(std::wstring title, std::wstring message, std::vector<Sheet::Button> buttons, Icon icon = {}) const;
    // Честный аналог: открыть раздел «Параметров» Windows
    void openWindows(const std::wstring& uri) const;
    void open(const std::wstring& target, const std::wstring& args = {}) const;
    AudioService& audio() const;
    ConnectivityService& net() const;
    DeviceLists& devices() const;
    BrightnessService& brightness() const;
    std::wstring exePath() const;
};

struct PaneDef {
    std::string id;
    std::wstring title;
    Icon icon;
    int group = 0;
    std::function<bool()> visible;                  // раздел есть на этом компьютере (Трекпад, Аккумулятор…)
    std::vector<std::wstring> keywords;             // для поиска
};

// Регистрация панелей (Panes*.cpp)
struct Registry {
    std::vector<PaneDef> panes;                                     // разделы боковой панели по порядку
    std::map<std::string, std::function<Page(const Ctx&)>> pages;   // все страницы, и подстраницы тоже
    std::map<std::string, std::string> parent;                      // подстраница → раздел боковой панели
    void page(const std::string& id, std::function<Page(const Ctx&)> build, const std::string& parentId = {}) {
        pages[id] = std::move(build);
        if (!parentId.empty()) parent[id] = parentId;
    }
};
void registerSidebar(Registry& r);       // разделы боковой панели по порядку (PanesIndex.cpp)
void registerShellPanes(Registry& r);    // TahoeShell: Рабочий стол и Dock, Строка меню, Spotlight
void registerMediaPanes(Registry& r);    // Дисплеи, Обои, Оформление, Звук
bool updatesAvailable();                 // Центр обновления что-то нашёл (строка-предложение в боковой панели)
void registerNetworkPanes(Registry& r);  // Wi-Fi, Bluetooth, Сеть
void registerSystemPanes(Registry& r);   // Основные и подстраницы, Дисплеи, Обои, Оформление, Звук, Энергия…
void registerPeoplePanes(Registry& r);   // учётная запись, пользователи, пароль, конфиденциальность…
void registerDevicePanes(Registry& r);   // клавиатура, мышь, принтеры, игры…
void registerGallery(Registry& r);       // «test/gallery» — все элементы управления (самопроверка, сравнение с Mac)

class PrefsApp {
public:
    int run(const LaunchOptions& opts);

    // Для Ctx
    Config cfg_;
    PrefsWindow win_;
    std::wstring configDir_, shaderDir_;
    AudioService& audio();
    ConnectivityService& net();
    DeviceLists& devices();
    BrightnessService& brightness();
    void requestFrame();
    // user.json записан: настройки перечитываются сразу, а шрифты, оболочка и страница — следом, когда кнопка доделала
    // своё (запись идёт посреди её вызова); path — что поменяли (оформление перечитывается, только если нужно)
    void userChanged(const std::string& path = {});

    // Цель обхода всех кнопок (PrefsClickAll.cpp)
    struct ClickTarget {
        std::string row;        // строка (или группа — у ссылки в заголовке группы)
        int part = 0;           // 0 — сама строка, 1 — «ⓘ», 2 — ссылка под подписью, 3 — ссылка заголовка группы, 4 — кнопка внизу
        int index = -1;         // номер группы / кнопки внизу
        std::wstring label;
        bool inSheet = false;   // строка листа, который открыла предыдущая цель
    };
private:
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    static void CALLBACK winEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD);
    LRESULT onMessage(UINT msg, WPARAM wp, LPARAM lp);
    bool init();
    void applyTextRendering();
    void shutdown();
    void frame();
    void createBackdrops(std::vector<MonitorInfo> displays);
    void checkDisplays();
    bool displaysPending_ = false;
    unsigned displayRetries_ = 0;
    void updateLayers();
    Backdrop* backdropFor(HMONITOR monitor);
    std::vector<PrefsWindow::SideItem> sideItems();
    Page build(const std::string& id);
    std::vector<PrefsWindow::SearchHit> search(const std::wstring& q);
    void buildSearchIndex();
    void openPage(const std::wstring& pane, const std::wstring& row);
    void startSelfTest();
    void runSelfTestStep();
    void dumpPages(const std::wstring& path);      // PrefsVerify.cpp
    void verifyWrites(const std::wstring& path);

    void applyUserChange();
    void applyLanguage();          // язык интерфейса сменился (theme.language, таблица перевода) — заголовок окна, страница
    uint64_t langGen_ = 0;
    bool userPending_ = false, designPending_ = false;
    FILETIME userTime_{};          // наша последняя запись user.json — наблюдатель за файлом её пропускает
    FILETIME userSeen_{};          // время user.json, которое уже видел наблюдатель (с запуска — загруженное)

    LaunchOptions opts_;
    HWND wnd_ = nullptr;           // скрытое окно приложения: IPC, службы, захваты
    Device dev_;
    GlassRenderer glass_;
    FrameClock clock_;
    MenuController menus_;
    WindowCaptures captures_;
    std::vector<MonitorInfo> monitors_;
    std::vector<std::unique_ptr<Backdrop>> backdrops_;
    std::vector<HWINEVENTHOOK> hooks_;
    bool layersPending_ = false, updatingLayers_ = false;
    Registry reg_;
    Ctx ctx_;
    AudioService audio_;
    ConnectivityService net_;
    DeviceLists devices_;
    BrightnessService brightness_;
    bool audioOn_ = false, netOn_ = false, devicesOn_ = false, brightnessOn_ = false;
    struct IndexEntry {
        std::string page, row;
        std::wstring title, where, text;   // text — всё, по чему ищем (нижний регистр)
    };
    std::vector<IndexEntry> index_;
    bool indexed_ = false;
    uint64_t indexLang_ = 0; // lang::generation() индекса: сменился язык — перестроить
    LARGE_INTEGER freq_{}, lastTick_{};
    bool quitting_ = false;
    int exitCode_ = 0;   // kExitDeviceLost — runSettingsApp запустит окно заново на той же странице
    int snapshotWaits_ = 0;           // снимок ждёт загрузки картинок (по 150 мс)
    HANDLE userWatch_ = INVALID_HANDLE_VALUE;
    HANDLE configWatch_ = INVALID_HANDLE_VALUE; // папка config: theme.json, motion.json
    // Самопроверка
    struct TestStep { int delayMs; std::function<void()> fn; };
    std::vector<TestStep> testSteps_;
    size_t testIndex_ = 0;
    std::string testLog_;
    int testPass_ = 0, testFail_ = 0;
    void check(bool ok, const char* what);
    // Обход всех кнопок (PrefsClickAll.cpp)
    struct ClickAll {
        static constexpr UINT_PTR kTimer = 8;  // таймер окна приложения (1–7 — в PrefsApp.cpp)
        std::wstring path;
        std::string log;
        std::vector<std::string> pages;
        size_t page = 0;
        std::vector<ClickTarget> targets;
        size_t target = 0;
        int phase = 0;          // 0 — открыть страницу, 1 — нажать цель, 2 — посмотреть, что вышло
        std::wstring sheetTitle;    // лист, по строкам которого идём
        size_t sheetDepth = 0;
        // До нажатия: сколько было листов, какая страница, где кончался журнал (строки песочницы после — от нажатия)
        size_t sheetsBefore = 0;
        std::string pageBefore;
        size_t logBefore = 0;
        bool menuSeen = false;      // после нажатия открылось меню выбора
        std::wstring contentBefore; // подписи и значения страницы — изменилась ли она на месте
        int clicks = 0, sheets = 0, navigations = 0, blocked = 0, menus = 0, problems = 0;
    } ca_;
    void startClickAll();
    void clickAllStep();
    void clickAllNote(const std::string& line);
};

} // namespace tahoe::prefs
