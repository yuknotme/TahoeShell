#include "finder/FileTask.h"
#include "core/Lang.h"

namespace tahoe::finder::files {
namespace {std::atomic_int running{0};}

Task::~Task() { cancel();wait(); }
void Task::wait() {if(active()) worker_.join();}
bool Task::start(Request req,HWND target,UINT message,bool initiallyPaused) {
    if(active()) return false;
    if(++running>2) {--running;return false;}
    kind_=req.kind;
    stop_=false;pause_=initiallyPaused;ready_=false;
    result_={};progress_={};
    try {
        worker_=std::thread([this,target,message,req=std::move(req)] {
            const HRESULT com=OleInitialize(nullptr);
            try {
                result_=perform(req,[this](const Progress& p) {
                    if(stop_) return false;
                    std::unique_lock lock(mutex_);
                    progress_=p;
                    resume_.wait(lock,[this]{return !pause_ || stop_;});
                    return !stop_;
                });
            } catch(...) {
                result_.ok=false;
                result_.error=lang::tr(L"Операция с файлом не удалась");
            }
            if(SUCCEEDED(com)) OleUninitialize();
            --running;
            ready_=true;
            if(target && message) PostMessageW(target,message,0,0);
        });
    } catch(...) {--running;return false;}
    return true;
}
Progress Task::progress() {
    std::lock_guard lock(mutex_);
    return progress_;
}
void Task::setPause(bool pause) {
    std::lock_guard lock(mutex_);
    pause_=pause && !stop_;
    resume_.notify_all();
}
void Task::cancel() {
    std::lock_guard lock(mutex_);
    stop_=true;
    pause_=false;
    resume_.notify_all();
}
Result Task::take() {
    if(!active() || !ready_) return {};
    wait();
    ready_=false;
    return std::exchange(result_,{});
}
} // namespace tahoe::finder::files
