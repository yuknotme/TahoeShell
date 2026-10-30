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
    bool selected = false;
    RECT icon{}, label{};      // экранные координаты значка и подписи (приблизительно — по раскладке Проводника)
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

    std::vector<Item> items();
    Item item(int index);                      // один значок (без места на экране)
    PITEMID_CHILD pidlOf(const std::wstring& path); // значок файла рабочего стола; освободить CoTaskMemFree
    bool renamePidl(PCUITEMID_CHILD pidl);
    bool positionPidl(PCUITEMID_CHILD pidl, POINT screen);
    void selectPidls(const std::vector<PITEMID_CHILD>& pidls);
    int hitTest(POINT screen);                 // значок под точкой (экран) или −1
    int hitTestByPosition(POINT screen);       // то же по местам значков из вида Проводника (если MSAA не ответил)
    std::vector<int> selection();
    void select(int index, bool keepOthers);   // выделить (и сделать текущим)
    void deselectAll();
    bool rename(int index);                    // подпись значка — в редактирование (как F2)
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
