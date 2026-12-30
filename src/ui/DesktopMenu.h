#pragma once
#include "platform/DesktopShell.h"
#include "platform/Monitors.h"
#include "platform/StaThread.h"
#include "ui/MenuModel.h"

#include <condition_variable>

namespace tahoe {

class MenuController;
class MenuBar;
class Backdrop;

// Правый клик по рабочему столу — меню Finder из macOS Tahoe вместо меню Windows [M] rec17.
// У фона: «Новая папка · Свойства · Сменить обои… · Изменить виджеты… · Сортировать › · Очистить · Расставить › ·
// Показать параметры вида»; у значка: «Открыть · Переместить в Корзину · Свойства · Переименовать (у нескольких —
// «Переименовать 3 объекта…») · Сжать ·
// Дублировать · Создать псевдоним · Быстрый просмотр · Скопировать · Поделиться… · Настроить папку… · Быстрые
// действия › · терминал». Всё — настоящие действия Windows. Полное меню Windows со сторонними пунктами (7-Zip,
// «Отправить», «Создать») — в подменю «Меню Windows»; Shift+правый клик — меню Windows как было.
// С Проводником говорят два своих потока (рабочий стол и меню Windows): интерфейс не ждёт его ни мгновения.
class DesktopMenu {
public:
    struct Env {
        HWND appWindow = nullptr;
        MenuController* menus = nullptr;
        // Монитор под точкой и его фон стекла (false — мониторов нет): меню встаёт у щелчка, даже где нет строки меню
        std::function<bool(POINT, MonitorInfo&, Backdrop*&)> placeAt;
        std::function<void()> requestFrame;
    };
    // Что под правым кликом (собирает поток рабочего стола)
    struct Context {
        uint64_t serial = 0;
        POINT point{};
        bool ok = false;                // рабочий стол найден
        std::vector<desk::Item> items;  // выделенные значки; пусто — клик по фону
        desk::ViewInfo view;
        std::wstring desktopPath;
        bool clipboardFiles = false;
        bool widgets = false;           // «Виджеты» Windows установлены
        HWND owner = nullptr;           // окно рабочего стола — владелец окон Windows (подтверждение, ход операции)
    };
    std::function<void(const std::wstring& parsing)> onGetInfo;               // окно «Свойства»
    std::function<void()> onViewOptions;                                      // «Показать параметры вида»
    std::function<void(const std::vector<std::wstring>& parsing)> onQuickLook; // «Быстрый просмотр»

    std::function<std::vector<MenuItem>()> boardOptions;
    void init(const Env& env);
    void shutdown();
    // Правый клик по рабочему столу (из хука): выделить, как Windows, и открыть меню. keyboard — клавиша меню или
    // Shift+F10: меню для выделенного, у первого выделенного значка (без выделения — у курсора)
    void rightClick(POINT screen, bool keyboard = false);
    // Есть ли значок под точкой (экран) — ответ в поток интерфейса (щелчок по обоям: «Показывать Рабочий стол»)
    void iconAt(POINT screen, std::function<void(bool icon)> done);
    // Самопроверка: что под кликом — без Проводника (false — «рабочий стол не отвечает»: ответа не будет)
    std::function<bool(Context& c)> testContext;
    std::function<void(bool keyboard)> testReplay; // самопроверка: вместо повтора клика для Windows (SendInput)
    int testWatchFired() const { return watchFired_; } // сколько раз сторож отдал клик Windows
    void testBlock(DWORD ms) { desk_.post([ms] { Sleep(ms); }, "test block"); } // поток рабочего стола занят, как с Проводником, что не отвечает
    void onWorker(LPARAM data); // WM_APP_DESKTOP: задача потока интерфейса от потоков рабочего стола
    // Проводник не отвечает (задача идёт или ждёт в очереди дольше kNoMenuMs) — правый клик хук сразу отдаёт Windows
    bool busy() const { return desk_.stuckFor(kNoMenuMs); }
    // Хук отдал правый клик Windows (reason 1 — поток интерфейса не отвечал, 2 — поток рабочего стола занят): в журнал
    void passedToWindows(int reason);
    // [M] Второй ПК пользователя: правый клик иногда «залипал» — ни нашего меню, ни меню Windows. Меню щелчка не открылось
    // за столько мс (Проводник не ответил, поток рабочего стола занят, монитора нет) — щелчок повторяется для Windows, в
    // журнал — на каком шаге застряло. Меню обычно открывается за 10–60 мс
    static constexpr UINT kNoMenuMs = 700;

