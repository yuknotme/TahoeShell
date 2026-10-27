#pragma once
#include "common.h"
#include "platform/DesktopShell.h"

// Окно Проводника как окно Finder для меню строки: текущая папка, выделенное, вид, сортировка, переход в том же окне —
// через документированные интерфейсы оболочки (IShellWindows → IShellBrowser → IFolderView2), как у рабочего стола
// (platform/DesktopShell). Всё — в своём потоке (StaThread «finder»): вызовы в Проводник межпроцессные и ждут его.
// Ответы (done) приходят в этом же потоке — переслать в поток интерфейса дело вызывающего.
// hwnd == nullptr — активен рабочий стол (он тоже Finder, как в macOS).
namespace tahoe::finder {

// [M] «Вид» Finder: Значки, Список, Колонки, Галерея. У Проводника: крупные значки, таблица, список (столбцами),
// огромные значки — ближайшее (docs/architecture.md → «Отличия от macOS»)
enum class ViewMode { Unknown, Icons, List, Columns, Gallery };

struct State {
    bool ok = false;                       // окно (или рабочий стол) найдено
    bool desktop = false;
    std::wstring folder;                   // разбираемое имя текущей папки
    std::wstring folderPath;               // путь на диске; пусто — «Этот компьютер», «Корзина»…
    std::vector<std::wstring> selection;   // разбираемые имена выделенного
    std::vector<std::wstring> selectionPaths; // пути выделенного на диске (только файлы и папки)
    bool selectionFolder = false;          // выделена одна папка
    bool selectionLink = false;            // выделен один ярлык
    ViewMode view = ViewMode::Unknown;
    desk::SortKey sort = desk::SortKey::None;
};

// Задача в потоке Проводника; done(state) — свежее состояние окна hwnd на момент задачи
void post(std::function<void()> task);
void state(HWND hwnd, std::function<void(State)> done);
void navigate(HWND hwnd, const std::wstring& parsing); // в том же окне; рабочий стол или нет окна — новое окно
void setView(HWND hwnd, ViewMode mode);
void setSort(HWND hwnd, desk::SortKey key);
void stop();

} // namespace tahoe::finder
