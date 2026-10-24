#pragma once
#include "common.h"

#include <condition_variable>
#include <thread>

namespace tahoe {

// Запись журнала буфера обмена
struct ClipItem {
    enum class Kind { Text, Image, Files, Link, Other };
    Kind kind = Kind::Other;
    std::wstring id;               // ClipboardHistoryItem.Id — чтобы снова положить в буфер
    std::wstring text;             // текст (первые строки), адрес ссылки или имена файлов
    std::wstring path;             // первый из скопированных файлов — для значка
    int files = 0;                 // сколько файлов скопировано
    std::wstring format;           // формат картинки (PNG, JPEG…); пусто — неизвестен
    uint64_t time = 0;             // FILETIME — когда скопировано
    // Превью картинки — уже декодированное в потоке журнала (BGRA, премультиплицированная альфа)
    int thumbW = 0, thumbH = 0;
    std::vector<uint8_t> thumb;
};

// Журнал буфера обмена Windows (Win+V) для Spotlight → «Буфер обмена» (как ⌘4 у Mac). Свой: Windows сама решает,
// что в него попадает (пароли менеджеры паролей помечают «не в журнал»), и хранит его, а включает пользователь —
// «Параметры → Система → Буфер обмена». Читает только по просьбе (refresh), в своём MTA-потоке; ответ —
// WM_APP_CLIPBOARD окну notify. Журнал отдаёт Windows только программе на переднем плане — Spotlight в этот миг впереди.
// Содержимое буфера в журнал TahoeShell не пишется никогда — только число записей
class ClipboardHistory {
public:
    enum class Status { Unknown, Ok, Disabled, Denied };

    void start(HWND notify);
    void stop();
    void refresh();                         // перечитать журнал
    void copy(const std::wstring& id);      // положить запись в буфер обмена (как щелчок в Win+V)
    Status status() const;
    std::vector<ClipItem> items() const;
    // Сколько раз журнал уже прочитан (самопроверка ждёт ответа)
    int generation() const;

private:
    void worker();

    HWND notify_ = nullptr;
    std::thread thread_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool quit_ = false, refresh_ = false;
    std::wstring copyId_;
    Status status_ = Status::Unknown;
    std::vector<ClipItem> items_;
    int generation_ = 0;
};

} // namespace tahoe
