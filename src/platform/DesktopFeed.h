#pragma once
#include "core/DesktopLayout.h"
#include "platform/DesktopWeather.h"
#include <thread>

namespace tahoe::board {
struct Folder {
    enum State {Missing,Hidden,TooLarge,Ready};
    State state=Missing;
    std::vector<File> files;
};
Folder readFolder(const std::vector<MonitorInfo>& monitors,const std::atomic<bool>& stop);

struct Load {
    float cpu=-1,ram=-1;
    double total=0,used=0;
    DWORD percent=255;
    bool battery=false,charging=false,plugged=false;
    uint64_t idle=0,totalTime=0;
    void sample(bool usage,bool power);
};

// Jobs own only their input and result. At most one job per channel can outlive
// an invalidation. They never post data pointers to a possibly recycled HWND.
template<class T> class Job {
    struct State {
        std::atomic<bool> canceled=false,ready=false;
        T result;
    };
    std::shared_ptr<State> state_;
public:
    Job()=default;
    Job(const Job&)=delete;
    ~Job(){cancel();}
    bool pending() const {return bool(state_);}
    void cancel(){
        if(!state_) return;
        state_->canceled=true;
        if(state_->ready) state_->result=T{};
    }
    bool start(std::function<T(const std::atomic<bool>&)> fn) {
        if(state_ || !fn) return false;
        try {
            state_=std::make_shared<State>();
            std::thread([s=state_,fn=std::move(fn)] {
                const auto hr=CoInitializeEx(nullptr,COINIT_APARTMENTTHREADED|COINIT_DISABLE_OLE1DDE);
                try {if(!s->canceled) s->result=fn(s->canceled);} catch(...) {s->result=T{};}
                if(SUCCEEDED(hr)) CoUninitialize();
                if(s->canceled) s->result=T{};
                s->ready=true;
            }).detach();
        } catch(...) {state_.reset();return false;}
        return true;
    }
    std::optional<T> take() {
        if(!state_ || !state_->ready) return {};
        auto s=std::move(state_);
        if(s->canceled) return {};
        return std::move(s->result);
    }
};
} // namespace tahoe::board
