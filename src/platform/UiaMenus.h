#pragma once
#include "common.h"

// Меню программы через UI Automation — у программ, чья строка меню не Win32 (Qt: OBS, Krita; WPF, WinForms, WinUI:
// «Блокнот»). Всё — в своём потоке (многопоточный COM, как советует UI Automation): вызовы в чужой процесс ждут его
// ответа, а у зависшей программы — до тайм-аута. Ответы (done) приходят в этом потоке, переслать их в поток интерфейса — дело вызывающего.
// [M] Qt и WinUI отдают пункты меню только раскрытого меню: чтобы прочитать «Файл», его раскрывают на время чтения
// (на 0.1–0.2 с всплывает настоящее меню программы — под нашим) и закрывают. Выполнение пункта — так же: раскрыть
// путь к нему и нажать (Invoke) — срабатывает настоящая команда программы.
namespace tahoe::uiamenu {

struct Item {
    std::wstring title;
    std::wstring accel;      // сочетание из программы («Ctrl+S»), если она его сообщает
    bool separator = false;
    bool enabled = true;
    bool checked = false;
    bool submenu = false;
};

// Путь к пункту: номер среди пунктов уровня (как их вернул read) и название — для проверки, что меню не сменилось
struct Step {
    int index = 0;
    std::wstring name;
};
using Path = std::vector<Step>;

struct Probe {
    std::vector<Item> titles;   // заголовки строки меню программы; пусто — строки меню нет
    std::vector<Item> commands; // кнопки панели команд с сочетаниями (WinUI, UWP: «Медиаплеер») — когда строки меню нет
    bool skipped = false;       // окно не спрашивали: пока опрос ждал в очереди, спросили другое окно — спросить заново
};

class Reader {
public:
    static Reader& get();
    // Есть ли смысл спрашивать окно: не Chromium/Firefox (UIA у них включает доступность всей страницы — тормоза),
    // не окно администратора (UIPI не пускает UIA к нему)
    static bool worthAsking(HWND hwnd);

    void probe(HWND hwnd, std::function<void(Probe)> done);
    // Пункты меню по пути (первый шаг — заголовок строки меню)
    void read(HWND hwnd, Path path, std::function<void(std::vector<Item>)> done);
    void invoke(HWND hwnd, Path path);
    void stop(); // при выходе оболочки

private:
    Reader() = default;
    std::atomic<uint64_t> probeGen_{0};
};

} // namespace tahoe::uiamenu
