#pragma once
#include "common.h"

#include <condition_variable>
#include <thread>

namespace tahoe {

// Что находит Spotlight
struct SearchItem {
    enum class Kind { App, Action, Setting, Folder, File, Calc };
    Kind kind = Kind::App;
    std::wstring title;
    std::wstring subtitle;    // путь, раздел и т. п.
    std::wstring detail;      // справа серым («Приложение», «Папка»)
    std::wstring target;      // что открыть: "aumid:…", путь, "ms-settings:…", имя действия
    std::wstring icon;        // источник иконки для IconLoader ("aumid:…" или путь); пусто — символ SF
    std::string symbol;       // символ SF, если нет иконки
    std::wstring apple;       // значок Mac из выгрузки (platform/AppleIcons: раздел Настроек, «app:…», «folder:…»); нет — symbol
    double score = 0;
};

// Поиск для Spotlight: приложения (все из «Пуска», включая приложения Store) и действия — мгновенно из памяти;
// файлы и папки — через индекс поиска Windows (search-ms:) в отдельном потоке, результат приходит
// сообщением WM_APP_SEARCH. Всё медленное — вне потока интерфейса.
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

    static double match(const std::wstring& text, const std::wstring& query); // 0 — не подходит
    static bool calculate(const std::wstring& expr, double& result);

private:
    void worker();
    std::vector<SearchItem> enumerateApps();
    std::vector<SearchItem> searchFiles(const std::wstring& query, uint64_t generation);

    HWND notify_ = nullptr;
    std::thread thread_;
    mutable std::mutex mutex_;
    std::condition_variable cv_;
    bool quit_ = false;
    bool wantApps_ = true;
    std::vector<SearchItem> apps_;
    std::vector<SearchItem> actions_;
    std::wstring fileQuery_;
    std::atomic<uint64_t> fileGen_{0};
    uint64_t doneGen_ = 0;
    std::vector<SearchItem> files_;
    ULONGLONG appsTime_ = 0;
};

} // namespace tahoe
