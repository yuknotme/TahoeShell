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

    // Задача в этом потоке (по очереди)
    void post(std::function<void()> task) {
        {
            std::lock_guard lock(mutex_);
            queue_.push_back(std::move(task));
        }
        if (threadId_) PostThreadMessageW(threadId_, kRun, 0, 0);
    }

    // Занят дольше ms (Проводник не отвечает, открыт диалог) — новые задачи будут ждать
    bool busyFor(ULONGLONG ms) const {
        const ULONGLONG t = taskStart_.load();
        return t != 0 && GetTickCount64() - t > ms;
    }
    bool inThread() const { return GetCurrentThreadId() == threadId_; }

    std::function<void()> onExit; // перед выходом из потока (отпустить COM-объекты, пока COM ещё жив)

private:
    static constexpr UINT kRun = WM_APP + 77;
    void runQueued() {
        for (;;) {
            std::function<void()> task;
            {
                std::lock_guard lock(mutex_);
                if (queue_.empty()) return;
                task = std::move(queue_.front());
                queue_.pop_front();
            }
            taskStart_ = GetTickCount64();
            task();
            taskStart_ = 0;
        }
    }

    const char* name_;
    std::thread thread_;
    DWORD threadId_ = 0;
    std::mutex mutex_;
    std::deque<std::function<void()>> queue_;
    std::atomic<ULONGLONG> taskStart_{0};
};

} // namespace tahoe
