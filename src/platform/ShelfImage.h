#pragma once
#include "common.h"

namespace tahoe { struct IconImage; }
namespace tahoe::shelfimage {

inline constexpr size_t kMaxBytes = 24 * 1024 * 1024;

// DragEnter не запрашивает содержимое виртуального файла. Оно может скачиваться только после Drop.
enum class Kind { None, Files, Image, Link, Text };
Kind probe(IDataObject* data);
std::vector<std::wstring> paths(IDataObject* data);

struct Source {
    std::vector<uint8_t> bytes;    // PNG, JPEG, … либо BMP из CF_DIB
    std::wstring url;              // из <img>, не из оборачивающей ссылки
    bool virtualFile = false;
    std::wstring note;
    bool link=false;
};
Source read(IDataObject* data);
std::vector<uint8_t> virtualContents(IDataObject* data);
std::wstring imageSource(std::string_view html);
bool publicUrl(const std::wstring& url);
IconImage preview(const std::wstring& path, int maxSide);

enum class Error { None, Unsupported, Network, TooLarge, Storage, Busy };
Error fetchImage(const std::wstring& url, std::vector<uint8_t>& bytes, const std::atomic<bool>& cancel);
struct Result {
    std::wstring path, identity;    // только созданный нами файл и его идентификатор на томе
    Error error = Error::Unsupported;
    unsigned board=0;
    uint64_t generation=0;
    bool link=false;
    std::wstring label;
};
std::wstring readNote(const std::wstring& directory,const std::wstring& path,const std::wstring& identity);
bool ownsCopy(const std::wstring& directory,const std::wstring& path,const std::wstring& identity);
bool discard(const std::wstring& directory, const std::wstring& path, const std::wstring& identity);

// Медленное чтение, проверка формата и запись — вне потока окон. Фоновый поток не держит указателей на остров.
class Importer {
public:
    ~Importer();
    Error start(HWND notify, const std::wstring& directory, IDataObject* data, DWORD effect = DROPEFFECT_COPY,
                unsigned board=0,uint64_t generation=0,bool allowNotes=true);
    std::vector<Result> take();
    void cancel();
    bool busy() const;

private:
    struct State;
    std::shared_ptr<State> state_;
    // EndOperation вызывается в том же STA, что и StartOperation.
    std::unordered_map<unsigned, std::function<void(bool)>> operations_;
    unsigned serial_ = 0;
};

} // namespace tahoe::shelfimage
