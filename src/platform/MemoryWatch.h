#pragma once
#include "common.h"

namespace tahoe {

// Memory notifications stay signaled while the corresponding condition holds.
// Subscribe only to the opposite condition after each transition. No poll and
// no loop on a signaled low-memory handle while the machine is under pressure.
class MemoryWatch {
    HANDLE low_=nullptr,high_=nullptr;
    bool constrained_=false;
public:
    MemoryWatch()=default;
    MemoryWatch(const MemoryWatch&)=delete;
    MemoryWatch& operator=(const MemoryWatch&)=delete;
    ~MemoryWatch() {stop();}
    void start() {
        stop();
        low_=CreateMemoryResourceNotification(LowMemoryResourceNotification);
        high_=CreateMemoryResourceNotification(HighMemoryResourceNotification);
        if (!low_ || !high_) stop();
    }
    void stop() {
        if (low_) CloseHandle(low_);
        if (high_) CloseHandle(high_);
        high_=low_=nullptr;
        constrained_=false;
    }
    HANDLE next() const {return constrained_?high_:low_;}
    bool constrained() const {return constrained_;}
    bool signaled(HANDLE event) {
        if (!event || next()!=event) return false;
        constrained_=!constrained_;
        return true;
    }
};
} // namespace tahoe
