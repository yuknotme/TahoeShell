#pragma once
#include "platform/SerialJobs.h"

namespace tahoe {

// The queue owns replies until the window consumes them. Messages carry no
// pointers, so a late completion, destroyed HWND or discarded message cannot
// leak a pixel buffer or cause a stale result to be dereferenced.
template<class T> class ResultJobs {
    struct Result {
        std::unique_ptr<T> value;
        size_t bytes;
    };
    struct State {
        std::mutex mutex;
        std::deque<Result> ready;
        uint64_t generation=0;
        size_t count=0,bytes=0;
        bool closed=false;
    };
    std::shared_ptr<State> state_=std::make_shared<State>();
    SerialJobs jobs_;
public:
    explicit ResultJobs(SerialJobs::Apartment mode=SerialJobs::Apartment::MTA):jobs_(mode){}
    ResultJobs(const ResultJobs&)=delete;
    ~ResultJobs() { close(); }
    // Called from the owning UI thread. Values captured by fn must not point
    // into the owner. The budget includes queued, active and unread replies.
    template<class F> bool submit(HWND window,UINT message,F fn,size_t capacity=1,size_t charge=0,size_t limit=256ull<<20) {
        auto s=state_;
        if (!window || !message) return false;
        std::lock_guard lock(s->mutex);
        if (s->closed || s->count>=capacity || charge>limit || s->bytes>limit-charge) return false;
        const auto generation=s->generation;
        const bool accepted=jobs_.submit([s,generation,window,message,fn=std::move(fn),charge]() mutable {
            auto result=std::make_unique<T>();
            try {fn(*result);} catch (...) { result=std::make_unique<T>(); }
            std::lock_guard l(s->mutex);
            if (s->closed || s->generation!=generation) return;
            s->ready.push_back({std::move(result),charge});
            if (!PostMessageW(window,message,0,0)) {
                s->ready.pop_back();
                --s->count;
                s->bytes-=charge;
            }
        },capacity,false);
        if (accepted) {++s->count;s->bytes+=charge;}
        return accepted;
    }
    std::unique_ptr<T> take() {
        auto& s=*state_;
        std::lock_guard lock(s.mutex);
        if (s.ready.empty()) return {};
        auto result=std::move(s.ready.front());
        s.ready.pop_front();
        --s.count;
        s.bytes-=result.bytes;
        return std::move(result.value);
    }
    bool busy() const {std::lock_guard lock(state_->mutex);return state_->count!=0;}
    bool wait(std::chrono::milliseconds limit) {return jobs_.waitIdle(limit);}
    void discard() {
        jobs_.cancelPending();
        std::lock_guard lock(state_->mutex);
        ++state_->generation;
        state_->count=state_->bytes=0;
        state_->ready.clear();
    }
    void close() {
        {std::lock_guard lock(state_->mutex);state_->closed=true;}
        discard();
        jobs_.close();
    }
};
} // namespace tahoe
