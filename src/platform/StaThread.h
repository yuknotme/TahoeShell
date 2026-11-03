#pragma once
#include "common.h"

#include <condition_variable>
#include <deque>
#include <thread>

namespace tahoe {

// Поток с COM (однопоточный апартамент) и очередью задач. Вызовы в Проводник и действия с файлами
// (IFileOperation, меню оболочки) ждут ответа другого процесса и могут показывать свои окна — в потоке интерфейса
// они подвешивали бы TahoeShell. Здесь они идут по очереди, поток крутит свою очередь сообщений (окна оболочки
// и межпроцессный COM этого требуют).
class StaThread {
public:
    explicit StaThread(const char* name) : name_(name) {}
    ~StaThread() { stop(); }

    void start() {
        if (thread_.joinable()) return;
        HANDLE ready = CreateEventW(nullptr, TRUE, FALSE, nullptr);
        thread_ = std::thread([this, ready] {
            CoInitializeEx(nullptr, COINIT_APARTMENTTHREADED | COINIT_DISABLE_OLE1DDE);
            OleInitialize(nullptr); // буфер обмена (OleSetClipboard) и перетаскивание
            MSG m;
            PeekMessageW(&m, nullptr, WM_USER, WM_USER, PM_NOREMOVE);
            threadId_ = GetCurrentThreadId();
            SetEvent(ready);
            while (GetMessageW(&m, nullptr, 0, 0) > 0) {
                if (m.message == kRun) {
                    runQueued();
                    continue;
                }
                TranslateMessage(&m);
                DispatchMessageW(&m);
            }
            {
                std::lock_guard lock(mutex_);
                queue_.clear();
                oldestQueued_ = 0;
            }
            if (onExit) onExit();
            OleUninitialize();
            CoUninitialize();
        });
        WaitForSingleObject(ready, 3000);
        CloseHandle(ready);
    }

    void stop() {
        if (!thread_.joinable()) return;
        PostThreadMessageW(threadId_, WM_QUIT, 0, 0);
        thread_.join();
    }

    // Задача в этом потоке (по очереди); what — название для журнала (строка, живущая всю программу)
    void post(std::function<void()> task, const char* what = "task") {
        {
            std::lock_guard lock(mutex_);
            const ULONGLONG now = GetTickCount64();
            if (queue_.empty()) oldestQueued_ = now;
            queue_.push_back(Queued{std::move(task), what, now});
        }
        if (threadId_) PostThreadMessageW(threadId_, kRun, 0, 0);
    }

    // Занят дольше ms (Проводник не отвечает, открыт диалог) — новые задачи будут ждать
    bool busyFor(ULONGLONG ms) const {
        const ULONGLONG t = taskStart_.load();
        return t != 0 && GetTickCount64() - t > ms;
    }
    // Задача идёт дольше ms или ждёт в очереди дольше ms, так и не начавшись (поток завис вне задачи: окно, вложенная
    // очередь сообщений) — задача, поставленная сейчас, тоже не скоро
    bool stuckFor(ULONGLONG ms) const {
        if (busyFor(ms)) return true;
        const ULONGLONG q = oldestQueued_.load();
        return q != 0 && GetTickCount64() - q > ms;
    }
    // Для журнала: «'right click' 950 ms» — что идёт и сколько; «queue 2, oldest 'icon at' waits 900 ms»
    std::string describe() const {
        const ULONGLONG now = GetTickCount64(), t = taskStart_.load(), q = oldestQueued_.load();
        char buf[160];
        int n = snprintf(buf, sizeof(buf), "%s thread: ", name_);
        if (t) n += snprintf(buf + n, sizeof(buf) - n, "'%s' running %llu ms", current_.load(), now - t);
        else n += snprintf(buf + n, sizeof(buf) - n, "idle");
        size_t queued = 0;
        const char* oldest = "";
        {
            std::lock_guard lock(mutex_);
            queued = queue_.size();
            if (!queue_.empty()) oldest = queue_.front().what;
        }
        if (queued) snprintf(buf + n, sizeof(buf) - n, ", %zu queued, '%s' waits %llu ms", queued, oldest, q ? now - q : 0);
        return buf;
    }
    bool inThread() const { return GetCurrentThreadId() == threadId_; }

    std::function<void()> onExit; // перед выходом из потока (отпустить COM-объекты, пока COM ещё жив)

private:
    static constexpr UINT kRun = WM_APP + 77;
    struct Queued {
        std::function<void()> fn;
        const char* what;
        ULONGLONG at; // когда поставлена
    };
    void runQueued() {
        for (;;) {
            Queued task;
            {
                std::lock_guard lock(mutex_);
                if (queue_.empty()) {
                    oldestQueued_ = 0;
                    return;
                }
                task = std::move(queue_.front());
                queue_.pop_front();
                oldestQueued_ = queue_.empty() ? 0 : queue_.front().at;
            }
            current_ = task.what;
            taskStart_ = GetTickCount64();
            task.fn();
            taskStart_ = 0;
        }
    }

    const char* name_;
    std::thread thread_;
    DWORD threadId_ = 0;
    mutable std::mutex mutex_;
    std::deque<Queued> queue_;
    std::atomic<ULONGLONG> taskStart_{0};
    std::atomic<ULONGLONG> oldestQueued_{0}; // самая старая задача в очереди (0 — очередь пуста или разбирается)
    std::atomic<const char*> current_{""};
};

} // namespace tahoe
