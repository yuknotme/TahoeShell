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
};

// Сжать файлы и папки (папки — со всем содержимым) в новый архив zipPath. Внутри — их имена и пути от папки, где
// они лежат. false — отмена (error пуст) или ошибка (error — что случилось, для человека)
bool create(const std::wstring& zipPath, const std::vector<std::wstring>& paths, const Progress& progress, std::wstring& error);

// Сжать буфер в поток deflate (RFC 1951) — для проверки
std::vector<uint8_t> deflate(const uint8_t* data, size_t size);
uint32_t crc32(uint32_t crc, const uint8_t* data, size_t size);

} // namespace tahoe::zip
