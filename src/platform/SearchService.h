#pragma once
#include "common.h"
#include "platform/SerialJobs.h"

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
    // Программа «Пуска»: exe, на который ведёт её ярлык (пусто — нет ярлыка или он запускает «хозяина» с параметрами).
    // По нему ищется двойник на Mac: у Office и Zoom AUMID — не путь («Microsoft.Office.WINWORD.EXE.15»), и без exe
    // в Spotlight не было значков Mac, а в Dock — были
    std::wstring exe;
    // Другие имена, по которым тоже находится: английское (имя ярлыка «Пуска», описание программы, перевод), имя exe,
    // синонимы. В интерфейсе не показываются
    std::vector<std::wstring> aliases;
    // Название — из Windows (программа «Пуска», файл): показывается как есть, без перевода. Свои (действия, разделы
    // настроек, «Проводник») — строки интерфейса, переводятся
    bool system = false;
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
    // Режимы Spotlight (⌘1 «Программы», ⌘3 «Действия»): программы по алфавиту, действия — в порядке добавления, а с
    // набранным — подходящее по релевантности
    std::vector<SearchItem> browseApps(const std::wstring& filter) const;
    std::vector<SearchItem> browseActions(const std::wstring& filter) const;
    // Файлы — асинхронно; более новый запрос отменяет старый. По WM_APP_SEARCH — takeFiles(generation)
    uint64_t requestFiles(const std::wstring& query);
    std::vector<SearchItem> takeFiles(uint64_t generation);
    bool filesDone(uint64_t generation) const; // --search-check: поиск файлов этого запроса закончился
    // Список приложений перечитывается (новые установки) не чаще раза в minutes
    void refreshApps();
    // Открыли результат — он поднимается в следующих поисках
    void noteLaunch(const SearchItem& item);
    // Насколько часто и недавно открывали (0 — не открывали): «Предложения» в «Действиях»
    double usage(const std::wstring& target) const;
    // Ещё действия (элементы Пункта управления — «control:<ключ>»): находятся и в поиске, и в «Действиях»
    void addActions(std::vector<SearchItem> items);
    // Быстрые клавиши действий (Spotlight → «Действия» → «Добавить быстрые клавиши», как у Mac): набрали их ровно —
    // действие первым (выше калькулятора), начало — заметно выше. Ключ — цель действия, клавиши — в нижнем регистре
    void setQuickKeys(const std::vector<std::pair<std::wstring, std::wstring>>& keys);
    static std::wstring normalizeQuickKeys(const std::wstring& keys); // без пробелов по краям, нижний регистр, «ё» = «е»
    bool appsReady() const;

    static double match(const std::wstring& text, const std::wstring& query, bool typos = true); // 0 — не подходит
    static bool calculate(const std::wstring& expr, double& result);
    // Тот же набор клавиш в другой раскладке (ЙЦУКЕН ↔ QWERTY); не набрано буквами одной раскладки — пусто
    static std::wstring otherLayout(const std::wstring& query);

private:
    struct Usage {
        int count = 0;
        uint64_t order=0;
        double last = 0; // секунды с 1970
    };
    // Набранное и его варианты (другая раскладка, транслитерация) — считаются один раз на запрос
    struct Query {
        std::wstring q, alt;
        std::vector<std::wstring> latin;
        std::wstring bare; // без слова «настройки» («sound settings» → «sound») — для разделов настроек
    };
    static Query prepare(const std::wstring& query);
    static double relevance(const SearchItem& a, const Query& q); // 0 — не подходит
    std::vector<SearchItem> browse(const std::wstring& filter, bool apps) const;
    void worker();
    void ratesWorker();
    std::vector<SearchItem> enumerateApps();
    std::vector<SearchItem> searchFiles(const std::wstring& query, uint64_t generation);
    double usageBoost(const std::wstring& target) const; // под mutex_
    double quickBonus(const std::wstring& target, const std::wstring& folded) const; // под mutex_
    void loadUsage();
    void saveUsage();
    SerialJobs saveJobs_{SerialJobs::Apartment::MTA}; // под mutex_

    HWND notify_ = nullptr;
    std::thread thread_;
    // Курсы валют — своим потоком: в потоке поиска загрузка (до ~50 с, когда сеть «висит») задерживала файлы по
    // следующим запросам, а выход оболочки ждал её конца
    std::thread ratesThread_;
    std::atomic<bool> ratesCancel_{false}; // stop(): загрузку курсов — оборвать
    mutable std::mutex mutex_;
    mutable std::condition_variable cv_;
    bool quit_ = false;
    bool wantApps_ = true;
    mutable bool wantRates_ = false; // спросили валюту, а курсы устарели — загрузить в потоке курсов
    mutable ULONGLONG ratesAsked_ = 0; // не чаще раза в минуту (нет сети — не дёргать на каждую букву)
    std::vector<SearchItem> apps_;
    std::vector<SearchItem> panes_;   // разделы «Системных настроек»
    std::vector<SearchItem> system_;  // Панель управления, её задачи, страницы «Параметров Windows» (platform/SystemSearch)
    std::vector<SearchItem> actions_;
    std::unordered_map<std::wstring, Usage> usage_;
    uint64_t usageOrder_=0;
    std::unordered_map<std::wstring, std::wstring> quickKeys_; // действие → быстрые клавиши
    std::wstring fileQuery_;
    std::atomic<uint64_t> fileGen_{0};
    uint64_t doneGen_ = 0;
    std::vector<SearchItem> files_;
    ULONGLONG appsTime_ = 0;
};

} // namespace tahoe
