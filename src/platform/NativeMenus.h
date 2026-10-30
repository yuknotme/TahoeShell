#pragma once
#include "common.h"
#include "platform/StaThread.h"

#include <atomic>
#include <mutex>

namespace tahoe {

// Пункт меню Win32 другой программы (прочитан из её открытого меню)
struct NativeMenuItem {
    std::wstring title;      // без «&» подсказок клавиш
    std::wstring shortcut;   // после табуляции («Ctrl+O») — как написала программа
    bool separator = false;
    bool enabled = true;
    bool checked = false;
    bool submenu = false;
    bool ownerDraw = false;  // рисует сама программа (текста нет) — такое меню нашим не показать
    std::vector<NativeMenuItem> children; // подменю (прочитано заранее, после WM_INITMENUPOPUP его владельцу)
};

// Контекстное меню значка трея — нашим стеклянным меню (docs/architecture.md → «Меню значков трея»).
// Программа открывает своё меню Win32 как обычно (TrackPopupMenu); окно меню (#32768) уводится за край экрана сразу
// после создания — до показа, ни кадра на экране; пункты читаются (MN_GETHMENU, GetMenuItemInfo; подменю —
// после WM_INITMENUPOPUP владельцу меню, как перед их открытием), App показывает их своим меню. Выбранный пункт
// выполняет само меню программы: подменю открываются MN_SELECTITEM + →, пункт — MN_DBLCLK; программа получает свою
// команду (TPM_RETURNCMD или WM_COMMAND) ровно как от щелчка. Ничего не выбрали — Esc меню программы. [M] Прототип
// 29.10.2026 (две программы, TrackPopupMenu с TPM_RETURNCMD и без, ленивое подменю): окно меню создано через 1 мс после
// вызова; пункты и подменю выполняются, серые — нет, Esc отменяет. Снимки области экрана каждые ~2 мс: не прятать — меню
// видно на 16–17 снимках из 21; увести синхронным SetWindowPos при создании — 0 из 21 (5 прогонов из 5); асинхронным
// (SWP_ASYNCWINDOWPOS) — 1 кадр в 4 прогонах из 5. Поэтому — синхронно: поток ждёт, пока поток меню программы его примет.
// Меню не Win32 после правого щелчка (Chromium/Electron: Discord; CEF: Steam; WPF: EarTrumpet) — через UI Automation
// (platform/ForeignMenu): окно меню при появлении получает пустую область (SetWindowRgn) — на экране его нет, а дерево
// доступности живо (увести за край нельзя: Chromium считает такое окно закрытым и не отдаёт пункты Steam); пункты
// читаются, меню программы закрывается (Esc; Steam — только потерей фокуса), App показывает наше. Выбор — повтором:
// щелчок по значку ещё раз, меню снова спрятано, у пункта Invoke. [M] Прототип 29.10.2026 (Discord, Steam, EarTrumpet;
// снимки места меню каждые ~8 мс): без пряток меню видно 150–550 мс; пустая область — ни одного изменённого снимка,
// пункты читаются за 20–70 мс (Steam в первый раз включает доступность — дерево пустое ~0.1–0.5 с). Область снимается,
// когда окно скрылось (Steam показывает одно и то же окно меню снова). Telegram (своё меню на Qt) пунктов не отдаёт —
// его меню показывается как есть. Меню, нарисованные программой (owner-draw), — тоже как были.
// Все вызовы в чужое меню и хуки событий — в своём потоке: окно меню прячется, даже пока поток интерфейса рисует кадр.
class NativeMenus {
public:
    enum class Event : WPARAM {
        Opened = 1,  // меню программы перехвачено — пункты готовы (take)
        Foreign,     // меню перехватить нельзя (нарисовано программой) — оставлено на экране как есть
        Closed,      // меню программы закрылось само (программа или Windows) — наше закрыть
        Silent,      // за время ожидания программа не показала ни меню, ни окна
        Responded,   // программа ответила не меню Win32 (своё окно, меню Qt / Chromium) — ничего не делаем
    };

