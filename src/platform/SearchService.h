#pragma once
#include "common.h"

#include <condition_variable>
#include <thread>
#include <unordered_map>

namespace tahoe {

// Что находит Spotlight
struct SearchItem {
    enum class Kind { App, Action, Setting, Folder, File, Calc };
    Kind kind = Kind::App;
    std::wstring title;
    std::wstring subtitle;    // путь, раздел и т. п.
    std::wstring detail;      // справа серым («Приложение», «Папка»)
    std::wstring target;      // что открыть: "aumid:…", путь, "ms-settings:…", "pane:<раздел настроек>", имя действия
    std::wstring icon;        // источник иконки для IconLoader ("aumid:…" или путь); пусто — символ SF
    std::string symbol;       // символ SF, если нет иконки
    std::wstring apple;       // значок Mac из выгрузки (platform/AppleIcons: раздел Настроек, «app:…», «folder:…»); нет — symbol
    // Другие имена, по которым тоже находится: английское (имя ярлыка «Пуска», описание программы, перевод), имя exe,
    // синонимы. В интерфейсе не показываются
    std::vector<std::wstring> aliases;
    double score = 0;
};

// Поиск для Spotlight: приложения (все из «Пуска», включая приложения Store), разделы «Системных настроек» и действия —
// мгновенно из памяти; файлы и папки — через индекс поиска Windows (search-ms:) в отдельном потоке, результат приходит
// сообщением WM_APP_SEARCH. Всё медленное — вне потока интерфейса.
//
// Как ищет: по названию и по другим именам (aliases) — с начала названия, с начала любого слова, слова в любом порядке,
// первые буквы слов, подстрока, одна опечатка в слове от 4 букв; «ё» = «е». Набрано не в той раскладке («Ефыл ьфтфпук»,
// «lbcgtnxth») — ищет и в другой. Что открывают чаще и недавно — выше (spotlight-usage.json в папке данных)
class SearchService {
public:
    void start(HWND notify);
    void stop();

    // Приложения, действия, настройки, калькулятор — сразу
    std::vector<SearchItem> quick(const std::wstring& query) const;
    // Файлы — асинхронно; более новый запрос отменяет старый. По WM_APP_SEARCH — takeFiles(generation)
    uint64_t requestFiles(const std::wstring& query);
    std::vector<SearchItem> takeFiles(uint64_t generation);
    // Список приложений перечитывается (новые установки) не чаще раза в minutes
    void refreshApps();
    // Открыли результат — он поднимается в следующих поисках
    void noteLaunch(const SearchItem& item);
    bool appsReady() const;

    static double match(const std::wstring& text, const std::wstring& query, bool typos = true); // 0 — не подходит
    static bool calculate(const std::wstring& expr, double& result);
    // Тот же набор клавиш в другой раскладке (ЙЦУКЕН ↔ QWERTY); не набрано буквами одной раскладки — пусто
    static std::wstring otherLayout(const std::wstring& query);

private:
    struct Usage {
        int count = 0;
        double last = 0; // секунды с 1970
    };
    void worker();
    std::vector<SearchItem> enumerateApps();
    std::vector<SearchItem> searchFiles(const std::wstring& query, uint64_t generation);
    double usageBoost(const std::wstring& target) const; // под mutex_
    void loadUsage();
    void saveUsage() const; // под mutex_

    HWND notify_ = nullptr;
    std::thread thread_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool quit_ = false;
    bool wantApps_ = true;
    std::vector<SearchItem> apps_;
    std::vector<SearchItem> panes_;   // разделы «Системных настроек»
    std::vector<SearchItem> actions_;
    std::unordered_map<std::wstring, Usage> usage_;
    std::wstring fileQuery_;
    std::atomic<uint64_t> fileGen_{0};
    uint64_t doneGen_ = 0;
    std::vector<SearchItem> files_;
    ULONGLONG appsTime_ = 0;
};

} // namespace tahoe
