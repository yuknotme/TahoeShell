#pragma once
#include "common.h"

namespace tahoe::finder::files {
enum class Kind { Folder, Rename, Copy, Duplicate, Move, Trash, Compress, Inspect, Extract, Undo };
inline constexpr size_t maxSelection=1024;
inline constexpr size_t maxObjects=50000;
inline constexpr size_t maxNames=4u<<20;
inline constexpr size_t maxHistory=12;
inline constexpr size_t maxHistoryBytes=2u<<20;

// Строки списка могут устареть, пока открыто меню. Сначала сверяем данные
// списка, для повторного использования результата — ещё и идентификатор объекта.
struct Stamp {
    uint64_t index=0, created=0, written=0, bytes=0;
    DWORD volume=0,attrs=0;
    bool folder() const {return (attrs&FILE_ATTRIBUTE_DIRECTORY)!=0;}
    bool operator==(const Stamp&) const=default;
};
struct Source {
    std::wstring path;
    Stamp expected{};
};
struct Change {
    std::wstring before,after;
    Stamp stamp;
};
struct Receipt {
    Kind kind=Kind::Copy;
    std::vector<Change> changes;
    std::vector<Source> proof;
    bool relocating() const {return kind==Kind::Move || kind==Kind::Rename;}
    size_t cost() const;
};
struct Entry {
    std::wstring path; // проверенный путь внутри ZIP, обратные косые черты
    uint64_t size=0;
    bool directory=false;
};
struct Catalog {
    Source archive;
    std::vector<Entry> items;
    uint64_t bytes=0;
};
struct Progress {
    uint64_t done=0,total=0;
    size_t files=0,count=0;
    std::wstring name;
    bool planning=true;
};
struct Request {
    Kind kind=Kind::Copy;
    std::vector<Source> inputs;
    std::wstring folder,name;
    std::wstring member; // пусто — весь архив, иначе выбранная ветка
    std::wstring storage;
    std::shared_ptr<const Receipt> undo;
    HWND owner=nullptr;
    // Непустой корень изолирует стенд. Штатная Корзина в нём недоступна.
    std::wstring sandbox;
    std::function<bool(const std::vector<std::wstring>&)> testBin;
};
struct Result {
    bool ok=false,cancelled=false,partial=false,refreshTags=false;
    std::wstring error;
    std::vector<Change> changes;
    std::shared_ptr<Receipt> undo;
    std::shared_ptr<Catalog> catalog;
};
using Observer=std::function<bool(const Progress&)>;
bool validName(std::wstring_view name);
bool localPath(const std::wstring& path);
bool containsPath(const std::wstring& parent,const std::wstring& path);
Result perform(const Request& request,const Observer& observer={});
} // namespace tahoe::finder::files
