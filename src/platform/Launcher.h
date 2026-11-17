#pragma once
#include "common.h"

namespace tahoe {

// source: путь к exe/lnk/url или "aumid:<AUMID>". Запуск идёт в фоновом потоке — ShellExecute бывает медленным.
// ms-settings:… открываются в «Системных настройках» TahoeShell, если там есть такая страница (см. setSettingsApp)
void launchApp(const std::wstring& source, const std::wstring& args = {});
// Повторный запуск программы, что уже работает в фоне (Telegram в трее: второй Telegram.exe только просит первый показать
// окно и выходит). [M 17.11] Фоновая копия бывает сломана — не отвечает или не слушает вторую, и вторая вместо окна
// показывает «Could not start Telegram Desktop» с журналом; помогало только снять процесс в Диспетчере задач. Защита
// (в фоновом потоке): beforeRelaunch — до запуска (зависшую фоновую копию закрывает сразу), relaunchFailed — после
// (вторая копия не вышла, первая так и не показала окна — обе закрыты, запустить заново). docs/architecture.md →
// «Запуск программ из Dock»
struct RelaunchGuard {
    std::wstring exe;
    DWORD oldPid = 0; // единственная фоновая копия (без видимых окон); 0 — защита не нужна
};
RelaunchGuard beforeRelaunch(const std::wstring& exe);
// newProcess — вторая копия (nullptr — найти по имени среди процессов, кроме старой)
bool relaunchFailed(const RelaunchGuard& guard, HANDLE newProcess);
// Запуск exe/lnk/папки сразу, в этом потоке (COM уже включён), с той же страховкой; launchApp делает это в фоновом.
// Сам по себе — для проверки --launch-check
bool launchAppNow(const std::wstring& file, const std::wstring& args);
// «Системные настройки» — отдельный процесс того же exe (--app settings). Оболочка задаёт команду запуска при старте;
// до этого (и в самом приложении настроек) ms-settings уходят в «Параметры» Windows
void setSettingsApp(const std::wstring& exe, const std::wstring& args);
const std::wstring& settingsAppExe();
const std::wstring& settingsAppArgs();
// Открыть «Системные настройки» на странице (id — «dock», «general/about» — или ms-settings:…); false — не настроено
bool openSettingsApp(const std::wstring& pane = {});
// Вывести окно на передний план (восстановив, если свернуто). Свёрнутое оболочка может развернуть сама — обратным
// «Джинном» из Dock (setRestoreHook вернул true): тогда окно развернётся в конце анимации
void activateWindow(HWND hwnd);
// Сразу (без обратного «Джинна»). Права выйти вперёд у нас нет (щелчок был не по нашему окну; файл тащат из другой
// программы — у неё и передний план, и захват мыши) — подключаемся к очереди ввода активного окна (AttachThreadInput):
// так Windows даёт, и перетаскивание при этом не обрывается (прототип 02.11.2026, docs/architecture.md → «Пружинящие
// значки»). Не вышло и так (активное окно — программы администратора) — окно хотя бы встаёт наверх, неактивным:
// бросить в него файл можно и так
void activateWindowNow(HWND hwnd);
// Отдать право выйти вперёд окну, которое сейчас откроется (папка — по «пружинящему» значку посреди перетаскивания)
void allowForegroundDuringDrag();
void setRestoreHook(std::function<bool(HWND)> fn);
void minimizeWindow(HWND hwnd);
// Свернуть / развернуть чужое окно (SW_MINIMIZE, SW_RESTORE, SW_MAXIMIZE). [M] Окно программы, запущенной от имени
// администратора (Диспетчер задач), ShowWindow из обычной программы не слушается (UIPI: возвращает FALSE, окно как было),
// а системную команду окну (WM_SYSCOMMAND) Windows ему передаёт — тогда так
bool showWindowCommand(HWND hwnd, int cmd);
// Окно программы с правами выше наших (администратор): его анимации, место и снимок оболочке недоступны
bool isElevatedWindow(HWND hwnd);
// Окно «поверх всех» оказалось под обычным окном (флаг «поверх всех» на месте, а в порядке окон — ниже): вернуть его
// наверх слоя. true — пришлось возвращать. [M] 27.10.2026: Dock стоял под Discord и Claude — «Джинн», который встаёт сразу
// под Dock, играл за окнами (запись пользователя); кто опустил — снаружи (вероятно, оверлей записи NVIDIA)
bool keepTopmost(HWND hwnd);
// «Скрыть» (⌘H у Mac): окна программы исчезают без миниатюр в Dock, щелчок по её значку возвращает их все. Задаёт
// оболочка (Dock); без неё — просто свернуть. showHidden — вернуть все скрытые («Показать все»)
void setHideHooks(std::function<void(const std::vector<HWND>&)> hide, std::function<void()> showAll);
void hideWindows(const std::vector<HWND>& windows);
void showHiddenWindows();
// Перед тем как окно свернут (minimizeWindow зовёт сам): оболочка заранее выключает анимацию Windows — «Джинн» свой
// (ui/GenieEffect::prepare). Задаёт оболочка; в других процессах (Системные настройки) не задано — ничего не делает
void setBeforeMinimize(std::function<void(HWND)> fn);
void beforeMinimize(HWND hwnd);
// Вежливо закрыть окно (как «Завершить» в macOS — приложение может спросить про сохранение)
void closeWindow(HWND hwnd);
// Открыть папку/объект шелла (Корзина и т.п.)
void openShellPath(const std::wstring& path);
// Показать файл в Проводнике (аналог «Показать в Finder»)
void revealInExplorer(const std::wstring& path);
// Все окна приложения на передний план (как клик по значку в Dock macOS): windows — в z-порядке, верхнее первым
void activateWindows(const std::vector<HWND>& windows);
// Завершить процесс окна принудительно (как «Завершить принудительно» в macOS)
void killWindowProcess(HWND hwnd);
// «Открывать при входе»: ярлык в папке автозагрузки пользователя (shell:startup) с именем name
bool loginItemEnabled(const std::wstring& name);
void setLoginItem(const std::wstring& name, const std::wstring& source, const std::wstring& args, bool on);

} // namespace tahoe
