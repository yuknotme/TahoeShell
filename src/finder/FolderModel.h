#pragma once
#include "common.h"
#include "finder/FinderInbox.h"

#include <string>
#include <unordered_map>
#include <vector>

// Модель папки Finder (docs/finder-app.md §3, §5): обход в фоне с номером поколения, слежение за изменениями, порядок и
// поиск — тоже в фоне. В поток окон приходят готовые неизменяемые снимки (Listing, View) сообщениями — окно ничего не
// ждёт: сетевой диск, который думает 20–60 с, держит только свой поток обхода (его можно бросить — окно ушло дальше, номер
// поколения у ответа устарел, ответ выбрасывается).
namespace tahoe::finder {

// The message only wakes the window. Each reply is in its owning Inbox.
enum : UINT {
    WM_FINDER_LISTING = WM_APP + 0x300,
    WM_FINDER_VIEW,
    WM_FINDER_CHANGED,
    WM_FINDER_PLACES,
    WM_FINDER_ICON,
    WM_FINDER_RESOLVED,
    WM_FINDER_PARENT,WM_FINDER_PARENT_VIEW,WM_FINDER_CHILD,WM_FINDER_CHILD_VIEW,
    WM_FINDER_TEXT,WM_FINDER_EDIT,
    WM_FINDER_OPEN, // Wake the host. The request stays in its queue.
};

enum class SortKey { Name, Date, Size, Kind };

struct Item {
    std::wstring name;        // имя в папке — ключ строки (выделение и прокрутка держатся за него)
    std::wstring display;     // как показывать: локализованное имя папки (desktop.ini), без расширения — по настройке Windows
    std::wstring path;        // полный путь (или разбираемое имя оболочки) — открыть
    std::wstring kind;        // «Папка» или тип Windows («Текстовый документ»)
    std::wstring ext;         // расширение в нижнем регистре с точкой (значок по типу)
    std::string folderKind;   // значок папки Mac: folder | documents | downloads | desktop | home
    uint64_t size = 0;
    FILETIME modified{}, created{};
    DWORD attrs = 0;
    unsigned tags=0;
    bool folder = false;
    bool link = false;        // ярлык (.lnk): может вести в папку — переход внутри окна
    bool ownIcon = false;     // свой значок у каждого файла (.exe, .lnk, .ico, .url) и файл на диске, а не только в облаке
};

// Картинка значка (BGRA, без умножения на альфу) — готовится в фоне, D2D-картинка из неё — в потоке окон
struct IconPixels {
    std::wstring key;         // «ext:.txt@16», «dir:documents@16», «file:C:\…\app.exe@16»
    std::vector<uint8_t> bgra;
    int w = 0, h = 0;
};

struct Listing {
    uint64_t generation = 0;
    std::wstring folder;      // что открыто (путь или разбираемое имя)
    std::wstring title;       // имя папки для заголовка окна (как его показывает Windows)
    std::vector<Item> items;  // без скрытых
    std::vector<IconPixels> icons; // значки типов, которых до этого обхода ещё не было, — готовы до показа списка
    HRESULT error = S_OK;
    bool collection=false;
    bool truncated = false;
    bool fileSystem = true;   // папка на диске (за ней можно следить)
    double ms = 0;            // сколько шёл обход (журнал)
};

// Строки на экране: снимок папки + порядок (сортировка и поиск)
struct View {
    std::shared_ptr<const Listing> list;
    std::vector<uint32_t> order;  // индексы list->items
    std::vector<std::wstring> keys; // ключ строки (имя в нижнем регистре) — по строкам
    std::unordered_map<std::wstring, uint32_t> rowOfKey; // строка по ключу (выделение держится за ключи)
    SortKey key = SortKey::Name;
    bool ascending = true;
    std::wstring query;
    uint64_t serial = 0;
};

struct EnumOptions {
    bool hidden=false,lightweight=false;
    std::wstring storage;
    std::vector<std::wstring> visited;
    int iconPx = 16;              // значки строк в пикселях экрана
    std::string folderColor;      // цвет папок Mac (appleicons::folderColor)
};

using ListingInbox=Inbox<std::shared_ptr<Listing>>;
using ViewInbox=Inbox<std::shared_ptr<const View>>;
void enumerateAsync(SerialJobs& jobs, ListingInbox::Ticket ticket, uint64_t generation, const std::wstring& folder, const EnumOptions& o);
void buildViewAsync(SerialJobs& jobs, ViewInbox::Ticket ticket, uint64_t serial, std::shared_ptr<const Listing> list, SortKey key, bool ascending, std::wstring query);

bool defaultAscending(SortKey key);

// Слежение за папкой на диске (ReadDirectoryChangesW в своём потоке, без опроса): что-то изменилось —
// WM_FINDER_CHANGED окну target с номером наблюдателя. Перечитывает окно само — после «успокоителя» (finder.watchSettleMs).
// Флешку можно извлечь: окно подписано на её дескриптор (RegisterDeviceNotification) и по DBT_DEVICEQUERYREMOVE зовёт
// stop() — Windows не скажет «устройство используется TahoeShell»
class FolderWatcher {
public:
    ~FolderWatcher() { stop(); }
    void start(HWND target, const std::wstring& folder, WPARAM token);
    void stop(DWORD waitMs = 0);   // waitMs — дождаться, пока дескриптор папки закроется (извлечение тома)
    bool watching() const;
    bool acknowledge(WPARAM token);
    WPARAM token() const { return token_; }
    // Дескриптор наблюдаемой папки (для DBT_DEVTYP_HANDLE): пришло ли извещение о нём
    bool owns(HANDLE h) const;

private:
    struct State;
    std::shared_ptr<State> state_;
    WPARAM token_ = 0;
    SerialJobs watch_;
};

// Пути
bool isFileSystemPath(const std::wstring& p);       // «C:\…», «\\server\share\…»
std::wstring parentOf(const std::wstring& p);       // папка выше (у корня диска — пусто)
std::wstring leafOf(const std::wstring& p);         // последнее имя пути («C:\» — «C:»)
std::wstring normalizeFolder(std::wstring p);       // без лишней «\» в конце (кроме корня диска «C:\»)
bool samePath(const std::wstring& a, const std::wstring& b);

// Тексты столбцов, как у Finder: «Сегодня, 14:03», «Вчера, 9:12», иначе «3 дек. 2026 г., 14:03»; размер — десятичными
// единицами («12 КБ», «1,2 МБ»), у папок — «--»
std::wstring dateText(const FILETIME& ft);
std::wstring sizeText(const Item& it);

} // namespace tahoe::finder
