#pragma once
#include "app/Tray.h"
#include "core/Config.h"
#include "core/RuntimeMetrics.h"
#include "platform/IconLoader.h"
#include "platform/Taskbar.h"
#include "platform/TrayHost.h"
#include "platform/WindowCapture.h"
#include "platform/MinimizeGate.h"
#include "platform/WindowTracker.h"
#include "render/Device.h"
#include "render/FrameClock.h"
#include "render/GlassRenderer.h"
#include "platform/AudioService.h"
#include "platform/AudioSpectrum.h"
#include "platform/BrightnessService.h"
#include "platform/ConnectivityService.h"
#include "platform/MediaService.h"
#include "platform/NativeMenus.h"
#include "platform/DeviceLists.h"
#include "platform/SteamTransfers.h"
#include "platform/SystemStats.h"
#include "platform/ClipboardHistory.h"
#include "platform/SearchService.h"
#include "platform/ScreenRecorder.h"
#include "platform/ClipboardTransfer.h"
#include "platform/MemoryWatch.h"
#include "platform/ResultJobs.h"
#include "ui/ControlCenter.h"
#include "ui/ControlGallery.h"
#include "ui/DesktopMenu.h"
#include "ui/DesktopBoard.h"
#include "ui/InfoWindow.h"
#include "ui/PinnedShot.h"
#include "ui/AboutWindow.h"
#include "ui/AppExpose.h"
#include "ui/MissionControl.h"
#include "ui/CaptureOverlay.h"
#include "ui/ViewOptionsWindow.h"
#include "ui/ControlGhost.h"
#include "ui/Controls.h"
#include "ui/Dock.h"
#include "ui/Island.h"
#include "ui/ScreenDim.h"
#include "ui/Spotlight.h"
#include "ui/AppSwitcher.h"
#include "ui/StackPopup.h"
#include "ui/WindowPreview.h"
#include "ui/TrayPins.h"
#include "ui/TrayPopup.h"
#include "ui/VolumeHud.h"
#include "ui/WindowTransition.h"
#include "ui/MenuBar.h"
#include "ui/MenuController.h"
#include "ui/MenuProvider.h"

