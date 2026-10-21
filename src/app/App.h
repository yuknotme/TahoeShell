#pragma once
#include "app/Tray.h"
#include "core/Config.h"
#include "platform/IconLoader.h"
#include "platform/Taskbar.h"
#include "platform/TrayHost.h"
#include "platform/WindowCapture.h"
#include "platform/WindowTracker.h"
#include "render/Device.h"
#include "render/FrameClock.h"
#include "render/GlassRenderer.h"
#include "platform/AudioService.h"
#include "platform/BrightnessService.h"
#include "platform/ConnectivityService.h"
#include "platform/MediaService.h"
#include "platform/DeviceLists.h"
#include "platform/SearchService.h"
#include "ui/ControlCenter.h"
#include "ui/Dock.h"
#include "ui/SettingsWindow.h"
#include "ui/Spotlight.h"
#include "ui/StackPopup.h"
#include "ui/TrayPins.h"
#include "ui/TrayPopup.h"
#include "ui/VolumeHud.h"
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
};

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
    void checkMonitors(bool force = false);
    void showSettings(SettingsWindow::PaneId pane = SettingsWindow::PaneId::Dock);
    void onTrayCommand(UINT cmd);
    void showAppMenu();
    void toggleControlCenter(MenuBar* bar);
    void toggleTrayPopup(MenuBar* bar);
    void trayLayoutChanged(); // значки или закрепление поменялись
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
    void runSpotlightAction(const std::string& action);
    void showVolumeHud();
    void setCcActive(bool active);                 // меню значка TahoeShell (стеклянное)
    void setUserFlag(const std::string& path, bool value);
    std::wstring autostartCommand() const;
    void watchFiles();
    void createDisplays();
    void destroyDisplays();
    void updateAppMenus(HWND foreground);
    Backdrop* backdropFor(HMONITOR monitor);
    void startSelfTest();
    void runSelfTestStep();

    AppOptions opts_;
    HWND wnd_ = nullptr;
    Config cfg_;
    Device dev_;
    GlassRenderer glass_;
    IconLoader icons_;
    WindowTracker tracker_;
    Taskbar taskbar_;
    FrameClock clock_;
    Dock dock_;
    MenuController menus_;
    MenuProvider provider_;
    TrayHost trayHost_;
    WindowCaptures captures_;                            // захваты окон под панелями (составной фон) и активного окна
    AudioService audio_;
    BrightnessService brightness_;
    ConnectivityService net_;
    MediaService media_;
    ControlCenter cc_;
    VolumeHud hud_;
    StackPopup stack_;
    TrayPins trayPins_;
    TrayPopup trayPopup_;
    Spotlight spotlight_;
    SearchService search_;
    DeviceLists devices_;
    SettingsWindow settings_;
    std::vector<MonitorInfo> monitors_;
    std::vector<std::unique_ptr<Backdrop>> backdrops_;  // по одному захвату на монитор
    std::vector<std::unique_ptr<MenuBar>> bars_;
    HWND menuWindow_ = nullptr;
    HWND testWindow_ = nullptr;                          // окно самопроверки сворачивания                          // для какого окна построены меню
    Tray tray_;
    HWINEVENTHOOK explorerShowHook_ = nullptr;
    DWORD explorerPid_ = 0;
    UINT taskbarCreatedMsg_ = 0;
    ULONGLONG trayResyncAt_ = 0;     // когда последний раз просили приложения заново зарегистрировать значки
    HANDLE configWatch_ = INVALID_HANDLE_VALUE;
    HANDLE shaderWatch_ = INVALID_HANDLE_VALUE;
    FILETIME shaderTime_{};
    MonitorInfo dockMonitor_;

    LARGE_INTEGER freq_{}, lastTick_{};
    // Статистика кадров для оверлея
    int frameCount_ = 0;
    double statTime_ = 0, statWork_ = 0, statWorkMax_ = 0;
    std::wstring fpsText_;
    bool quitting_ = false;
    struct TestStep { int delayMs; std::function<void()> fn; };
    std::vector<TestStep> testSteps_;
    size_t testIndex_ = 0;
    std::string testLog_;
    int testPass_ = 0, testFail_ = 0;
};

} // namespace tahoe
