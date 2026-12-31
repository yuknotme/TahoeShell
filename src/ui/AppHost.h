#pragma once
#include "core/Config.h"
#include "platform/Monitors.h"
#include "platform/WindowCapture.h"
#include "render/Backdrop.h"
#include "render/Device.h"
#include "render/FrameClock.h"
#include "render/GlassRenderer.h"
#include "ui/AppWindow.h"
#include "ui/MenuController.h"

namespace tahoe {

// Процесс окна-приложения Tahoe с несколькими окнами (Finder и следующие; «Системные настройки» — с одним окном, у них
// своё settings/PrefsApp): всё, что у окон общее, — здесь, в одном экземпляре на процесс. Устройство D3D и
// DirectComposition, стекло, часы кадров (FrameClock), меню, захваты окон под стеклом и фон стекла по мониторам, скрытое
// окно приложения (IPC, смена мониторов и оформления, будильники).
//
// Окна (ui/AppWindow) — список: каждый кадр — такт всех окон, потом рисование каждого в свою поверхность (Surface), и
// один Commit композитору на кадр (Device::flushCommit после кадра) — сколько бы окон ни было, кадр не ждёт обновления
// экрана по разу на окно (docs/architecture.md → «Вывод кадров»). Окно, у которого ничего не меняется, кадр не рисует;
// в простое — ни одного кадра.
//
// Слои фона стекла (updateLayers) — окна экрана в z-порядке: свои окна — тоже слои (их видят меню над ними, а стекло
// своего окна — только окна ниже него, Backdrop::setRegionOwner). Стекло верхнего своего окна над нижним своим — пока
// через захват WGC, как над чужим (свои текстуры без захвата — прототип П9, docs/finder-app.md §7)
//
// Подложки и захваты нужны при видимом окне. Когда свёрнуты все окна,
// после короткой паузы освобождаем подложки и ресурсы устройства.
// Последнее закрытое окно завершает процесс. См. docs/v289.md.
class AppHost {
public:
    struct Options {
        std::wstring configDir, shaderDir;
        const wchar_t* appClass = L"TahoeShell.AppHost"; // класс скрытого окна приложения (по нему его находит второй запуск)
        std::wstring title;                               // заголовок скрытого окна
        const char* logTag = "app";
        std::wstring backdrop;    // --backdrop: стекло видит эту картинку вместо обоев (снимки)
        std::wstring appearance;  // --appearance light|dark — только в памяти
        std::wstring lang;        // --lang ru|en — только в памяти
        float uiScale = 0;        // --ui-scale
        bool tool = false;        // снимок или самопроверка: язык по умолчанию — русский (как записи Mac)
    };

    AppHost() = default;
    AppHost(const AppHost&) = delete;
    AppHost& operator=(const AppHost&) = delete;
    ~AppHost();

    bool init(const Options& o);
    void shutdown();
    // Главный цикл: кадры по часам, сообщения, наблюдение за config/ (числа подбираются на лету). До quit()
    int run();
    void quit(int code = 0);

    // Окружение окна w (до его create): общее устройство, стекло, меню, фон его монитора; меню над окном — снимок окна
    AppWindow::Env env(AppWindow* w);
    // Окно создано (create) — в кадр и в слои фона. remove — окно уходит (до destroy): безопасно и посреди кадра
    // (onClosed приходит из такта окна) — кадр идёт по своей копии списка. Само окно приложение удаляет позже (сообщением)
    void add(AppWindow* w);
    void remove(AppWindow* w);
    const std::vector<AppWindow*>& windows() const { return windows_; }
    bool owns(HWND h) const;
    AppWindow* windowFor(HWND h) const;
    // Свои окна в z-порядке (верхнее первым) — «Окно» строки меню, следующее окно по ⌘`
    std::vector<AppWindow*> zOrder() const;

    void requestFrame();
    void updateLayers();
    MonitorInfo monitorUnderCursor() const;

    Config& cfg() { return cfg_; }
    Device& dev() { return dev_; }
    MenuController& menus() { return menus_; }
    HWND hwnd() const { return wnd_; }
    const Options& options() const { return opts_; }
    uint64_t frames() const { return frames_; } // самопроверка: сколько кадров было (в простое — ни одного)
    // Своих окон на экране нет: захваты остановлены, за чужими окнами не следим (а без окон — и фона стекла нет)
    bool idle() const { return idle_; }
    size_t captureCount() const { return captures_.count(); }
    size_t backdropCount() const { return backdrops_.size(); }

    // Свои сообщения скрытого окна приложения (WM_COPYDATA, свои будильники с номерами от 16): true — обработано
    std::function<bool(UINT msg, WPARAM wp, LPARAM lp, LRESULT& result)> onMessage;
    std::function<void()> onConfigReloaded; // theme.json / motion.json перечитаны

private:
    static LRESULT CALLBACK wndProc(HWND, UINT, WPARAM, LPARAM);
    static void CALLBACK winEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD);
    LRESULT handle(UINT msg, WPARAM wp, LPARAM lp);
    void frame();
    void createBackdrops();
    Backdrop* backdropFor(HMONITOR monitor);
    // Лениво (см. выше): окно на экране — слежение и слои; окон на экране нет — через срок захватов всё выключить
    static void CALLBACK ownEventProc(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD, DWORD);
    void wake();
    void scheduleIdleCheck();
    void checkIdle();
    void startWatchingWindows();
    void stopWatchingWindows();
    void releaseBackdrops();
    void updateBackdrops(); // пересобрать фон стекла (кадры захватов, обои) — только пока своё окно на экране
    void trimMemory();

    // Будильники скрытого окна: 1–15 — свои (приложению — с 16)
    static constexpr UINT_PTR kTimerLayers = 1, kTimerConfig = 2, kTimerIdle = 3;

    Options opts_;
    Config cfg_;
    Device dev_;
    GlassRenderer glass_;
    FrameClock clock_;
    MenuController menus_;
    WindowCaptures captures_;
    std::vector<MonitorInfo> monitors_;
    std::vector<std::unique_ptr<Backdrop>> backdrops_;
    std::vector<HWINEVENTHOOK> hooks_;
    std::vector<AppWindow*> windows_;
    HWND wnd_ = nullptr;
    HANDLE configWatch_ = INVALID_HANDLE_VALUE;
    bool layersPending_ = false, updatingLayers_ = false;
    bool inited_ = false;
    bool idle_ = true;          // своих окон на экране нет (до первого окна — тоже)
    bool trimmed_ = false;      // память устройства уже возвращена (до следующего окна)
    HWINEVENTHOOK ownHook_ = nullptr; // свои окна свернули и развернули (WinEvent своего процесса)
    LARGE_INTEGER freq_{}, lastTick_{};
    int exitCode_ = 0;
    uint64_t frames_ = 0;
};

} // namespace tahoe
