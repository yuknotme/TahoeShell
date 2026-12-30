#pragma once
#include "common.h"

#include "platform/SerialJobs.h"
#include <optional>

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
    enum class Status { Unknown, Ok, Disabled, Denied, Unavailable };
    struct Result {
        Status status = Status::Unknown;
        std::vector<ClipItem> items;
        std::wstring copiedId;
    };
    ~ClipboardHistory() { stop(); }
    void start(HWND notify);
    void stop();
    void discard();
    void refresh() { request({}); }
    void copy(const std::wstring& id) { if (!id.empty()) request(id); }
    std::optional<Result> take();

private:
    friend struct ClipboardTestPeer;
    struct State {
        std::mutex mutex;
        std::shared_ptr<std::atomic<bool>> cancel;
        std::optional<Result> result;
        HWND notify = nullptr;
    };
    std::shared_ptr<State> state_ = std::make_shared<State>();
    SerialJobs jobs_{SerialJobs::Apartment::MTA};
    using Provider = std::function<Result(const std::wstring&,const std::atomic<bool>&)>;
    Provider provider_;
    static Result read(const std::wstring&,const std::atomic<bool>&);
    void request(const std::wstring& id);
};

} // namespace tahoe
