#pragma once
#include "finder/FileWork.h"
#include <condition_variable>
#include <thread>

namespace tahoe::finder::files {
// Одно задание на окно, не больше двух на процесс. Файловая работа не
// использует ссылки на окно или элементы списка. На паузе поток спит.
class Task final {
public:
    Task()=default;
    ~Task();
    Task(const Task&)=delete;
    bool start(Request request,HWND target,UINT message,bool initiallyPaused=false);
    bool active() const {return worker_.joinable();}
    bool paused() const {return pause_.load();}
    bool cancelling() const {return stop_.load();}
    bool ready() const {return ready_.load();}
    Kind kind() const {return kind_;}
    Progress progress();
    void setPause(bool pause);
    void cancel();
    Result take();
    void wait();
private:
    std::thread worker_;
    std::mutex mutex_;
    std::condition_variable resume_;
    std::atomic_bool stop_=false,pause_=false,ready_=false;
    Kind kind_=Kind::Copy;
    Progress progress_;
    Result result_;
};
} // namespace tahoe::finder::files
