#pragma once
#include "core/CloseMotion.h"
namespace tahoe {
enum class CloseResult : uint8_t { Ready, Frame, Thumbnail, Instant, Reduced, Disabled, Missing, Busy, Excluded, Hidden, Interrupted };
struct MotionStatus {
    static constexpr wchar_t name[] = L"TahoeShell.CloseStatus.v1";
    unsigned version = 0;
    CloseStyle style = CloseStyle::Classic;
    CloseResult result = CloseResult::Ready;
    unsigned count = 0;
    // Только числа, без адресов, названий программ и содержимого окон.
    uintptr_t encode() const {
        return (uintptr_t(version&65535)<<16) | ((count&255)<<8) | (unsigned(style)<<4) | unsigned(result);
    }
    static MotionStatus decode(uintptr_t n) {
        return {unsigned(n>>16)&65535,CloseStyle((n>>4)&15),CloseResult(n&15),unsigned(n>>8)&255};
    }
    static MotionStatus get(HWND app) {
        return app ? decode(reinterpret_cast<uintptr_t>(GetPropW(app,name))) : MotionStatus{};
    }
};
} // namespace tahoe