    // Меню по данным (без Проводника) — его же проверяет самопроверка
    std::vector<MenuItem> build(const Context& c);

    // Вид рабочего стола (поток рабочего стола)
    void setSort(desk::SortKey key, bool keep);
    void setAutoArrange(bool on);
    void setSnapToGrid(bool on);
    void setIconSize(int px);
    void setIconsHidden(bool hidden);
    void cleanUp();
    void viewInfo(std::function<void(desk::ViewInfo)> done); // текущий вид → в поток интерфейса

    // Самопроверка: меню Windows для фона (сколько пунктов верхнего уровня, −1 — не пришло)
    int testNativeBackground(DWORD timeoutMs);

private:
    struct NativeItem {
        std::wstring text, shortcut;
        UINT id = 0;
        bool separator = false, disabled = false, checked = false;
        std::vector<NativeItem> children;
    };
    void postUi(std::function<void()> fn);
    void openMenu(const Context& c);
    static void CALLBACK watchTimer(HWND hwnd, UINT, UINT_PTR id, DWORD);
    void watchFired();
    void giveToWindows(bool keyboard); // щелчок (или клавишу меню) — Windows, как без TahoeShell
    // Меню Windows для клика serial — собрать (если ещё нет) и отдать done в потоке меню Windows (пусто — недоступно)
    void requestNative(uint64_t serial, std::function<void(const std::vector<NativeItem>&)> done);
    std::vector<MenuItem> convert(const std::vector<NativeItem>& src, uint64_t serial, POINT at);
    void runOp(std::function<void()> op); // отдельный поток с COM: действия с файлами, которые могут идти долго
    // Отдельный поток со своим видом рабочего стола: ожидание Проводника (новый значок появляется через 0.1–1.5 с)
    // не держит поток рабочего стола — правый клик в это время открывает меню сразу
    void viewOp(std::function<void(desk::View&)> op);
    void newFolder(POINT at);
    void rename(std::vector<int> indexes); // один — поле имени под ним; несколько — как F2 Проводника
    void selectAfter(std::vector<std::wstring> paths);
    void invokeNative(uint64_t serial, UINT id, POINT at);
    void invokeNativeText(uint64_t serial, std::vector<std::wstring> texts, POINT at);
    void buildNative(uint64_t serial, std::vector<int> indexes); // поток меню Windows
    static std::vector<NativeItem> readMenu(IContextMenu* cm, HMENU menu, int depth);
    static const NativeItem* findText(const std::vector<NativeItem>& items, const std::vector<std::wstring>& texts);

    Env env_;
    mutable StaThread desk_{"desktop"}, native_{"shell-menu"};
    desk::View viewD_, viewN_;   // по одному на поток: прокси Проводника привязаны к своему потоку
    std::atomic<uint64_t> serial_{0};  // номер последнего правого клика (старые задачи потоков пропускаются)
    // Сторож (поток интерфейса): клик, меню которого ещё не открылось; докуда дошёл последний клик (для журнала)
    struct Pending {
        uint64_t serial = 0;
        POINT point{};
        bool keyboard = false;
        ULONGLONG at = 0;
    };
    Pending pending_;
    std::atomic<int> stage_{0};
    int watchFired_ = 0;
    HWND loggedList_ = nullptr;        // поток рабочего стола: его окна уже описаны в журнале
    // Меню Windows: собирает поток native_ — только когда нужно (его расширения запускают служебные процессы Windows,
    // и та показывает курсор «загрузки»). nclick_ / nindexes_ — для какого клика и каких значков
    std::mutex nmutex_;
    std::condition_variable ncv_;
    uint64_t nclick_ = 0;
    std::vector<int> nindexes_;
    uint64_t nserial_ = 0;
    bool nready_ = false;
    std::vector<NativeItem> ntree_;
    ComPtr<IContextMenu> ncm_;   // только в потоке native_
    HMENU nmenu_ = nullptr;      // только в потоке native_
};

} // namespace tahoe
