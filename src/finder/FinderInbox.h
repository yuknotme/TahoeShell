#pragma once
#include "platform/SerialJobs.h"
#include <optional>

namespace tahoe::finder {
// Results stay with their logical owner. A Windows message is only a wakeup,
// never a pointer into another thread. Newer requests replace queued work.
template<class T> class Inbox {
    struct State {
        std::mutex mutex;
        std::optional<T> value;
        std::atomic<uint64_t> version{0};
        HWND target=nullptr;
        UINT message=0;
        bool posted=false;
    };
    std::shared_ptr<State> state_=std::make_shared<State>();
public:
    struct Ticket {
        std::weak_ptr<State> owner;
        uint64_t version=0;
        bool current() const {
            auto s=owner.lock();
            return s && s->version==version;
        }
        bool send(T value) const {
            auto s=owner.lock();
            if(!s) return false;
            std::lock_guard lock(s->mutex);
            if(s->version!=version || !s->target) return false;
            s->value=std::move(value);
            if(s->posted) return true;
            if(PostMessageW(s->target,s->message,0,0)) {s->posted=true;return true;}
            s->value.reset();
            return false;
        }
    };
    Inbox()=default;
    Inbox(const Inbox&)=delete;
    ~Inbox(){cancel();}
    Ticket begin(HWND target,UINT msg) {
        auto& s=*state_;
        std::lock_guard lock(s.mutex);
        if(s.target!=target || s.message!=msg) s.posted=false;
        s.target=target;s.message=msg;s.value.reset();
        return {state_,++s.version};
    }
    void cancel() {
        auto& s=*state_;
        std::lock_guard lock(s.mutex);
        ++s.version;
        s.value.reset();
    }
    std::optional<T> take() {
        auto& s=*state_;
        std::lock_guard lock(s.mutex);
        s.posted=false;
        return std::exchange(s.value,std::nullopt);
    }
};
} // namespace tahoe::finder
