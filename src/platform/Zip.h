#pragma once
#include "common.h"

// Свой ZIP для «Сжать» Finder: deflate (как zlib, уровень 6), имена в UTF-8, ZIP64 для больших файлов.
// Не зависит от того, какой программе Windows отданы ZIP-файлы: «Сжатая ZIP-папка» Windows копировать в архив
// перестаёт, если .zip открывает WinRAR или 7-Zip (окно «Расположение недоступно»)
namespace tahoe::zip {

struct Progress {
    // Сколько байт из скольких сжато и какой файл сейчас (не чаще 10 раз в секунду)
    std::function<void(uint64_t done, uint64_t total, const std::wstring& name)> update;
    std::function<bool()> cancelled; // true — бросить: недописанный архив удаляется
    bool plainOnly=false;
    bool requireNew=false; // export must not replace an existing destination
    std::function<bool(const std::wstring&,HANDLE)> verify; // planned entry, then its opened file handle before reading
};

// Сжать файлы и папки (папки — со всем содержимым) в новый архив zipPath. Внутри — их имена и пути от папки, где
// они лежат. false — отмена (error пуст) или ошибка (error — что случилось, для человека)
bool create(const std::wstring& zipPath, const std::vector<std::wstring>& paths, const Progress& progress, std::wstring& error);

// Сжать буфер в поток deflate (RFC 1951) — для проверки
std::vector<uint8_t> deflate(const uint8_t* data, size_t size);
uint32_t crc32(uint32_t crc, const uint8_t* data, size_t size);
// Распаковать поток deflate; false — поток испорчен или длиннее limit
bool inflate(const uint8_t* data, size_t size, std::vector<uint8_t>& out, size_t limit);

// Чтение ZIP (архив значков с Mac): оглавление и содержимое нужных файлов — без сжатия и deflate, ZIP64. Свой, а не
// tar.exe Windows: тот не открывает архив, если в пути есть буквы не из кодировки системы («D:\Игрушки\…»)
class Reader {
public:
    struct Item {
        std::string name;       // путь в архиве, «/» между папками (UTF-8 или латиница)
        uint64_t size = 0;      // распакованный
        uint64_t packed = 0;
        uint64_t offset = 0;    // заголовок файла в архиве
        uint32_t crc = 0;
        uint16_t method = 0;    // 0 — без сжатия, 8 — deflate
        bool dir = false;
        bool encrypted = false;
        bool link = false, utf8 = false;
    };
    Reader()=default;
    Reader(const Reader&)=delete;
    Reader& operator=(const Reader&)=delete;
    ~Reader();
    bool open(const std::wstring& path, std::wstring& error, bool strict=false);
    // Извлечение порциями, с проверкой локального заголовка, размера и CRC.
    using Write=std::function<bool(const uint8_t*,size_t)>;
    bool stream(const Item& item,const Write& write,const std::function<bool()>& cancel={});
    const std::vector<Item>& items() const { return items_; }
    // Содержимое файла (не больше maxSize байт) с проверкой контрольной суммы
    bool read(const Item& item, std::vector<uint8_t>& out, size_t maxSize, std::wstring& error);

private:
    HANDLE file_ = INVALID_HANDLE_VALUE;
    uint64_t directory_=0;
    std::vector<Item> items_;
};

} // namespace tahoe::zip