namespace tahoe {

struct AppOptions {
    std::wstring configDir;
    std::wstring shaderDir;
    // Отладка: через 3 с после старта сохранить снимок Dock (и, если exitAfter, выйти)
    std::wstring snapshotPath;
    float hover = -1;      // имитировать курсор над Dock: доля ширины плашки 0..1
    int openMenu = -1;     // открыть меню строки меню с этим номером перед снимком
    bool exitAfter = false;
    std::wstring selfTestDir; // самопроверка: сценарии без настоящей мыши, снимки и журнал в эту папку
    std::wstring appearance;  // light | dark — оформление поверх настроек, только в памяти (проверка светлой/тёмной темы)
    std::wstring backdropImage; // --backdrop: стекло видит эту картинку вместо рабочего стола (сравнение с кадрами Mac)
    // --desktop-menu x,y[,folder|sort]: перед снимком открыть меню рабочего стола (фона, папки или с подменю
    // «Сортировать») левым верхним углом в точке — для сравнения с кадрами Mac; рядом — <снимок>-menu.txt с местом
    std::wstring desktopMenu;
    // --open-cc [wifi|sound|display|bluetooth]: перед снимком открыть Пункт управления (и подробную панель);
    // снимок — <снимок>-cc.png, место окна на экране — <снимок>-cc.txt
    std::wstring openCc;
    std::wstring lang; // --lang ru|en: язык интерфейса поверх настроек; самопроверка и снимки без него — русский
    std::wstring accent; // --accent: цвет акцента поверх настроек (только в памяти)
    std::wstring iconStyle; // --icon-style: стиль значков Apple поверх настроек (только в памяти)
    // --open-switcher [имя,имя…]: перед снимком открыть переключатель программ (эти программы в этом порядке — начало
    // имени, без разницы в регистре; «*» — все запущенные); снимок — <снимок>-switcher.png, место — <снимок>-switcher.txt
    std::wstring openSwitcher;
    std::wstring genieLabDir; // --genie-lab: проверка сворачивания без предупреждения (src/app/GenieLab), итог в эту папку
    std::wstring selfTestOnly; // --only genie,spotlight: из самопроверки — только эти разделы (по началу имени)
    bool noUser = false;       // --no-user: стандартные настройки config/ без личных (снимки для сравнения с Mac)
    // --open-island [compact|peek|expanded]: перед снимком показать «Остров» с примером песни (--island-art картинка —
    // её обложка); снимок — <снимок>-island.png. В конце: поля выше заполняются по порядку (main.cpp)
    std::wstring openIsland, islandArt, islandHover;
    // --island-demo [вид] [--demo-seconds N]: обычная работа (без снимка) с тем же примером в острове — музыка, полка,
    // уведомления — для живой проверки настоящим курсором и записью экрана. Уведомления и загрузки Windows не читаются (в
    // истории пользователя — личное), система не трогается (баннеры, клавиши громкости); выход — через N с (60)
    bool islandDemo = false;
    int demoSeconds = 60;
};

// Проверки (GenieLab.cpp): право вывести чужое окно вперёд — щелчок SendInput по своему окошку под неподвижным курсором.
// false — курсор двигают (под ним не наше окошко), не щёлкали
bool clickForForeground();

// Отметка «рабочий процесс сам выходит» (App::shutdown — выход по просьбе пользователя): именованное событие с номером
// процесса. Сторож (main.cpp → waitChild) видит её у процесса, зависшего при выходе, — завершает его и возвращает панель
// задач, но заново не запускает
inline std::wstring quitMarkName(DWORD pid) { return L"Local\\TahoeShell.Quitting." + std::to_wstring(pid); }

class App {
public:
    int run(const AppOptions& opts);

private:
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    LRESULT onMessage(UINT msg, WPARAM wp, LPARAM lp);
    bool init();
    void shutdown();
    void frame();
    void requestFrame();
    void reloadConfig();
    void appearanceChanged(bool wasDark);
    void restart(); // штатный выход с kExitRestart — watchdog запустит оболочку заново
    void syncAppStoreIcons(); // значки из App Store: поиск в фоне по переключателю (theme.appStoreIcons)
    void checkMonitors(bool force = false);
    void scheduleMonitorCheck(bool force = false);
    bool displayUpdating_ = false, displayPending_ = false, displayForce_ = false;
    unsigned displayRetries_ = 0, displayEpoch_ = 0;
    // «Системные настройки» (отдельный процесс, src/settings) на странице page
    void showSettings(const std::wstring& page = L"dock");
    // Команды «Системных настроек» оболочке (WM_COPYDATA 'TSHS', JSON): reload, editControls, quit, trayPin, exportTray,
    // desktopIcons. true — команда понята
    bool onShellCommand(const std::string& json);
    // «Рабочий стол и Dock»: активные углы, двойное нажатие на заголовок окна, нажатие на обои (WindowActions.cpp)
    void applyWindowPrefs();
    void hotCorner(int corner, bool enter);
    void titleDoubleClick(HWND hwnd);
    // Окно вот-вот свернут (кнопка «Свернуть», Win+↓, наше «Скрыть»): его картинка — на его месте, анимация Windows
    // выключена, «Джинн» свой (Dock::prepareMinimize); не свернули за timeoutMs — всё как было (будильник kTimerGenie)
    bool prepareMinimize(HWND hwnd, DWORD timeoutMs);
    LRESULT onWindowTransition(HWND hwnd, LPARAM what); // окно вот-вот появится или исчезнет (MinimizeGate) — ответ крючку
    LRESULT onMinimizing(HWND hwnd, bool foreign); // крючок сворачивания ждёт ответа (MinimizeGate) — tahoehook::Reply
    int gatePictures_ = 0;           // сколько раз шлюз поставил картинку заранее (самопроверка «minimize-hook»)
    void minimizeSoon(WPARAM kind, LPARAM point); // из хука: WM_APP_MINIMIZE_SOON
    void showDesktop(WORD key);                   // Win+key Проводнику (D — рабочий стол, M — свернуть все) после картинки активного окна
    static constexpr UINT_PTR kTimerGenie = 9;
    // Окна «поверх всех», на время «Джинна» опущенные в обычный слой (untopForGenie); вернуть — по kTimerRetop, когда
    // «Джинн» доиграл
    void untopForGenie(HWND minimizing);
    void retop(bool now = false); // now — и посреди «Джинна» (выход)
    std::vector<HWND> untopped_;
    static constexpr UINT_PTR kTimerRetop = 16;
    bool movingArmed_ = false; // активное окно тащат — анимации Windows у него включены (Dock::suspendArm)
    // Анимации Windows у активного окна после действия, которое анимирует она (развернуть, прилепить к краю, отпустить
    // перетаскиваемое окно), — включены ещё столько. [M] Начавшуюся анимацию их выключение не обрывает (--genie-lab,
    // max-short), а свёрнутое в это время окно Windows растворяет: было 0.7 с — Discord свернули через 0.4 с после
    // перетаскивания, и мелькнул «призрак» (видео пользователя)
    static constexpr DWORD kWindowsAnimateMs = 200;
    // [M] Кнопки «Свернуть», которые программы рисуют сами (WM_NCHITTEST там — HTCLIENT): Steam закрашивает окно чёрным,
    // едва её нажали, — раньше, чем Windows сообщит о сворачивании (видео пользователя: кадр чёрного окна с тенью). Где у
    // программы нажимали перед тем, как её окно свернулось без предупреждения, — запоминаем (minimize-buttons.json в
    // папке данных, точки — от правого верхнего угла окна, при 96 dpi), и нажатие там готовит «Джинна», как HTMINBUTTON
    struct ButtonPress {
        HWND root = nullptr;
        POINT pt{};      // где нажали (экранные координаты)
        RECT vis{};      // где было окно (видимая часть)
        UINT dpi = 96;
        ULONGLONG releasedAt = 0;
        bool learned = false; // подготовили по запомненной точке
        bool client = false;  // не по кнопкам Windows (HTCLIENT): может быть своя кнопка программы — подкладка
    };
    ButtonPress buttonPress_;
    std::unordered_map<std::wstring, std::vector<POINT>> minimizeButtons_; // программа (имя exe) → точки
    std::unordered_map<std::wstring, int> minimizeButtonMisses_;          // подряд подготовили зря
    bool minimizeButtonsLoaded_ = false;
    static std::wstring exeOf(HWND hwnd);
    void loadMinimizeButtons();
    void saveMinimizeButtons();
    bool matchMinimizeButton(const ButtonPress& press);
    void learnMinimizeButton(HWND minimized);
    void minimizeButtonMissed(HWND window);
    void wallpaperClick(POINT pt);
    void missionShortcut(int action);
    void bindMission();
    void bindBoard();
    void syncBoard();
    DesktopBoard board_;
    std::vector<std::pair<std::string,Json>> boardPending_;
    void toggleMission();
    std::vector<overview::Source> missionList() const;
    bool missionCommand(const MissionControl::Command& command);
    bool validMissionWindow(const overview::Source& source) const;
    void desktopKey(overview::Button action);
    struct MissionPosition {
        HWND hwnd=nullptr;
        DWORD pid=0;
        uint64_t id=0;
        WINDOWPLACEMENT placement{sizeof(WINDOWPLACEMENT)};
    };
    bool recallMission(std::vector<MissionPosition>& snapshot,bool undo);
    std::vector<MissionPosition> missionSave_,missionUndo_;
    uint64_t missionDisplays_=0;
    HWND missionFront_=nullptr;
    MissionControl mission_;
    std::string shortcutLog_;      // самопроверка: какие сочетания сработали (клавиш не жмём)
    std::unordered_map<HWND, RECT> filled_; // окна, «заполнившие экран» двойным нажатием, и их прежние места
    bool desktopRevealed_ = false; // рабочий стол открыт нажатием на обои — следующее нажатие вернёт окна
    std::string hotCornerLog_, wallpaperLog_; // самопроверка: что сделали бы углы и щелчок по обоям (клавиш не жмём)
    void runShellCommand(const std::string& json);       // то, что нельзя делать внутри WM_COPYDATA, — после него
    bool exportTray(const std::wstring& path);           // значки трея для «Строки меню» в настройках: JSON + PNG
    void onTrayCommand(UINT cmd);
    void showAppMenu();
    void toggleControlCenter(MenuBar* bar);
    // Галерея «Изменить элементы управления»: Пункт управления в режиме правки + окно галереи + затемнение экрана
    void startEditingControls();
    void finishEditingControls();
    void saveModules(std::vector<ModuleSlot> slots);              // набор модулей Пункта управления → user.json
    void setMenuBarControl(ControlId id, bool present);           // элемент в строке меню: добавить / убрать
    void showAddControlMenu(ControlId id, ControlSize size, POINT anchor);
    void showModuleMenu(ControlId id, ControlSize current, POINT at); // правая кнопка на модуле Пункта управления
    void showInfo(const std::wstring& parsing);                     // «Свойства» объекта (меню рабочего стола)
    void showAbout();                                               // «Об этом компьютере» — на мониторе под курсором
    Backdrop* deskBackdrop(const MonitorInfo& monitor);            // фон «только рабочий стол» монитора (создаёт при нужде)
    // «Показать все окна» (ui/AppExpose): окна программы на мониторе этого Dock; повторно — закрыть
    void showAppWindows(Dock& dock, const std::vector<HWND>& windows);
    void showFrontAppWindows(); // окна активной программы (сочетание, угол экрана)
    void galleryDrag(ControlGallery::Drag drag, ControlId id, ControlSize size, POINT screen);
    void menuBarControl(MenuBar* bar, ControlId id, const RECT& icon);
    void updateStats(); // опрашивать датчики «Системы», только пока её показания где-то видны
    // Заряд трекпада Apple: спрашивать (помощник администратора, MinimizeGate::requestBattery), только пока плитка видна
    void updateTrackpadBattery();
    int trackpadBattery_ = -1;     // %; −1 — неизвестно
    bool trackpadCharging_ = false; // по кабелю
    bool trackpadPolling_ = false;
    void controlsStateChanged();                                  // состояния элементов сменились — перерисовать их везде
    MenuBar* barAt(POINT screen) const;
    bool menuPlaceAt(POINT screen, MonitorInfo& monitor, Backdrop*& backdrop) const; // меню у точки — и где нет строки меню
    void toggleTrayPopup(MenuBar* bar);
    // Меню значка трея — нашим стеклом (src/app/TrayMenus.cpp, platform/NativeMenus)
    void trayPress(MenuBar* bar, bool inPopup, const TrayIcon& icon, bool right, const RECT& rect);
    void trayRelease(const TrayIcon& icon, bool right);
    void onNativeMenu(WPARAM event, uint64_t token);
    std::vector<MenuItem> trayMenuItems(const std::vector<NativeMenuItem>& items, const std::vector<int>& path, uint64_t token);
    void openTrayMenu(std::vector<MenuItem> items);
    void trayMenuClosed();
    struct TrayMenu {
        uint64_t token = 0;   // ожидание меню программы (NativeMenus::arm)
        uint64_t uid = 0;     // чей значок
        bool right = false;
        bool shown = false;   // наше меню открыто для него
        bool chosen = false;  // выбран пункт программы — её меню закроет само выполнение
        MenuBar* bar = nullptr; // строка меню значка; nullptr — значок в полосе под шевроном
        bool inPopup = false;
        RECT icon{};          // экранный прямоугольник значка
    };
    TrayMenu trayMenu_;
    bool openingTrayMenu_ = false;
    NativeMenus nativeMenus_;
    void trayLayoutChanged(); // значки или закрепление поменялись
    void adoptMinimized();    // свёрнутые мимо Dock окна — миниатюры-заглушки (Dock::adoptMinimized)
    std::unordered_map<HWND, ULONGLONG> minimizedSeen_; // свёрнутое окно — с какого времени (GetTickCount64)
    void trayCheck();         // наше окно трея — первое (иначе значки идут мимо); значки закрывшихся программ — прочь
    void scheduleTrayResync();
    void hookExplorerShow();  // следить за показом панели Explorer (и после его перезапуска — с новым процессом)
    void updateLayers();      // окна экрана → слои составного фона; какие захваты окон нужны
    void updateLayersOnce();
    bool trackLiveMove();     // окно двигают — его место для стекла сверяем каждый кадр
    HWND liveWindow_ = nullptr;
    RECT liveRect_{};
    bool updatingLayers_ = false, layersAgain_ = false;
    void toggleSpotlight();
    void bindSearchTools();
    spot::Snapshot searchContext() const;
    bool performSearchCommand(const spot::Plan& command,const spot::Snapshot& shown);
    void searchPowerDue();
    void searchFeedback(std::wstring text);
    spot::Countdown searchPower_;
    static constexpr UINT_PTR kTimerSearchPower=86;
    HWND searchTarget_=nullptr;
    uint64_t searchOrder_=0;
    DWORD searchPid_=0;
    void registerSpotlightHotkey();
    bool retrySpotlightHotkey(); // сочетание из настроек занять; занято — будильник на новую попытку
    std::wstring spotlightHotkey_; // сочетание Spotlight, которое пытаемся занять
    // Переключатель программ (Alt+Tab, app/SwitcherActions.cpp): клавиша из хука, программы по порядку использования,
    // выбранная — вперёд
    void appSwitcherKey(WPARAM key);
    std::vector<AppSwitcher::App> switcherApps(const MonitorInfo& monitor);
    void activateSwitcherApp(const AppSwitcher::App& app);
    void showSpotlightApps(); // Spotlight → «Программы» (как «Приложения» у Mac Tahoe вместо Launchpad)
    void runSpotlightAction(const std::string& action);
    void showVolumeHud();
    MenuBar* primaryBar() const;                   // строка меню основного монитора
    MenuBar* barFor(HMONITOR monitor) const;       // строка меню монитора (нет — основная)
    IslandEvents islandEvents_;
    void syncEventSources();
    void collectAccessories();
    void sendIslandEvent(EventSource s,DeviceNames now);
    void syncIslandServices();                     // источники «Острова» (уведомления, загрузки, микрофон) — по настройкам
    void syncBannerOverride();                      // замена баннеров только после успешного чтения
    void keyboardChanged(WPARAM what);             // Caps Lock или, может быть, раскладка (WM_APP_KEYBOARD)
    void checkLayout();                            // сменилась ли раскладка активного окна с начала сочетания — подсказка
    void refreshKeyboardLayout(bool force = false);
    void showKeyboardLayouts(MenuBar* bar);
    HKL menuLayout_ = nullptr;
    void mediaKey(DWORD vk, bool fine);            // клавиша громкости или музыки, которую Windows не получила (WM_APP_MEDIAKEY)
    ULONGLONG mediaKeyAt_ = 0;                     // когда её нажимали: сигнал громкости — один, из mediaKey
    // «Снимок экрана» в острове (docs/architecture.md → «Снимок экрана в острове»): how — 0 «вживую» (плашка в острове, разметка
    // на замёрзшем экране), 1 — область «отпустил — снимок» (Win+Shift+4), 2 — весь экран под курсором сразу, 4 — активное окно
    // сразу, 5 — прошлая область сразу. Замёрзший экран (freezeScreens, остров исключён из захвата) → «вживую» или выбор →
    // снимок → файл, буфер обмена, баннер в острове; «Запись области» плашки — запись экрана (ScreenRecorder) до «стоп»
    enum class CaptureState { Idle, Freezing, Choosing, Live, Recording };
    struct Captured { WPARAM tag=0; std::vector<FrozenScreen> frames; };
    struct CaptureSaved {
        std::wstring path,where;
        ClipboardTransfer clip;
        bool ok=false,banner=true,movie=false;
    };
    ResultJobs<Captured> freezeJobs_;
    ResultJobs<CaptureSaved> shotWrites_;
    std::unique_ptr<CaptureSaved> clipboardWrite_;
    SerialJobs recentWrites_{SerialJobs::Apartment::MTA};
    CaptureState captureState_ = CaptureState::Idle;
    int captureHow_ = 0;
    CaptureOverlay::Pick capturePick_;
    CaptureOverlay captureOverlay_;
    std::wstring captureSavedForTest_;             // самопроверка: куда лёг последний снимок
    void beginCapture(int how, UINT delayMs = 0);  // delayMs — сначала уйти Пункту управления, Spotlight
    void captureFreeze(WPARAM tag);                // tag 1 — для выбора, 2 — после таймера (снимок как есть)
    void captureFrozen(WPARAM tag, std::vector<FrozenScreen>& frames);
    void capturePicked(const CaptureOverlay::Pick& pick);
    void finishCapture(std::vector<uint8_t> bgra, UINT w, UINT h);
    void captureSaved(std::unique_ptr<CaptureSaved> result,bool superseded=false);              // файл записан (WM_APP_CAPTURE_SAVED): буфер обмена и баннер
    void cancelCapture();
    void captureKey(WPARAM what, LPARAM vk);       // из хука (WM_APP_CAPTURE_KEY) или от помощника администратора (шлюз)
    // Идёт выбор снимка: Esc, Return, Пробел — наши (хук оболочки и, над окнами администратора, хук помощника)
    void setCaptureSession(bool on);
    void syncCaptureGate();                        // что брать помощнику администратора (свойство шлюза)
    bool captureSessionOn_ = false;
    bool captureTimer(UINT_PTR id);                // будильники снимка (WM_TIMER); false — не его
    void setCaptureOption(const char* key, Json value);
    ScreenRecorder recorder_;
    std::wstring recordWhere_;                     // подпись баннера записи («Сохранена в …»)
    std::wstring recordSavedForTest_;              // самопроверка: куда легла последняя запись
    // «Вживую» [≈ Kadr; пользователь 04.11]: Print Screen, Win+Shift+S — замёрзший экран, окно под курсором, разметка поверх
    // выделенного, плашка со всеми инструментами и действиями в острове; «Копировать» и «Сохранить» — закрыть и подсказка
    struct LiveRecent {
        std::wstring path;          // PNG в папке данных (recent)
        Island::LiveThumb thumb;
    };
    static constexpr size_t kLiveRecentMax = 25;   // [≈ Kadr] сколько недавних хранить
    std::vector<LiveRecent> liveRecents_;          // новые первыми
    bool liveRecentsLoaded_ = false;
    int liveColor_ = 0;                            // цвет из палитры плашки (между снимками помнится)
    Island::LiveState liveShown_;                  // что плашка показывает сейчас (обновлять — только при перемене)
    void openLive(std::vector<FrozenScreen>& frames);
    Island::LiveState liveStateNow();
    void liveState();                              // разметка поменялась — плашке
    void liveLoadRecents();
    void liveSendRecents();
    void liveRemember(const std::vector<uint8_t>& bgra, UINT w, UINT h); // в «Недавние»
    void liveFinish();                             // замёрзший экран и плашка уходят
    bool liveExport(std::vector<uint8_t>& bgra, UINT& w, UINT& h);
    void liveCopy();
    void liveSave(bool as);
    void livePin();
    void liveOcr();
    void liveRecord();
    void liveRecent(int index);
    void liveAction(Island::LiveAction a, int value);
    bool liveKey(UINT vk, bool ctrl, bool shift);  // клавиши замёрзшего экрана, которые не взяла разметка
    void startRecording(const CaptureOverlay::Pick& pick);
    void stopRecording();
    void recordDone();                // WM_APP_RECORD_DONE
    // Перенесённое из Kadr (docs/architecture.md → «Снимок экрана в острове»): закреплённые снимки, текст со снимка (Windows
    // OCR), перевод, файл и буфер обмена
    std::vector<std::unique_ptr<PinnedShot>> pins_;
    void pinShot(std::vector<uint8_t> bgra, UINT w, UINT h, std::optional<RECT> at = std::nullopt);
    // Картинка — в файл (path не пуст, .png или .jpg; перезаписывается) и (или) в буфер обмена; кодирование — в фоне
    void exportShot(std::vector<uint8_t> bgra, UINT w, UINT h, std::wstring path, bool clipboard);
    bool copyText(const std::wstring& text);       // текст — в буфер обмена (самопроверка — только в журнал теста)
    void shotText(const std::wstring& path);       // «Скопировать текст» баннера: распознать файл, текст — в буфер
    void textFound(WPARAM tag, LPARAM scan);       // WM_APP_TEXT_FOUND: 0 — в буфер обмена, иначе разметке «вживую» с этим номером
    void translated(WPARAM tag, LPARAM result);    // WM_APP_TRANSLATED
    void captureColor(const std::wstring& hex);    // C при лупе — цвет в буфер
    bool loadShot(const std::wstring& path, std::vector<uint8_t>& bgra, UINT& w, UINT& h); // картинка файла (WIC)
    std::wstring copiedForTest_;                   // самопроверка: что ушло бы в буфер обмена текстом
    bool captureEnabled() const;                   // снимки — наши (иначе «Ножницы» Windows)
    bool systemTouchAllowed() const;               // самопроверка и снимки систему не трогают (реестр, хук клавиш)
    // Раскладка активного окна в начале сочетания клавиш (первая из Shift, Alt, Ctrl, Win, Пробел нажата): с ней сравнивается
    // раскладка после отпускания. [M 03.11] Раньше — с запомненной у потока после прошлой проверки: первая смена в окне (после
    // запуска оболочки, в каждом новом окне) не показывалась, а раскладка, сменённая без клавиш, давала ложную подсказку
    DWORD chordTid_ = 0;
    HKL chordHkl_ = nullptr;
    bool layoutCheckPending_ = false;
    bool framePumping_ = false;                    // кадр из цикла перетаскивания (Island::pumpFrame) — не входить второй раз
    bool layoutRetry_ = false;                     // раскладка ещё та же — проверить ещё раз чуть позже (одна попытка)
    void syncIsland();                             // «Остров» — на основном мониторе, под ним место в строке меню
    bool openMediaApp(const std::wstring& appId);  // программа, которая играет, — вперёд (нет её окна — false)
    void setCcActive(bool active);                 // меню значка TahoeShell (стеклянное)
    void setUserFlag(const std::string& path, bool value);
    std::wstring autostartCommand() const;
    void watchFiles();
    void createDisplays(std::vector<MonitorInfo> monitors);
    void destroyDisplays();
    void updateAppMenus(HWND foreground);
    // «Погружение» (theme.immersive): строка меню продолжает развёрнутое окно под собой, Dock уступает активному
    // развёрнутому окну. Пересчёт — по событиям окон (смена активного, сдвиг/разворот, состав окон), не по таймеру
    void updateImmersive();
    HWND maximizedUnderBar(const MenuBar& bar) const; // развёрнутое окно сразу под строкой меню, иначе nullptr
    HWND activeAppWindow() const;                     // активное окно программы (свои окна оболочки — мимо)
    bool immersiveWaiting_ = false; // строка меню ждёт первого кадра развёрнутого окна под собой (составной фон)
    Backdrop* backdropFor(HMONITOR monitor);
    void startSelfTest();
    void startGenieLab(); // src/app/GenieLab.cpp
    void runSelfTestStep();

