#pragma once
#include "common.h"
#include <condition_variable>
#include <chrono>
#include <roapi.h>
#include <deque>
#include <thread>

namespace tahoe {
// Один поток для коротких заданий STA или WinRT MTA. Запускается по требованию и уходит после простоя.
// Функции захватывают только данные задания. Владелец может исчезнуть во время
// стороннего вызова COM, поэтому ни callback, ни очередь не используют его this.
class SerialJobs {
public:
    using Job = std::function<void()>;
    enum class Apartment { STA, MTA };
    explicit SerialJobs(Apartment apartment = Apartment::STA) { shared_->mta = apartment == Apartment::MTA; }
    SerialJobs(const SerialJobs&) = delete;
    SerialJobs& operator=(const SerialJobs&) = delete;
    ~SerialJobs() { close(); }
    bool submit(Job job, size_t limit = 1, bool latestOnly = true) {
        auto s = shared_;
        std::unique_lock lock(s->mutex);
        if (s->quit || !limit) return false;
        if (latestOnly) s->pending.clear();
        if (s->pending.size() >= limit) return false;
        s->pending.emplace_back(std::move(job));
        if (!s->alive) {
            if (thread_.joinable()) thread_.join(); // предыдущий поток уже освободил mutex навсегда
            s->alive = true;
            try { thread_ = std::thread(&SerialJobs::run,s); }
            catch (...) { s->alive = false; s->pending.clear(); return false; }
        }
        s->cv.notify_one();
        return true;
    }
    void cancelPending() {
        std::lock_guard lock(shared_->mutex);
        shared_->pending.clear();
        shared_->idle.notify_all();
    }
    bool waitIdle(std::chrono::milliseconds budget) {
        std::unique_lock lock(shared_->mutex);
        return shared_->idle.wait_for(lock,budget,[&]{return shared_->pending.empty() && !shared_->active;});
    }
    void close() {
        auto s = shared_;
        std::unique_lock lock(s->mutex);
        if (s->quit) return;
        s->quit = true;
        s->pending.clear();
        s->cv.notify_all();
        s->idle.notify_all();
        if (!thread_.joinable()) return;
        if (s->idle.wait_for(lock,std::chrono::milliseconds(150),[&]{return !s->alive;})) {
            lock.unlock();
            thread_.join();
        } else {
            // Заблокированный код расширения оболочки не может удерживать окно на выходе.
            thread_.detach();
        }
    }
private:
    struct State {
        std::mutex mutex;
        std::condition_variable cv, idle;
        std::deque<Job> pending;
        bool quit = false, alive = false, active = false, mta = false;
    };
    std::shared_ptr<State> shared_ = std::make_shared<State>();
    std::thread thread_;
    static void run(std::shared_ptr<State> s) {
        SetThreadDescription(GetCurrentThread(),s->mta ? L"TahoeShell Background MTA" : L"TahoeShell Background STA");
        std::unique_lock lock(s->mutex);
        for (;;) {
            lock.unlock();
            const HRESULT hr = s->mta ? RoInitialize(RO_INIT_MULTITHREADED) : CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED);
            lock.lock();
            while (s->cv.wait_for(lock,std::chrono::seconds(8),[&]{return s->quit || !s->pending.empty();}) && !s->quit) {
                auto job = std::move(s->pending.front());
                s->pending.pop_front();
                s->active = true;
                lock.unlock();
                try { job(); } catch (...) {}
                job = {};
                lock.lock();
                s->active = false;
                s->idle.notify_all();
            }
            // COM при выходе может ждать расширение. Новая задача, поступившая в это
            // время, будет обработана тем же потоком после повторного CoInitialize.
            lock.unlock();
            if (SUCCEEDED(hr)) {
                if (s->mta) RoUninitialize();
                else CoUninitialize();
            }
            lock.lock();
            if (s->quit || s->pending.empty()) break;
        }
        s->alive = false;
        s->idle.notify_all();
    }
};
} // namespace tahoe
