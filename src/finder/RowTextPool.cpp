// Раскладки текста строк Finder в рабочих потоках (finder/RowTextPool.h)
#include "finder/RowTextPool.h"

namespace tahoe::finder {

struct RowTextPool::Batch {
    std::vector<Job>* jobs = nullptr;
    std::vector<Texts>* out = nullptr;
    size_t remaining = 0; // под m_
};

void RowTextPool::start(IDWriteFactory* factory, int threads) {
    factory_ = factory;
    quit_ = false;
    requested_=std::clamp(threads,0,maxWorkers);
}

void RowTextPool::ensureWorkers() {
    // A small list needs no permanent reader. The calling thread helps on
    // larger batches and handles the whole batch if the shared pool is full.
    while(int(threads_.size())<requested_) {
        int current=workers_.load();
        if(current>=maxWorkers) break;
        if(!workers_.compare_exchange_weak(current,current+1)) continue;
        try {
            threads_.emplace_back([this]{
                SetThreadDescription(GetCurrentThread(),L"TahoeShell Finder text");
                worker();
            });
        } catch(...) {--workers_;break;}
    }
}

void RowTextPool::stop() {
    {
        std::lock_guard lk(m_);
        quit_ = true;
    }
    cv_.notify_all();
    for (auto& t : threads_)
        if (t.joinable()) t.join();
    workers_-=int(threads_.size());
    threads_.clear();requested_=0;
}

void RowTextPool::reset(const Fonts& fonts) {
    // Только из потока окна и не посреди build: потоки сейчас ничего не делают
    fonts_ = fonts;
    std::lock_guard lk(colMutex_);
    cols_.clear();
}

size_t RowTextPool::columns() const {
    std::lock_guard lk(colMutex_);
    return cols_.size();
}

void RowTextPool::trimColumns(const std::unordered_set<IDWriteTextLayout*>& used) {
    std::lock_guard lk(colMutex_);
    for (auto it = cols_.begin(); it != cols_.end();)
        it = used.count(it->second.layout.Get()) ? std::next(it) : cols_.erase(it);
}

void RowTextPool::worker() {
    for (;;) {
        std::pair<Batch*, size_t> j;
        {
            std::unique_lock lk(m_);
            cv_.wait(lk, [&] { return quit_ || !queue_.empty(); });
            if (quit_) return;
            j = queue_.front();
            queue_.pop_front();
        }
        run((*j.first->jobs)[j.second], (*j.first->out)[j.second]);
        {
            std::lock_guard lk(m_);
            if (--j.first->remaining == 0) done_.notify_all();
        }
    }
}

void RowTextPool::build(std::vector<Job>& jobs, std::vector<Texts>& out) {
    out.assign(jobs.size(), Texts{});
    if (jobs.empty()) return;
    if(jobs.size()>=6) ensureWorkers();
    if (jobs.size() == 1 || threads_.empty()) {
        for (size_t i = 0; i < jobs.size(); ++i) run(jobs[i], out[i]);
        return;
    }
    Batch b;
    b.jobs = &jobs;
    b.out = &out;
    b.remaining = jobs.size();
    {
        std::lock_guard lk(m_);
        for (size_t i = 1; i < jobs.size(); ++i) queue_.emplace_back(&b, i);
    }
    cv_.notify_all();
    // Поток окна не простаивает: первое задание — его, потом — что осталось в очереди
    run(jobs[0], out[0]);
    {
        std::lock_guard lk(m_);
        --b.remaining;
    }
    for (;;) {
        std::pair<Batch*, size_t> j;
        {
            std::lock_guard lk(m_);
            if (queue_.empty()) break;
            j = queue_.front();
            queue_.pop_front();
        }
        run((*j.first->jobs)[j.second], (*j.first->out)[j.second]);
        std::lock_guard lk(m_);
        --j.first->remaining;
    }
    std::unique_lock lk(m_);
    done_.wait(lk, [&] { return b.remaining == 0; });
}

RowTextPool::Column RowTextPool::column(int c, const std::wstring& text, float width) {
    ColKey key{c, width, text};
    {
        std::lock_guard lk(colMutex_);
        auto it = cols_.find(key);
        if (it != cols_.end()) return it->second;
    }
    ComPtr<IDWriteTextLayout> lay;
    IDWriteTextFormat* f = fonts_.col[c].Get();
    if (!f || FAILED(factory_->CreateTextLayout(text.data(), (UINT32)text.size(), f, std::max(1.0f, width), std::max(1.0f, fonts_.rowHeight), &lay)))
        return {};
    // Как Design::layoutRaw: трекинг шрифта — после каждой буквы
    if (fonts_.colTracking[c] != 0) {
        ComPtr<IDWriteTextLayout1> lay1;
        if (SUCCEEDED(lay.As(&lay1))) lay1->SetCharacterSpacing(0, fonts_.colTracking[c], 0, DWRITE_TEXT_RANGE{0, (UINT32)text.size()});
    }
    DWRITE_TRIMMING trim{DWRITE_TRIMMING_GRANULARITY_CHARACTER, 0, 0};
    lay->SetTrimming(&trim, fonts_.ellipsis[c].Get());
    DWRITE_TEXT_METRICS m{};
    lay->GetMetrics(&m); // разбор текста — здесь, а не при первом рисовании в кадре
    ++created_;
    Column col{lay, m.left, m.left + m.widthIncludingTrailingWhitespace};
    std::lock_guard lk(colMutex_);
    auto [it, fresh] = cols_.emplace(std::move(key), col);
    return it->second; // другой поток успел первым — его раскладка
}

void RowTextPool::run(Job& job, Texts& out) {
    if (job.needName && fonts_.name) {
        const float h = std::max(1.0f, fonts_.rowHeight);
        if (SUCCEEDED(factory_->CreateTextLayout(job.name.data(), (UINT32)job.name.size(), fonts_.name.Get(), 100000, h, &out.full))) {
            if (fonts_.nameTracking != 0) {
                ComPtr<IDWriteTextLayout1> lay1;
                if (SUCCEEDED(out.full.As(&lay1)))
                    lay1->SetCharacterSpacing(0, fonts_.nameTracking, 0, DWRITE_TEXT_RANGE{0, (UINT32)job.name.size()});
            }
            DWRITE_TEXT_METRICS m{};
            out.full->GetMetrics(&m);
            out.natural = m.widthIncludingTrailingWhitespace;
            UINT32 count = 0;
            out.full->GetClusterMetrics(nullptr, 0, &count);
            std::vector<DWRITE_CLUSTER_METRICS> cm(count);
            if (count && SUCCEEDED(out.full->GetClusterMetrics(cm.data(), count, &count)))
                for (const auto& c : cm) out.clusters.emplace_back((uint16_t)c.length, c.width);
            ++created_;
        }
    }
    for (int c = 1; c < 4; ++c) {
        if (job.colWidth[c] <= 1) continue;
        const Column col = column(c, job.col[c], job.colWidth[c]);
        out.cols[c] = col.layout;
        out.colInk[c][0] = col.inkLeft;
        out.colInk[c][1] = col.inkRight;
        out.colWidth[c] = job.colWidth[c];
    }
}

} // namespace tahoe::finder