    void start(HWND notify); // notify получает WM_APP_NATIVEMENU (wParam — Event, lParam — номер ожидания)
    void stop();
    // Щелчок по значку программы pid: ждать её меню (или любое меню #32768, открытое за это время другим её процессом)
    // ms миллисекунд. anchor — где встанет наше меню (туда же — меню программы, если его не показать нашим).
    // right — правый щелчок: меню не Win32 тоже ловим (UI Automation); replayClick — тот же щелчок ещё раз (из любого
    // потока): им выбранный пункт такого меню выполняется. Возвращает номер ожидания (lParam событий)
    uint64_t arm(DWORD pid, POINT anchor, int ms, bool right = false, std::function<void()> replayClick = {});
    // Кнопку отпустили: если меню так и не было — ждать ещё ms, потом Silent / Responded
    void settle(uint64_t token, int ms);
    // Пункты перехваченного меню; false — ожидание token уже не текущее
    bool take(uint64_t token, std::vector<NativeMenuItem>& items);
    // Выбрать пункт: путь индексов от верхнего меню (подменю → пункт)
    void invoke(uint64_t token, std::vector<int> path);
    // Закрыть меню программы без выбора (наше закрыли щелчком мимо, Esc)
    void cancel(uint64_t token);
    // Самопроверка: окон меню программ с нашей пустой областью сейчас; пунктов меню не Win32 выполнено
    int testConcealed() const { return concealed_; }
    int testChosen() const { return chosen_; }

private:
    struct Capture {
        uint64_t token = 0;
        DWORD pid = 0;
        POINT anchor{};
        ULONGLONG until = 0;
        HWND menu = nullptr;           // верхнее окно меню программы
        DWORD menuThread = 0;
        std::vector<HWND> levels;      // открытые окна меню: [0] — верхнее, дальше — подменю (при выполнении пункта)
        bool opened = false, done = false, responded = false, reading = false;
        bool extended = false;         // окно меню создано без показа — ждём дольше один раз
        std::vector<NativeMenuItem> items;
        // Меню не Win32 (UI Automation)
        bool right = false;
        std::vector<DWORD> pids;       // процессы программы: меню Steam рисует его дочерний steamwebhelper
        HWND foreign = nullptr;        // окно такого меню — с пустой областью, пока наше
        bool uia = false;              // пункты прочитаны через UI Automation: выбор — повторным щелчком
        bool replaying = false;        // повторный щелчок: выполнить пункт replayPath, как только меню появится
        std::vector<int> replayPath;
        std::vector<std::wstring> replayTitles;
        std::function<void()> replayClick;
    };
    // Окна меню с нашей пустой областью: вернуть её, когда окно скроется (Steam показывает это же окно снова)
    struct Hidden {
        HWND hwnd = nullptr;
        ULONGLONG since = 0;
        bool released = false; // меню уже не наше — область снимаем, как только оно скрылось (или через kStuckMs)
        bool shown = false;    // было на экране: скрылось после этого — закрылось. До показа (Chromium создаёт окно меню
                               // невидимым и показывает через 3–8 мс) «невидимое» ещё не значит «закрытое»
    };
    static void CALLBACK onEvent(HWINEVENTHOOK, DWORD event, HWND hwnd, LONG idObject, LONG idChild, DWORD thread, DWORD time);
    void handle(DWORD event, HWND hwnd, LONG idObject);
    void hook(DWORD pid);
    void unhook();
    void finish(Event e, bool notify = true);
    void post(Event e, uint64_t token);
    bool readMenu(HWND menuWindow);
    void step(); // выполнение пункта: следующий уровень пути
    void startTimer(int ms);
    void cancelNow();
    void placeAtAnchor(HWND hwnd); // окно меню программы — на экран у значка (не нашим меню)
    static void hideWindow(HWND hwnd);
    // Меню не Win32
    bool foreignCandidate(HWND hwnd) const; // всплывающее окно программы поверх всех — похоже на меню
    void conceal(HWND hwnd);                 // пустая область: окна нет на экране, а дерево доступности живо
    void reveal(HWND hwnd);                  // вернуть окну его вид (меню не прочитать — пусть будет своё)
    void release(HWND hwnd);                 // меню уже не наше: область снять, когда оно скроется
    void serviceRegions();
    void readForeign();                      // прочитать пункты (или выполнить пункт при повторе) в потоке UI Automation
    void closeForeign(HWND hwnd);            // закрыть меню программы: Esc, не помогло — фокус прежнему окну
    void replay();

    StaThread thread_{"traymenu"};
    HWND notify_ = nullptr;
    mutable std::mutex mutex_;
    Capture cap_;                     // в потоке traymenu; items и token — под mutex_
    uint64_t nextToken_ = 1;
    std::vector<HWINEVENTHOOK> hooks_;
    // Выполнение пункта: куда идём и на каком уровне
    std::vector<int> path_;
    size_t pathAt_ = 0;
    UINT_PTR timer_ = 0;
    HWND stuckMenu_ = nullptr; // закрываем меню программы: если Esc не помог — WM_CANCELMODE владельцу
    DWORD stuckThread_ = 0;
    std::vector<Hidden> regions_;
    UINT_PTR regionTimer_ = 0;
    HWND previousForeground_ = nullptr; // активное окно до щелчка: ему фокус, если меню программы не закрылось Esc
    HWND closing_ = nullptr;
    std::atomic<int> concealed_{0}, chosen_{0};
};

} // namespace tahoe
