#pragma once
#include "common.h"

// Рабочий стол Windows (Проводник): значки, выделение, сортировка, размер значков — через документированные
// интерфейсы оболочки (IShellWindows → IShellBrowser → IShellView → IFolderView2), как это делает сам Проводник.
// Всё — из потока интерфейса (STA). Вызовы в Проводник межпроцессные: ждут его ответа и при этом прокачивают
// сообщения — вызывать только «сверху» (из обработчика сообщения), не посреди обхода своих списков.
namespace tahoe::desk {

// Окна рабочего стола: Progman/WorkerW → SHELLDLL_DefView → SysListView32. Поиск без COM — годится для хука мыши
struct Windows {
    HWND top = nullptr;   // Progman или WorkerW, в котором лежит представление
    HWND view = nullptr;  // SHELLDLL_DefView
    HWND list = nullptr;  // SysListView32 «FolderView» — сами значки
};
Windows findWindows();
// Окно под точкой — рабочий стол (список значков, представление или фон, если значки скрыты)
bool isDesktopWindow(HWND hwnd, const Windows& w);
// Клавиатура у рабочего стола: он — активное окно, фокус — в значках (не в поле переименования). Без COM — для хука
bool desktopHasKeyboard();
// Для журнала: где представление, масштаб и режим масштаба списка значков, права Проводника, мониторы
std::string describeWindows(const Windows& w);

// Сортировка значков (как «Сортировать» на Mac и «Сортировка» в Windows)
enum class SortKey { None, Name, Kind, DateOpened, DateAdded, DateModified, DateCreated, Size };

struct Item {
    int index = -1;            // номер в представлении рабочего стола
    std::wstring name;         // подпись значка
    std::wstring path;         // путь в файловой системе (у «Корзины», «Этот компьютер» — пусто)
    std::wstring parsing;      // имя для разбора (у системных объектов — ::{CLSID})
    bool folder = false;       // папка (или то, что открывается как папка: «Корзина», «Этот компьютер»)
    bool fileSystem = false;   // настоящий файл или папка на диске
    bool link = false;         // ярлык (.lnk)
    bool canRename = false;    // Проводник разрешает переименовать (SFGAO_CANRENAME: файлы, папки, «Этот компьютер»…)
    bool selected = false;
    RECT icon{}, label{};      // экранные координаты значка и подписи (приблизительно — по раскладке Проводника)
};

// Что под точкой: итог и ответ каждого способа — по журналу видно, какой способ на этом ПК не работает
struct Hit {
    static constexpr int kNoAnswer = -2;
    int index = -1;            // итог: значок или −1 — пустое место
    int msaa = kNoAnswer;      // MSAA списка значков (accHitTest): значок, −1 — пустое место списка, kNoAnswer — не ответил
    int place = kNoAnswer;     // по местам значков у вида Проводника (IFolderView): значок, −1 — нет, kNoAnswer — не искали
    int hot = kNoAnswer;       // «горячий» значок списка (LVM_GETHOTITEM — под курсором, как его видит сам Проводник)
    int msaaShift = -1;        // насколько прямоугольники MSAA расходятся с местами у вида Проводника, px (−1 — не сравнить)
    const char* by = "none";   // чей ответ взят
    std::string describe() const;
};

struct ViewInfo {
    int iconSize = 48;         // px
    SIZE spacing{};            // шаг сетки значков, px
    bool autoArrange = false, snapToGrid = false, iconsHidden = false;
    SortKey sort = SortKey::None;
    bool sortDescending = false;
};

class View {
public:
    // Найти представление рабочего стола (повторно — если Проводник перезапускали). false — нет рабочего стола
    bool attach();
    bool ok() const { return (bool)folderView_; }
    const Windows& windows() const { return wins_; }

    std::vector<Item> items(size_t bound=0,bool* complete=nullptr,const std::atomic<bool>* stop=nullptr);
    Item item(int index);                      // один значок (без места на экране)
    PITEMID_CHILD pidlOf(const std::wstring& path); // значок файла рабочего стола; освободить CoTaskMemFree
    bool renamePidl(PCUITEMID_CHILD pidl);
    bool positionPidl(PCUITEMID_CHILD pidl, POINT screen);
    void selectPidls(const std::vector<PITEMID_CHILD>& pidls);
    // Значок под точкой (экран). Как ответил бы сам список значков: MSAA; не ответил, разошёлся с видом Проводника или
    // сказал «пусто», когда Проводник сам подсвечивает значок под курсором, — «горячий» значок и места значков
    Hit hitTest(POINT screen);
    int hitTestByPosition(POINT screen);       // по местам значков из вида Проводника (IFolderView)
    RECT placeRect(int index);                 // значок с подписью на экране по виду Проводника (место + шаг сетки)
    bool itemPosition(int index, POINT& client); // место значка у вида Проводника (клиентские координаты списка)
    std::vector<int> selection();
    void select(int index, bool keepOthers);   // выделить (и сделать текущим)
    void deselectAll();
    bool rename(int index);                    // подпись значка — в редактирование (как F2), выделение — только он
    // «Переименовать» для выделенного (нескольких) — как F2 Проводника: подпись значка с фокусом — в редактирование,
    // введённое имя Проводник даёт всем выделенным с номерами («Отчёт (1)», «Отчёт (2)»…). false — Проводник не начал
    bool renameSelection();
    bool renaming();                           // открыто поле имени у значка
    bool commitRename();                       // идёт переименование — закончить, как Enter (имя сохраняется)
    RECT itemRect(int index);                  // значок с подписью на экране (MSAA); пусто — не нашли
    bool positionItem(const std::wstring& path, POINT screen); // поставить значок файла в точку экрана
    ComPtr<IShellItem> shellItem(int index);
    ComPtr<IShellItemArray> shellItems(const std::vector<int>& indexes);

    ViewInfo info();
    void setSort(SortKey key, bool keepArranged); // keepArranged — «Сортировать» (держать порядок), иначе «Расставить» раз
    void setAutoArrange(bool on);
    void setSnapToGrid(bool on);
    void cleanUp();                            // «Очистить»: выровнять значки по сетке один раз
    void setIconSize(int px);
    void setIconsHidden(bool hidden);
    void refresh();
    // Контекстное меню Windows: у фона (indexes пуст) или у значков
    ComPtr<IContextMenu> contextMenu(const std::vector<int>& indexes);
    // Самопроверка: вид папки в своём окне (IExplorerBrowser со списком SysListView32, как у рабочего стола) вместо
    // рабочего стола — его не трогаем
    bool attachTo(IShellView* view);

private:
    void folderFlags(DWORD mask, DWORD flags);
    Windows wins_;
    ComPtr<IShellView> view_;
    ComPtr<IFolderView2> folderView_;
};

std::wstring desktopPath();          // папка «Рабочий стол» пользователя
std::wstring sortKeyTitle(SortKey k); // «по имени», «по типу»…

// --desktop-probe <файл>: что видно о рабочем столе (проверка без изменений), для разработки
int runProbe(const std::wstring& outPath);

} // namespace tahoe::desk