    AppOptions opts_;
    HWND wnd_ = nullptr;
    Config cfg_;
    RuntimeSampler runtime_;
    Device dev_;
    GlassRenderer glass_;
    IconLoader icons_;
    WindowTracker tracker_;
    Taskbar taskbar_;
    FrameClock clock_;
    Dock dock_; // главный Dock: на мониторе dockMonitor_ (основном или куда переехал); у него переключатель, снимки, проверки
    // Dock на остальных мониторах (theme.dock.monitor = "all"): такие же, список закреплённых общий; окно, свёрнутое на
    // мониторе, уходит в его Dock (dockFor)
    std::vector<std::unique_ptr<Dock>> extraDocks_;
    Dock::Env dockEnv(Dock* dock);
    void syncExtraDocks();
    template <class F> void forDocks(F&& f) {
        f(dock_);
        for (auto& d : extraDocks_) f(*d);
    }
    // Dock, которому принадлежит окно: где его миниатюра или картинка «Джинна», иначе — Dock монитора окна (свёрнутое —
    // где оно стояло), иначе главный
    Dock& dockFor(HWND window);
    Dock& dockOn(HMONITOR monitor); // Dock этого монитора, иначе главный
    HWND topAppWindowOn(HMONITOR monitor) const; // верхнее окно программы на мониторе
    // Активное окно: анимации Windows у него выключены заранее (Dock::armMinimize) — в Dock его монитора, у остальных
    // Dock — ни у кого (хук мыши знает одно такое окно)
    void armActive(HWND window);
    std::vector<Dock*> dockEdgeDocks_; // Dock каждой зоны края (nullptr — зона переезда Dock на другой монитор)
    MenuController menus_;
    MenuProvider provider_;
    TrayHost trayHost_;
    void publishMotion(CloseResult state);
    uint32_t motionCount_ = 0;
    bool sessionLocked_ = false;
    bool lockScreen_=false,disconnected_=false;
    MemoryWatch memory_;
    bool trimIdle_=false;
    void setSessionLocked(bool locked);
    WindowTransition transition_;                        // открытие и закрытие окон программ, как у Mac
    MinimizeGate gate_;                                  // крючок сворачивания в программах (hook/) спрашивает оболочку
    WindowCaptures captures_;                            // захваты окон под панелями (составной фон) и активного окна
    AudioService audio_;
    AudioSpectrum spectrum_;                             // звук по частотам для волны «Острова»
    NotificationService notices_;                        // уведомления Windows для «Острова»
    SteamTransfers steamTransfers_;
    bool steamOn_=false;
    DownloadWatcher downloadWatch_;                      // папка «Загрузки» для «Острова»
    PrivacyWatcher privacyWatch_;                        // микрофон и камера для «Острова»
    bool noticesOn_ = false, downloadsOn_ = false, privacyOn_ = false, bannersOn_ = false;
    BrightnessService brightness_;
    ConnectivityService net_;
    MediaService media_;
    Controls controls_;                                  // элементы управления: Пункт управления, галерея, строка меню
    ControlCenter cc_;
    ControlGallery gallery_;
    DesktopMenu desktopMenu_;                            // правый клик по рабочему столу — меню Finder
    std::vector<std::unique_ptr<InfoWindow>> infos_;     // окна «Свойства» (по одному на объект, как в Finder)
    AboutWindow about_;                                  // «Об этом компьютере» (меню-логотип)
    AppExpose expose_;                                   // «Показать все окна»
    std::vector<std::pair<Backdrop*, int>> exposeRegions_; // область «весь монитор» в фоне рабочего стола — для expose_
    std::vector<std::pair<HMONITOR, std::unique_ptr<Backdrop>>> wallBackdrops_; // фон «только обои» для его цвета фона
    // Мониторы, чьи фоны из wallBackdrops_ ещё с прежними обоями (обои сменились — WM_SETTINGCHANGE): перечитать при
    // следующем обращении (deskBackdrop), а не при каждом
    std::vector<HMONITOR> wallStale_;
    ViewOptionsWindow viewOptions_;                      // «Параметры вида» рабочего стола
    QuickLookWindow quickLook_;                          // «Быстрый просмотр»
    GlassPopup::Env popupEnv_{};
    ControlGhost ghost_;
    ScreenDim dim_;
    bool editingControls_ = false;
    int softFrames_ = 0; // столько кадров шаг анимаций короткий (App::frame)
    MenuBar* ccBar_ = nullptr;                           // строка меню, под значком которой открыт Пункт управления
    VolumeHud hud_;
    Island island_;                                      // вырез вверху экрана с тем, что сейчас происходит
    StackPopup stack_;
    WindowPreview preview_; // окна программы над значком Dock при наведении (theme.dock.windowPreviews)
    Dock* previewWarmDock_ = nullptr; // другой монитор не сбрасывает ожидание у этого значка
    std::vector<HWND> previewWarm_; // окна программы, над значком которой ждёт курсор, — их захваты уже идут
    TrayPins trayPins_;
    TrayPopup trayPopup_;
    Spotlight spotlight_;
    AppSwitcher switcher_;
    MonitorInfo switcherMonitor_;
    // Когда окно (или рабочий стол) последний раз становилось активным — порядок программ в переключателе
    std::unordered_map<HWND, uint64_t> activeAt_;
    uint64_t activeTick_ = 0, desktopAt_ = 0;
    // Самопроверка: свои программы вместо запущенных; выбор только записывается (настоящие окна не трогаем)
    std::function<std::vector<AppSwitcher::App>()> switcherTestApps_;
    std::string switcherLog_;
    float islandWidth_ = 0;                              // самопроверка острова: ширина на прошлом шаге (сравнить на следующем)
    SearchService search_;
    ClipboardHistory clipboard_;                         // журнал буфера обмена Windows — Spotlight → «Буфер обмена»
    DeviceLists devices_;
    SystemStats stats_;                                  // «Система»: загрузка и температура (опрос — пока видно)
    std::vector<MonitorInfo> monitors_;
    std::vector<std::unique_ptr<Backdrop>> backdrops_;  // по одному захвату на монитор
    std::vector<std::unique_ptr<MenuBar>> bars_;
    HWND menuWindow_ = nullptr;
    HWND testWindow_ = nullptr;                          // окно самопроверки сворачивания                          // для какого окна построены меню
    Tray tray_;
    HWINEVENTHOOK explorerShowHook_ = nullptr;
    DWORD explorerPid_ = 0;
    UINT taskbarCreatedMsg_ = 0, safeUpdateMsg_ = 0;
    ULONGLONG trayResyncAt_ = 0;     // когда последний раз просили приложения заново зарегистрировать значки
    HANDLE configWatch_ = INVALID_HANDLE_VALUE;
    HANDLE shaderWatch_ = INVALID_HANDLE_VALUE;
    HANDLE userWatch_ = INVALID_HANDLE_VALUE;
    std::deque<std::pair<std::string,std::string>> shellCommands_;
    FILETIME shaderTime_{};
    MonitorInfo dockMonitor_;
    // Край экрана у Dock (хук мыши): зона 0 — у самого Dock, дальше — тот же край других мониторов (переезд Dock туда,
    // как у Mac). dockEdgeMonitors_ — монитор каждой зоны; dockMoveTo_ — куда переехать, если курсор задержится
    std::vector<HMONITOR> dockEdgeMonitors_;
    HMONITOR dockMoveTo_ = nullptr;
    void updateDockEdges();
    void moveDockTo(HMONITOR monitor);

