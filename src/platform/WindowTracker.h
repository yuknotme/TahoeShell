#pragma once
#include "common.h"
#include "platform/AppIdentity.h"

#include <set>

namespace tahoe {

struct TrackedWindow {
    HWND hwnd = nullptr;
    AppIdentity app;
    bool minimized = false;
};

// Список окон «как на панели задач» (правила Alt+Tab). Источники событий:
// shell hook (создание/уничтожение/вспышка окна) и WinEvent (фокус, сворачивание, cloak).
// Никаких таймеров: пересканируем только по событию, не чаще одного раза за пачку сообщений.
class WindowTracker {
public:
    bool start(HWND messageWindow);
    void stop();
    // Вызывать из оконной процедуры messageWindow; true — сообщение обработано.
    bool handleMessage(UINT msg, WPARAM wp, LPARAM lp);

    void excludeWindow(HWND hwnd) { excluded_.insert(hwnd); }
    const std::vector<TrackedWindow>& windows() const { return windows_; }
    HWND foreground() const { return foreground_; }
    // Ключ приложения активного окна
    std::wstring foregroundAppKey() const;

    std::function<void()> onChanged;              // состав окон изменился
    std::function<void(HWND)> onFlash;            // окно просит внимания (FlashWindowEx)
    std::function<void(HWND)> onForeground;       // сменилось активное окно

    static bool isTaskbarWindow(HWND hwnd);

private:
    static void CALLBACK winEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD);
    void scheduleRescan();
    void rescan();

    HWND msgWnd_ = nullptr;
    UINT shellHookMsg_ = 0;
    std::vector<HWINEVENTHOOK> hooks_;
    std::vector<TrackedWindow> windows_;
    std::unordered_map<HWND, AppIdentity> identityCache_;
    std::set<HWND> excluded_;
    HWND foreground_ = nullptr;
    bool rescanPending_ = false;
};

} // namespace tahoe
