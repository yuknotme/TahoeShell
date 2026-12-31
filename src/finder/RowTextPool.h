#pragma once
#include "common.h"

#include <condition_variable>
#include <deque>
#include <mutex>
#include <thread>
#include <unordered_map>
#include <unordered_set>

namespace tahoe::finder {

// Раскладки текста строк списка Finder — в рабочих потоках (docs/finder-app.md §5 «Рендер»). [M] Замер --bench 03.12.2026,
// 10 000 файлов: при прокрутке рывками (каждый кадр — другие строки) создание раскладок в потоке окна стоило кадру 1.5 мс, а
// первое рисование ещё не разобранной раскладки (DirectWrite разбирает текст лениво — при первом GetMetrics или Draw) —
// ещё ~1.5 мс. Теперь раскладку создаёт и сразу разбирает (GetMetrics, кластеры имени) рабочий поток; кадр раздаёт
// недостающие строки всем потокам сразу и ждёт (сам тоже берёт задания), а вместе с ними — несколько строк дальше по
// направлению прокрутки (упреждение: при плавной прокрутке в кадре новых раскладок нет). Общая фабрика DirectWrite
// потокобезопасна; форматы текста после создания не меняются — их читают все потоки. Подписи столбцов (дата, размер, тип)
// часто одинаковые — одна раскладка на текст и ширину, на все строки.
class RowTextPool {
public:
    // Готовые раскладки строки (имя и столбцы 1…3: дата, размер, тип)
    struct Texts {
        ComPtr<IDWriteTextLayout> full;      // имя целиком
        float natural = 0;                   // его ширина
        std::vector<std::pair<uint16_t, float>> clusters; // кластеры имени: длина UTF-16 и ширина (обрезка посередине)
        ComPtr<IDWriteTextLayout> cols[4];   // 1…3
        float colWidth[4]{};
        float colInk[4][2]{};                // где текст столбца по x от начала раскладки (с выравниванием): от и до
    };
    // Чем рисовать: форматы (неизменные после создания), трекинг, высота строки, знак «…» для столбцов
    struct Fonts {
        ComPtr<IDWriteTextFormat> name, col[4];
        float nameTracking = 0, colTracking[4]{};
        ComPtr<IDWriteInlineObject> ellipsis[4];
        float rowHeight = 0;
    };
    struct Job {
        uint32_t item = 0;
        std::wstring name;
        bool needName = true;
        std::wstring col[4];
        float colWidth[4]{};     // 0 — столбец не нужен
    };

    RowTextPool() = default;
    RowTextPool(const RowTextPool&) = delete;
    RowTextPool& operator=(const RowTextPool&) = delete;
    ~RowTextPool() { stop(); }

    void start(IDWriteFactory* factory, int threads);
    void stop();
    static constexpr int maxWorkers=6;
    static int activeWorkers(){return workers_.load();}
    // Новый снимок папки, масштаб, язык, шрифты: всё прежнее — забыть
    void reset(const Fonts& fonts);
    // Раскладки этих строк — сейчас, всеми потоками (кадр ждёт и сам берёт задания). out[i] — для jobs[i]
    void build(std::vector<Job>& jobs, std::vector<Texts>& out);
    // Сколько раскладок создано (замер, самопроверка)
    uint64_t created() const { return created_.load(); }
    // Подписи столбцов (общие у строк с одинаковым текстом и шириной): сколько их и — оставить только те, что держат строки
    // окна (used). Только из потока окна и не посреди build
    size_t columns() const;
    void trimColumns(const std::unordered_set<IDWriteTextLayout*>& used);

private:
    struct Batch;
    void worker();
    void ensureWorkers();
    inline static std::atomic<int> workers_=0;
    int requested_=0;
    void run(Job& job, Texts& out);
    struct Column {
        ComPtr<IDWriteTextLayout> layout;
        float inkLeft = 0, inkRight = 0;
    };
    Column column(int c, const std::wstring& text, float width);

    IDWriteFactory* factory_ = nullptr;
    std::vector<std::thread> threads_;
    std::mutex m_;
    std::condition_variable cv_, done_;
    std::deque<std::pair<Batch*, size_t>> queue_; // задания кадра: какая пачка и номер в ней
    bool quit_ = false;
    Fonts fonts_;
    // Подписи столбцов: ключ — номер столбца, ширина и текст
    struct ColKey {
        int col;
        float width;
        std::wstring text;
        bool operator==(const ColKey& o) const { return col == o.col && width == o.width && text == o.text; }
    };
    struct ColHash {
        size_t operator()(const ColKey& k) const { return std::hash<std::wstring>()(k.text) ^ ((size_t)k.col << 1) ^ std::hash<float>()(k.width); }
    };
    mutable std::mutex colMutex_;
    std::unordered_map<ColKey, Column, ColHash> cols_;
    std::atomic<uint64_t> created_{0};
};

} // namespace tahoe::finder