    LARGE_INTEGER freq_{}, lastTick_{};
    // Провалы кадров во время «Джинна» — в журнал с тем, что занимало поток (App::frame, App::run): самое долгое
    // сообщение между кадрами и работа самого кадра
    struct SlowMessage {
        double ms = 0;
        UINT msg = 0;
        WPARAM wp = 0;
        HWND hwnd = nullptr;
    } slowest_;
    double lastWork_ = 0;     // работа прошлого кадра, мс
    double peekMs_ = 0;       // в PeekMessage с прошлого кадра (присланные синхронно сообщения и события там), мс
    struct SlowPart {
        double ms = 0;
        const char* name = "";
    } slowPart_, lastSlowPart_; // самая долгая часть кадра (этого и прошлого)
    int hitchLogs_ = 0;       // строк о провалах за текущий «Джинн» (не засорять журнал)
    int genieFrames_ = 0;     // кадров «Джинна» и их время — итог в журнал, когда он кончился
    double genieTime_ = 0, genieWorst_ = 0;
    bool genieWas_ = false;
    // Статистика кадров для оверлея
    int frameCount_ = 0;
    double statTime_ = 0, statWork_ = 0, statWorkMax_ = 0;
    std::wstring fpsText_;
    bool quitting_ = false;
    int exitCode_ = 0; // код выхода процесса (kExitDeviceLost — watchdog запустит заново)
    // Запуск закончен (Dock, строки меню и службы созданы). До этого системные уведомления о смене экранов
    // и настроек не обрабатываем: они приходят вложенно (SHAppBarMessage ждёт Explorer и прокачивает сообщения),
    // а Dock ещё не создан — так TahoeShell падал при запуске
    bool ready_ = false;
    struct TestStep { int delayMs; std::function<void()> fn; };
    std::vector<TestStep> testSteps_;
    size_t testIndex_ = 0;
    HANDLE prefsTest_ = nullptr;                         // самопроверка «Системных настроек» (отдельный процесс)
    int prefsWaits_ = 0;
    bool dockSawSettings_ = false;
    std::string testLog_;
    int testPass_ = 0, testFail_ = 0;
};

} // namespace tahoe
