#pragma once
#include "app/Tray.h"
#include "core/Config.h"
#include "platform/IconLoader.h"
#include "platform/Taskbar.h"
#include "platform/WindowTracker.h"
#include "render/Device.h"
#include "render/FrameClock.h"
#include "render/GlassRenderer.h"
#include "ui/Dock.h"

namespace tahoe {

struct AppOptions {
    std::wstring configDir;
    std::wstring shaderDir;
    // Отладка: через 3 с после старта сохранить снимок Dock (и, если exitAfter, выйти)
    std::wstring snapshotPath;
    float hover = -1;      // имитировать курсор над Dock: доля ширины плашки 0..1
    bool exitAfter = false;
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
    void checkMonitors();
    void onTrayCommand(UINT cmd);
    void watchFiles();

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
    Tray tray_;
    HWINEVENTHOOK explorerShowHook_ = nullptr;
    UINT taskbarCreatedMsg_ = 0;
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
};

} // namespace tahoe
