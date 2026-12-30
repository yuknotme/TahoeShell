#pragma once
#include <algorithm>
#include <cstdint>

namespace tahoe::recording {
constexpr int64_t rate=48000;
constexpr int64_t maxSource=3*rate;
constexpr int64_t maxAudio=6*rate;
struct Placement {
    bool reset;
    size_t silence,skip;
};
inline Placement place(int64_t end,int64_t at,size_t available,size_t count) {
    const int64_t jump=at-end;
    const bool late=jump < -rate/20;
    const auto skip=late ? size_t(std::min<int64_t>(-jump,count)) : size_t(0);
    const int64_t gap=jump>rate/50 ? jump : 0;
    if (gap>maxSource || available+count-skip+size_t(gap)>size_t(maxSource)) return {true,0,0};
    return {false,size_t(gap),skip};
}
inline bool acceptsAudio(int64_t backlog,size_t packets) {
    return backlog>=0 && backlog<=maxAudio && packets<1536;
}
inline bool validFrame(long w,long h) {
    return w>0 && h>0 && w<=16384 && h<=16384 && uint64_t(w)*h<=48'000'000;
}
inline size_t videoQueue(bool gif,uint32_t w,uint32_t h) {
    const uint64_t bytes=uint64_t(w)*h*4;
    return bytes ? std::clamp<size_t>(size_t((96ull<<20)/bytes),1,gif?2:3) : 1;
}
} // namespace tahoe::recording
